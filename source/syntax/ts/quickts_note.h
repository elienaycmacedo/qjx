/*
 * QuickTS: where the text of each expression that can fail is, for the messages
 * of quickts_message.h. Included by core/compiler/emit.c, a part of wirch.c, after
 * quickts_source.h.
 */

typedef struct JSExprNote {
    int line_num, col_num, kind;
    uint32_t start, mid, end;
    int loc_pos;          /* OP_source_loc whose position may still change, or -1 */
    JSFunctionDef *fd;
    int order;
} JSExprNote;

/* `mid` may be NULL. Without memory there is no note, and the message is short. */
static void expr_note(JSParseState *s, JSNoteKind kind, int line_num, int col_num,
                      const uint8_t *start, const uint8_t *mid, const uint8_t *end)
{
    JSExprNote *n;

    if (s->ts_quiet || line_num <= 0 || col_num < 0 || start < s->buf_start || end <= start)
        return;
    if (s->note_count == s->note_size) {
        int size = s->note_size ? s->note_size * 2 : 64;
        n = js_realloc_rt(s->ctx->rt, s->notes, size * sizeof(*n));
        if (!n)
            return;
        s->notes = n;
        s->note_size = size;
    }
    n = &s->notes[s->note_count];
    n->line_num = line_num;
    n->col_num = col_num;
    n->kind = kind;
    n->start = start - s->buf_start;
    n->mid = mid && mid >= start ? mid - s->buf_start : n->start;
    n->end = end - s->buf_start;
    n->loc_pos = -1;
    n->fd = s->cur_func;
    n->order = s->note_count++;
}

/* set_source_loc() changed the position at `pos` */
static void expr_note_moved(JSParseState *s, int pos, int line_num, int col_num)
{
    int i, n = 0;
    for (i = s->note_count - 1; i >= 0 && n < 256; i--, n++) {
        JSExprNote *e = &s->notes[i];
        if (e->loc_pos == pos && e->fd == s->cur_func) {
            e->line_num = line_num;
            e->col_num = col_num;
        }
    }
}

static int expr_note_cmp(const void *a, const void *b, void *opaque)
{
    const JSExprNote *x = a, *y = b;
    if (x->line_num != y->line_num)
        return x->line_num < y->line_num ? -1 : 1;
    if (x->col_num != y->col_num)
        return x->col_num < y->col_num ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;
}

// a DynBuf calls its realloc as (opaque, ptr, size); calling js_realloc_rt
// through a cast pointer of that type is undefined behavior
static void *js_note_dbuf_realloc(void *opaque, void *ptr, size_t size)
{
    return js_realloc_rt(opaque, ptr, size);
}

/* The notes in their final form, with a copy of the source. NULL if there are
   none, or no memory for them: they are not worth an error. */
static JSSourceText *expr_notes_finish(JSParseState *s, bool raw)
{
    JSRuntime *rt = s->ctx->rt;
    size_t len = s->buf_end - s->buf_start;
    JSSourceText *t;
    DynBuf db;
    int i, line = 0, col = 0, blocks = (s->note_count + JS_NOTE_BLOCK - 1) / JS_NOTE_BLOCK;

    if (!s->note_count || len > INT32_MAX)
        return NULL;
    t = js_mallocz_rt(rt, sizeof(*t) + len + 1);
    if (!t)
        return NULL;
    t->ref_count = 1;
    t->raw = raw;
    t->len = len;
    memcpy(t->buf, s->buf_start, len);
    t->index = js_malloc_rt(rt, blocks * sizeof(*t->index));
    dbuf_init2(&db, rt, js_note_dbuf_realloc);
    if (!t->index)
        goto fail;
    rqsort(s->notes, s->note_count, sizeof(*s->notes), expr_note_cmp, NULL);
    for (i = 0; i < s->note_count; i++) {
        JSExprNote *n = &s->notes[i];
        if (i % JS_NOTE_BLOCK == 0) {
            JSNoteIndex *x = &t->index[t->index_len++];
            x->line_num = line = n->line_num;
            x->col_num = col = n->col_num;
            x->pos = db.size;
        }
        dbuf_put_leb128(&db, n->line_num - line);
        dbuf_put_leb128(&db, n->line_num == line ? n->col_num - col : n->col_num);
        dbuf_put_leb128(&db, n->kind);
        dbuf_put_leb128(&db, n->start);
        dbuf_put_leb128(&db, n->mid - n->start);
        dbuf_put_leb128(&db, n->end - n->start);
        line = n->line_num;
        col = n->col_num;
    }
    if (s->ts_erased_count) {
        t->erased = js_malloc_rt(rt, s->ts_erased_count * 2 * sizeof(*t->erased));
        if (!t->erased)
            goto fail;
        for (i = 0; i < s->ts_erased_count; i++) {
            uint32_t start = s->ts_erased[i].start - s->buf_start;
            /* one that contains the previous ones takes their place */
            while (t->erased_len && t->erased[t->erased_len - 2] >= start)
                t->erased_len -= 2;
            t->erased[t->erased_len++] = start;
            t->erased[t->erased_len++] = s->ts_erased[i].end - s->buf_start;
        }
    }
    if (dbuf_error(&db))
        goto fail;
    t->notes = js_realloc_rt(rt, db.buf, db.size);
    if (!t->notes)
        t->notes = db.buf;
    t->notes_len = db.size;
    return t;
 fail:
    dbuf_free(&db);
    js_free_source_text(rt, t);
    return NULL;
}

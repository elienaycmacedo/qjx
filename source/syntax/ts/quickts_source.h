/*
 * QuickTS: the text of a function without its types.
 *
 * Function.prototype.toString() returns the source, which people evaluate
 * again: a type left there would be a SyntaxError. The parser notes each piece
 * that it erased, and the text of a function is copied without them.
 *
 * What emits code instead of being erased (enum, namespace, decorator,
 * parameter property, JSX) stays as it was written.
 *
 * Included by core/compiler/emit.c, a part of wirch.c, after quickts.h: from here on,
 * the names below stand for a version that notes what it skipped.
 */

typedef struct TSErased {
    const uint8_t *start, *end;
    const char *text; /* what goes in its place */
} TSErased;

/* The tokens from `start` up to the current one were erased. */
static __exception int ts_erased(JSParseState *s, const uint8_t *start,
                                 const char *text)
{
    TSErased *e;

    if (!s->ts || s->ts_quiet || s->last_ptr <= start)
        return 0;
    if (js_resize_array(s->ctx, (void **)&s->ts_erased, sizeof(*e),
                        &s->ts_erased_size, s->ts_erased_count + 1))
        return -1;
    e = &s->ts_erased[s->ts_erased_count++];
    e->start = start;
    e->end = s->last_ptr;
    e->text = text;
    return 0;
}

/* The parser went back to `ptr`: what follows will be read again. */
static void ts_unerase(JSParseState *s, const uint8_t *ptr)
{
    while (s->ts_erased_count > 0 &&
           s->ts_erased[s->ts_erased_count - 1].start >= ptr)
        s->ts_erased_count--;
}

static bool ts_is_word_byte(int c)
{
    return c >= 0x80 || c == '_' || c == '$' || (c >= '0' && c <= '9') ||
        ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
}

/* The source text from `start` to `end`. The pieces are in the order in which
   they ended, and each one is apart from the previous ones or contains them. */
static char *ts_source_text(JSParseState *s, const uint8_t *start,
                            const uint8_t *end, int *plen)
{
    int i, first, count = 0;
    size_t extra = 0;
    const uint8_t *p = end;
    char *buf, *q, *q_end;

    for (first = s->ts_erased_count; first > 0; first--) {
        TSErased *e = &s->ts_erased[first - 1];
        if (e->end <= start)
            break;
        if (e->start >= start && e->end <= p) {
            extra += strlen(e->text) + 1;
            p = e->start;
            count++;
        }
    }
    if (count == 0) {
        *plen = end - start;
        return js_strndup(s->ctx, (const char *)start, end - start);
    }
    buf = js_malloc(s->ctx, end - start + extra + 1);
    if (!buf)
        return NULL;
    /* from the end to the start */
    q = q_end = buf + (end - start) + extra;
    *q = '\0';
    p = end;
    for (i = s->ts_erased_count - 1; i >= first; i--) {
        TSErased *e = &s->ts_erased[i];
        size_t n = p - e->end, k = strlen(e->text);
        if (e->start < start || e->end > p)
            continue;
        q -= n;
        memcpy(q, e->end, n);
        p = e->start;
        q -= k;
        memcpy(q, e->text, k);
        if (k == 0) {
            /* `private x` loses the space too, `x as T` keeps no trailing one */
            if (q < q_end && *q == ' ' && (p == start || p[-1] == ' ' || p[-1] == '\n'))
                q++;
            else if (q < q_end && p > start && ts_is_word_byte(p[-1]) &&
                     ts_is_word_byte((uint8_t)*q))
                *--q = ' ';
            if (p > start && p[-1] == ' ' && q < q_end &&
                (*q == ')' || *q == ',' || *q == ';' || *q == ']'))
                while (p > start && p[-1] == ' ')
                    p--;
        }
    }
    q -= p - start;
    memcpy(q, start, p - start);
    *plen = q_end - q;
    memmove(buf, q, *plen + 1);
    return buf;
}

/* `f` with a note of what it erased, when it did */
#define TS_NOTING(f, text)                                              \
    static __exception int f##_noting(JSParseState *s)                  \
    {                                                                   \
        const uint8_t *start = s->token.ptr;                            \
        int ret = f(s);                                                 \
        if (ret >= 0 && ts_erased(s, start, text))                      \
            return -1;                                                  \
        return ret;                                                     \
    }

TS_NOTING(ts_annotation, "")
TS_NOTING(ts_type_params, "")
TS_NOTING(ts_skip_type_params, "")
TS_NOTING(ts_skip_type_args, "")
TS_NOTING(ts_opt_marker, "")
TS_NOTING(ts_implements_clause, "")
TS_NOTING(ts_member_modifiers, "")
TS_NOTING(ts_param_modifiers, "")
TS_NOTING(ts_try_call_type_args, "")
TS_NOTING(ts_try_generic_arrow, "")
TS_NOTING(ts_try_index_signature, ";")
TS_NOTING(ts_try_skip_function_signature, ";")

static int ts_try_skip_member_signature_noting(JSParseState *s, BOOL keep_field,
                                               const uint8_t *start)
{
    int ret = ts_try_skip_member_signature(s, keep_field);
    if (ret > 0 && ts_erased(s, start, ";"))
        return -1;
    return ret;
}

static int ts_try_type_decl_noting(JSParseState *s, bool export_flag)
{
    const uint8_t *start = s->token.ptr;
    int ret;

    s->ts_emitted = false;
    ret = ts_try_type_decl(s, export_flag);
    if (ret > 0 && !s->ts_emitted && ts_erased(s, start, ";"))
        return -1;
    return ret;
}

/* `abstract` itself; the class stays */
static int ts_try_abstract_class_noting(JSParseState *s)
{
    const uint8_t *start = s->token.ptr;
    int ret = ts_try_abstract_class(s);
    if (ret > 0 && ts_erased(s, start, ""))
        return -1;
    return ret;
}

/* `() => <T>{ a: 1 }`: without the type, the object would be a body */
static __exception int ts_skip_angle_assertion_noting(JSParseState *s)
{
    const uint8_t *start = s->token.ptr, *p = start;

    if (ts_skip_angle_assertion(s))
        return -1;
    while (p > s->buf_start && (p[-1] == ' ' || p[-1] == '\n' || p[-1] == '\r' || p[-1] == '\t'))
        p--;
    return ts_erased(s, start, s->token.val == '{' && p - s->buf_start >= 2 &&
                     p[-1] == '>' && p[-2] == '=' ? "!1||" : "");
}

/* The current token, a `?` or `!` of the types */
static __exception int ts_skip_token(JSParseState *s)
{
    const uint8_t *start = s->token.ptr;
    if (next_token(s))
        return -1;
    return ts_erased(s, start, "");
}

#define ts_annotation ts_annotation_noting
#define ts_type_params ts_type_params_noting
#define ts_skip_type_params ts_skip_type_params_noting
#define ts_skip_type_args ts_skip_type_args_noting
#define ts_opt_marker ts_opt_marker_noting
#define ts_implements_clause ts_implements_clause_noting
#define ts_member_modifiers ts_member_modifiers_noting
#define ts_param_modifiers ts_param_modifiers_noting
#define ts_try_call_type_args ts_try_call_type_args_noting
#define ts_try_generic_arrow ts_try_generic_arrow_noting
#define ts_try_index_signature ts_try_index_signature_noting
#define ts_try_skip_function_signature ts_try_skip_function_signature_noting
#define ts_try_skip_member_signature ts_try_skip_member_signature_noting
#define ts_try_type_decl ts_try_type_decl_noting
#define ts_try_abstract_class ts_try_abstract_class_noting
#define ts_skip_angle_assertion ts_skip_angle_assertion_noting

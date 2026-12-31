/*
 * QuickTS: error messages that show the source, as in Bun:
 *
 *     undefined is not an object (evaluating 'a.b.c')
 *     a.f is not a function. (In 'a.f(1)', 'a.f' is undefined)
 *
 * While parsing, each expression that can fail this way leaves a note: its
 * position, which is also the one that the bytecode has for the operation, and
 * where its text is. The notes are only read when an error is thrown: the
 * bytecode is the same and nothing is done while the program runs. Code without
 * its source (compiled earlier, or of the host) has the short messages.
 *
 * Bun rewrites a file before running it, and its messages show the rewritten
 * text; what goes through eval() shows as it was written (`raw`).
 *
 * Included by core/base/errors.c, a part of wirch.c.
 */

typedef enum {
    JS_NOTE_GET,        /* a.b and a[b] */
    JS_NOTE_PUT,        /* a.b = c */
    JS_NOTE_CALL,       /* a(b); mid is the end of a */
    JS_NOTE_TEMPLATE,   /* a`b` */
    JS_NOTE_NEW,
    JS_NOTE_DELETE,
    JS_NOTE_IN,         /* mid is the start of the right operand */
    JS_NOTE_INSTANCEOF, /* idem */
    JS_NOTE_ITER,       /* `x of y` and the pattern `[x]` */
    JS_NOTE_WITH,
    JS_NOTE_PRIVATE,    /* a.#b, and with an assignment */
} JSNoteKind;

typedef struct JSNoteIndex {
    int line_num, col_num;
    uint32_t pos; /* in the notes */
} JSNoteIndex;

struct JSSourceText {
    int ref_count;
    bool raw;
    uint32_t len;
    uint8_t *notes; /* sorted by position */
    uint32_t notes_len;
    JSNoteIndex *index; /* one for each JS_NOTE_BLOCK notes */
    uint32_t index_len;
    uint32_t *erased; /* start and end of each piece that is a type */
    uint32_t erased_len;
    char buf[];
};

#define JS_NOTE_BLOCK 32

typedef struct JSExprText {
    JSSourceText *text;
    uint32_t start, mid, end;
} JSExprText;

static void js_free_source_text(JSRuntime *rt, JSSourceText *t)
{
    if (!t || --t->ref_count > 0)
        return;
    js_free_rt(rt, t->notes);
    js_free_rt(rt, t->index);
    js_free_rt(rt, t->erased);
    js_free_rt(rt, t);
}

/* the expression of kind `kind` that the frame `sf` is evaluating */
static bool js_find_expr(JSContext *ctx, JSStackFrame *sf, JSNoteKind kind,
                         JSExprText *e)
{
    JSObject *p;
    JSFunctionBytecode *b;
    JSSourceText *t;
    int line_num, col_num, line, col;
    uint32_t lo, hi, i;
    bool found = false;

    if (!sf || JS_VALUE_GET_TAG(sf->cur_func) != JS_TAG_OBJECT)
        return false;
    p = JS_VALUE_GET_OBJ(sf->cur_func);
    // cur_pc is only set in the frames of bytecode functions
    if (!js_class_has_bytecode(p->class_id) || !sf->cur_pc)
        return false;
    b = p->u.func.function_bytecode;
    t = b->text;
    if (!t || !t->index_len)
        return false;
    line_num = find_line_num(ctx, b, sf->cur_pc - b->byte_code_buf - 1, &col_num);
#define BEFORE(x) ((x)->line_num < line_num || \
                   ((x)->line_num == line_num && (x)->col_num < col_num))
    /* the last block that starts before the position, or the first one */
    lo = 0;
    hi = t->index_len;
    while (hi - lo > 1) {
        uint32_t m = (lo + hi) / 2;
        if (BEFORE(&t->index[m]))
            lo = m;
        else
            hi = m;
    }
#undef BEFORE
    for (; lo < t->index_len; lo++) {
        const uint8_t *q = t->notes + t->index[lo].pos, *q_end = t->notes + t->notes_len;
        line = t->index[lo].line_num;
        col = t->index[lo].col_num;
        for (i = 0; i < JS_NOTE_BLOCK && q < q_end; i++) {
            uint32_t v[6];
            int k, ret;
            for (k = 0; k < 6; k++) {
                ret = get_leb128(&v[k], q, q_end);
                if (ret < 0)
                    return found;
                q += ret;
            }
            if (i > 0) {
                line += v[0];
                col = v[0] ? v[1] : col + v[1];
            }
            if (line > line_num || (line == line_num && col > col_num))
                return found;
            if (line == line_num && col == col_num && v[2] == kind) {
                e->text = t;
                e->start = v[3];
                e->mid = v[3] + v[4];
                e->end = v[3] + v[5];
                found = true; /* the last one counts */
            }
        }
    }
    return found;
}

/* ---------- the text of an expression, as Bun writes it ---------- */

typedef enum { PT_NONE, PT_WORD, PT_KEYWORD, PT_NUMBER, PT_STRING, PT_TEMPLATE, PT_REGEXP, PT_PUNCT } PTokenKind;

typedef struct PToken {
    PTokenKind kind;
    const char *p;
    int len;
} PToken;

typedef struct PText {
    JSContext *ctx;
    DynBuf *out;
    const char *p, *end;
    PToken last;  /* the last one written */
    int depth;
} PText;

static bool pt_is(const PToken *t, const char *s)
{
    return t->len == (int)strlen(s) && !memcmp(t->p, s, t->len);
}

static bool pt_word_byte(int c)
{
    c &= 0xff;
    return c >= 0x80 || c == '_' || c == '$' || (c >= '0' && c <= '9') ||
        ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
}

static bool pt_in_list(const PToken *t, const char *list)
{
    size_t n = t->len;
    const char *p = list;
    while (*p) {
        size_t k = strcspn(p, " ");
        if (k == n && !memcmp(p, t->p, n))
            return true;
        p += k;
        while (*p == ' ')
            p++;
    }
    return false;
}

/* a value ends here: what follows is an operator, and not an operand */
static bool pt_is_value(const PToken *t)
{
    switch (t->kind) {
    case PT_WORD:
    case PT_NUMBER:
    case PT_STRING:
    case PT_TEMPLATE:
    case PT_REGEXP:
        return true;
    case PT_PUNCT:
        return *t->p == ')' || *t->p == ']' || *t->p == '}';
    default:
        return false;
    }
}

static const char *pt_skip_string(const char *p, const char *end)
{
    char q = *p++;
    while (p < end && *p != q)
        p += *p == '\\' && p + 1 < end ? 2 : 1;
    return p < end ? p + 1 : end;
}

static const char *pt_skip_template(const char *p, const char *end)
{
    int depth;
    p++;
    while (p < end && *p != '`') {
        if (*p == '\\' && p + 1 < end) {
            p += 2;
        } else if (*p == '$' && p + 1 < end && p[1] == '{') {
            for (p += 2, depth = 1; p < end && depth; ) {
                if (*p == '`') {
                    p = pt_skip_template(p, end);
                    continue;
                }
                if (*p == '"' || *p == '\'') {
                    p = pt_skip_string(p, end);
                    continue;
                }
                depth += (*p == '{') - (*p == '}');
                p++;
            }
        } else {
            p++;
        }
    }
    return p < end ? p + 1 : end;
}

/* the next token; `prev` tells `/` from a regular expression */
static bool pt_next(PText *t, const PToken *prev, PToken *tok)
{
    static const char *const ops[] = {
        ">>>=", "...", "===", "!==", "**=", "<<=", ">>=", ">>>", "&&=", "||=", "?\?=",
        "=>", "==", "!=", "<=", ">=", "&&", "||", "??", "?.", "++", "--", "+=", "-=",
        "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>", "**",
    };
    const char *p = t->p, *end = t->end;
    int c, i;

    for (;;) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            p++;
        if (p + 1 < end && *p == '/' && p[1] == '*') {
            for (p += 2; p + 1 < end && !(*p == '*' && p[1] == '/'); p++)
                continue;
            p = p + 2 < end ? p + 2 : end;
        } else if (p + 1 < end && *p == '/' && p[1] == '/') {
            while (p < end && *p != '\n')
                p++;
        } else {
            break;
        }
    }
    tok->p = p;
    tok->kind = PT_NONE;
    tok->len = 0;
    t->p = p;
    if (p >= end)
        return false;
    c = *p;
    if ((c >= '0' && c <= '9') || (c == '.' && p + 1 < end && p[1] >= '0' && p[1] <= '9')) {
        tok->kind = PT_NUMBER;
        while (p < end && (pt_word_byte(*p) || *p == '.' ||
                           ((*p == '+' || *p == '-') && (p[-1] | 0x20) == 'e' &&
                            !(p - tok->p > 1 && (tok->p[1] | 0x20) == 'x'))))
            p++;
    } else if (pt_word_byte(c) || c == '#' || c == '\\') {
        while (p < end && (pt_word_byte(*p) || *p == '#' || *p == '\\' ||
                           (*p == '{' && p[-1] == 'u') || (*p == '}' && memchr(tok->p, '{', p - tok->p))))
            p++;
        tok->len = p - tok->p;
        tok->kind = pt_in_list(tok, "await async function return typeof void delete new in of instanceof "
                               "class extends yield case throw else do let const var if for while static get set") ?
            PT_KEYWORD : PT_WORD;
        /* a property may have any name */
        if (prev->kind == PT_PUNCT && (pt_is(prev, ".") || pt_is(prev, "?.")))
            tok->kind = PT_WORD;
    } else if (c == '"' || c == '\'') {
        tok->kind = PT_STRING;
        p = pt_skip_string(p, end);
    } else if (c == '`') {
        tok->kind = PT_TEMPLATE;
        p = pt_skip_template(p, end);
    } else if (c == '/' && !pt_is_value(prev)) {
        bool in_class = false;
        tok->kind = PT_REGEXP;
        for (p++; p < end && (*p != '/' || in_class); p++) {
            if (*p == '\\' && p + 1 < end)
                p++;
            else if (*p == '[')
                in_class = true;
            else if (*p == ']')
                in_class = false;
        }
        if (p < end)
            p++;
        while (p < end && pt_word_byte(*p))
            p++;
    } else {
        tok->kind = PT_PUNCT;
        for (i = 0; i < (int)countof(ops); i++) {
            size_t n = strlen(ops[i]);
            if ((size_t)(end - p) >= n && !memcmp(p, ops[i], n))
                break;
        }
        p += i < (int)countof(ops) ? strlen(ops[i]) : 1;
        if (tok->p[0] == '?' && p - tok->p == 2 && tok->p[1] == '.' && p < end &&
            *p >= '0' && *p <= '9')
            p--; /* a?.5:1 */
    }
    tok->len = p - tok->p;
    t->p = p;
    return true;
}

static void pt_put(PText *t, const PToken *tok)
{
    dbuf_put(t->out, tok->p, tok->len);
    t->last = *tok;
}

/* the text between the quotes, when it is a name */
static bool pt_string_is_name(const PToken *tok)
{
    int i;
    if (tok->kind != PT_STRING || tok->len < 3 || (tok->p[1] >= '0' && tok->p[1] <= '9'))
        return false;
    for (i = 1; i < tok->len - 1; i++)
        if (!pt_word_byte(tok->p[i]) || (tok->p[i] & 0x80))
            return false;
    return true;
}

static void pt_put_string(PText *t, const PToken *tok)
{
    int i, n = 0;

    for (i = 1; i < tok->len - 1; i++)
        n += tok->p[i] == '"';
    if (*tok->p == '"' || n > 0) {
        pt_put(t, tok);
        return;
    }
    dbuf_putc(t->out, '"');
    for (i = 1; i < tok->len - 1; i++) {
        if (tok->p[i] == '\\' && i + 1 < tok->len - 1) {
            if (tok->p[i + 1] != '\'')
                dbuf_putc(t->out, '\\');
            i++;
        }
        dbuf_putc(t->out, tok->p[i]);
    }
    dbuf_putc(t->out, '"');
    t->last = *tok;
}

static void pt_put_number(PText *t, const PToken *tok)
{
    char buf[64], res[128], *q;
    JSATODTempMem mem1;
    JSDTOATempMem mem2;
    int i, k, n;
    bool plain = true;
    double d;

    for (i = 0; i < tok->len; i++)
        plain &= (tok->p[i] >= '0' && tok->p[i] <= '9');
    if (plain || tok->len >= (int)sizeof(buf) || tok->p[tok->len - 1] == 'n') {
        pt_put(t, tok);
        return;
    }
    for (i = k = 0; i < tok->len; i++)
        if (tok->p[i] != '_')
            buf[k++] = tok->p[i];
    buf[k] = '\0';
    d = js_atod(buf, NULL, 0, JS_ATOD_ACCEPT_BIN_OCT, &mem1);
    n = js_dtoa(res, d, 10, 0, JS_DTOA_FORMAT_FREE, &mem2);
    /* 1e100, and not 1e+100 */
    if ((q = memchr(res, '+', n))) {
        memmove(q, q + 1, res + n - q - 1);
        n--;
    }
    dbuf_put(t->out, res, n);
    t->last = *tok;
}

/* `(a.b)` that does not need the parentheses: its length, or 0 */
static bool pt_simple_paren(PText *t, const PToken *open)
{
    PText u = *t;
    PToken prev = *open, tok;
    bool want_name = true;

    while (pt_next(&u, &prev, &tok)) {
        if (want_name) {
            if (tok.kind != PT_WORD || pt_in_list(&tok, "true false undefined"))
                return false;
        } else if (tok.kind != PT_PUNCT) {
            return false;
        } else if (*tok.p == ')') {
            prev = tok;
            return !pt_next(&u, &prev, &tok) || !pt_is(&tok, "=>");
        } else if (!pt_is(&tok, ".")) {
            return false;
        }
        want_name = !want_name;
        prev = tok;
    }
    return false;
}

static const char *pt_block_end(PText *t, const PToken *open)
{
    PText u = *t;
    PToken prev = *open, tok;
    int depth = 1;

    while (pt_next(&u, &prev, &tok)) {
        if (tok.kind == PT_PUNCT && *tok.p == '{')
            depth++;
        else if (tok.kind == PT_PUNCT && *tok.p == '}' && --depth == 0)
            return tok.p;
        prev = tok;
    }
    return t->end;
}

static void pt_print(PText *t, int close);

/* the body of a function or of a class: with line breaks, as it was written */
static void pt_print_block(PText *t, const PToken *open)
{
    const char *start = t->p, *close = pt_block_end(t, open), *p = start, *end = close;
    PToken tok = { PT_PUNCT, "}", 1 };

    while (p < end && (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r'))
        p++;
    while (end > p && (end[-1] == ' ' || end[-1] == '\n' || end[-1] == '\t' || end[-1] == '\r'))
        end--;
    dbuf_putc(t->out, '{');
    if (p < end && memchr(start, '\n', close - start)) {
        dbuf_put(t->out, start, close - start);
    } else if (p < end) {
        PText u = *t;
        u.p = p;
        u.end = end;
        u.depth++;
        while (u.p < u.end) {
            int i;
            dbuf_putc(t->out, '\n');
            for (i = 0; i < u.depth; i++)
                dbuf_putstr(t->out, "  ");
            memset(&u.last, 0, sizeof(u.last));
            pt_print(&u, ';');
            if (!(u.last.kind == PT_PUNCT && *u.last.p == '}'))
                dbuf_putc(t->out, ';');
        }
        dbuf_putc(t->out, '\n');
        for (int i = 0; i < t->depth; i++)
            dbuf_putstr(t->out, "  ");
    }
    dbuf_putc(t->out, '}');
    t->last = tok;
    t->p = close < t->end ? close + 1 : t->end;
}

/* up to the token `close`, which is consumed and not written; 0: all of it */
static void pt_print(PText *t, int close)
{
    DynBuf *out = t->out;
    PToken prev, tok, next;
    int ternary = 0;
    bool in_object = close == '}', first = true, no_space = true;

    prev = t->last;
    while (pt_next(t, &prev, &tok)) {
        PText u = *t;
        bool value = pt_is_value(&prev), callee, has_next;
        if (tok.kind == PT_PUNCT && *tok.p == close && tok.len == 1)
            return;
        has_next = pt_next(&u, &tok, &next);
        callee = value && prev.kind != PT_NUMBER;
        if (first && close)
            value = callee = false;
        first = false;
#define SPACE() do { if (!no_space) dbuf_putc(out, ' '); } while (0)
        if (tok.kind == PT_PUNCT) {
            int c = *tok.p;
            if (c == '(' && tok.len == 1) {
                bool args = callee || pt_is(&prev, "?.");
                bool params = prev.kind == PT_KEYWORD && pt_is(&prev, "function");
                if (!args && !params && pt_simple_paren(t, &tok)) {
                    /* the name may be a constant, such as undefined: print it */
                    PToken save = tok;
                    SPACE();
                    t->last = save;
                    pt_print(t, ')');
                    prev = t->last;
                    no_space = false;
                    continue;
                }
                if (!args && !params)
                    SPACE();
                pt_put(t, &tok);
                pt_print(t, ')');
                dbuf_putc(out, ')');
                t->last = (PToken){ PT_PUNCT, ")", 1 };
                no_space = false;
            } else if (c == '[' && tok.len == 1) {
                if (callee && has_next && pt_string_is_name(&next)) {
                    PText w = u;
                    PToken after;
                    if (pt_next(&w, &next, &after) && pt_is(&after, "]")) {
                        if (!pt_is(&prev, "?."))
                            dbuf_putc(out, '.');
                        dbuf_put(out, next.p + 1, next.len - 2);
                        t->p = w.p;
                        prev = t->last = (PToken){ PT_WORD, next.p + 1, next.len - 2 };
                        no_space = false;
                        continue;
                    }
                }
                if (!callee && !pt_is(&prev, "?."))
                    SPACE();
                pt_put(t, &tok);
                pt_print(t, ']');
                dbuf_putc(out, ']');
                t->last = (PToken){ PT_PUNCT, "]", 1 };
                no_space = false;
            } else if (c == '{' && tok.len == 1) {
                SPACE();
                if ((value || prev.kind == PT_KEYWORD || pt_is(&prev, "=>")) &&
                    !pt_is(&prev, "return") && !pt_is(&prev, "yield") && !pt_is(&prev, "await")) {
                    pt_print_block(t, &tok);
                } else {
                    pt_put(t, &tok);
                    if (has_next && !pt_is(&next, "}"))
                        dbuf_putc(out, ' ');
                    pt_print(t, '}');
                    if (has_next && !pt_is(&next, "}"))
                        dbuf_putc(out, ' ');
                    dbuf_putc(out, '}');
                    t->last = (PToken){ PT_PUNCT, "}", 1 };
                }
                no_space = false;
            } else if (c == ',') {
                /* no trailing comma */
                if (!(has_next && next.kind == PT_PUNCT && *next.p == close && next.len == 1))
                    pt_put(t, &tok);
                no_space = false;
            } else if (c == ';') {
                pt_put(t, &tok);
                no_space = false;
            } else if (pt_is(&tok, ".") || pt_is(&tok, "?.")) {
                if (has_next && pt_is(&next, "[") && tok.len == 2) {
                    PText w = u;
                    PToken s, after;
                    if (pt_next(&w, &next, &s) && pt_string_is_name(&s) &&
                        pt_next(&w, &s, &after) && pt_is(&after, "]")) {
                        pt_put(t, &tok);
                        dbuf_put(out, s.p + 1, s.len - 2);
                        t->p = w.p;
                        prev = t->last = (PToken){ PT_WORD, s.p + 1, s.len - 2 };
                        continue;
                    }
                }
                pt_put(t, &tok);
                no_space = true;
            } else if (pt_is(&tok, "...")) {
                SPACE();
                pt_put(t, &tok);
                no_space = true;
            } else if (c == ':') {
                if (ternary > 0) {
                    ternary--;
                    SPACE();
                }
                pt_put(t, &tok);
                no_space = false;
            } else if (value && (pt_is(&tok, "++") || pt_is(&tok, "--"))) {
                PToken end_value = { PT_PUNCT, ")", 1 };
                pt_put(t, &tok);
                t->last = end_value;
                no_space = false;
            } else if (!value && pt_in_list(&tok, "! ~ + - ++ --")) {
                if (prev.kind == PT_PUNCT && prev.len == 1 && *prev.p == c && (c == '-' || c == '+'))
                    no_space = false;
                SPACE();
                pt_put(t, &tok);
                no_space = true;
            } else {
                ternary += pt_is(&tok, "?");
                SPACE();
                pt_put(t, &tok);
                no_space = false;
            }
        } else {
            bool is_key = in_object && ternary == 0 && has_next && pt_is(&next, ":") &&
                (pt_is(&prev, "{") || pt_is(&prev, ","));
            if (!(tok.kind == PT_TEMPLATE && callee))
                SPACE();
            no_space = false;
            if (tok.kind == PT_STRING && is_key && pt_string_is_name(&tok)) {
                dbuf_put(out, tok.p + 1, tok.len - 2);
                t->last = (PToken){ PT_WORD, tok.p + 1, tok.len - 2 };
            } else if (tok.kind == PT_STRING) {
                pt_put_string(t, &tok);
            } else if (tok.kind == PT_NUMBER) {
                pt_put_number(t, &tok);
            } else if (tok.kind == PT_WORD && has_next && pt_is(&next, "=>") &&
                       !pt_is(&prev, ")")) {
                dbuf_putc(out, '(');
                pt_put(t, &tok);
                dbuf_putc(out, ')');
            } else if (tok.kind == PT_WORD && !is_key && !pt_is(&prev, ".") && !pt_is(&prev, "?.") &&
                       pt_in_list(&tok, "true false undefined")) {
                /* as in Bun: (void 0).x, (!0)() */
                bool wrap = has_next && pt_in_list(&next, ". ?. [ (");
                if (wrap)
                    dbuf_putc(out, '(');
                dbuf_putstr(out, *tok.p == 't' ? "!0" : *tok.p == 'f' ? "!1" : "void 0");
                if (wrap)
                    dbuf_putc(out, ')');
                t->last = tok;
            } else {
                pt_put(t, &tok);
            }
        }
#undef SPACE
        prev = t->last;
    }
}

static void js_put_source(JSContext *ctx, DynBuf *out, JSSourceText *t,
                          uint32_t start, uint32_t end)
{
    DynBuf tmp;
    PText u;
    uint32_t i, p = start;

    if (t->raw) {
        dbuf_put(out, t->buf + start, end - start);
        return;
    }
    js_dbuf_init(ctx, &tmp);
    for (i = 0; i < t->erased_len; i += 2) {
        if (t->erased[i] >= p && t->erased[i + 1] <= end) {
            dbuf_put(&tmp, t->buf + p, t->erased[i] - p);
            dbuf_putc(&tmp, ' ');
            p = t->erased[i + 1];
        }
    }
    dbuf_put(&tmp, t->buf + p, end - p);
    if (!tmp.error) {
        memset(&u, 0, sizeof(u));
        u.ctx = ctx;
        u.out = out;
        u.last.p = "";
        u.p = (char *)tmp.buf;
        u.end = u.p + tmp.size;
        pt_print(&u, 0);
    }
    dbuf_free(&tmp);
}

/* ---------- the messages ---------- */

static JSValue js_throw_dbuf(JSContext *ctx, JSErrorEnum error_num, DynBuf *s)
{
    JSStackFrame *sf = ctx->rt->current_stack_frame;
    bool add_backtrace = !sf || JS_GetFunctionBytecode(sf->cur_func) == NULL;
    JSValue obj;

    dbuf_putc(s, '\0');
    obj = s->error ? JS_EXCEPTION : JS_MakeError2(ctx, error_num, add_backtrace, (char *)s->buf);
    dbuf_free(s);
    if (JS_IsException(obj)) {
        if (!ctx->rt->in_out_of_memory && JS_IsUninitialized(ctx->rt->current_exception))
            return JS_ThrowOutOfMemory(ctx);
        return JS_EXCEPTION;
    }
    return JS_Throw(ctx, obj);
}

/* the name of the class of an object, without running any code */
static void js_put_class_name(JSContext *ctx, DynBuf *s, JSValueConst obj)
{
    JSObject *p = JS_VALUE_GET_OBJ(obj), *q;
    char buf[ATOM_GET_STR_BUF_SIZE];
    JSProperty *pr;
    JSShapeProperty *prs;
    int i;

    if (p->class_id == JS_CLASS_PROXY) {
        dbuf_putstr(s, "ProxyObject");
        return;
    }
    if (p == JS_VALUE_GET_OBJ(ctx->global_obj)) {
        dbuf_putstr(s, "JSGlobalProxy");
        return;
    }
    if (p->class_id == JS_CLASS_OBJECT || JS_IsFunction(ctx, obj)) {
        /* Math and JSON have their own name */
        for (i = 0, q = p; q && i < 1000 && q->class_id != JS_CLASS_PROXY; q = q->shape->proto, i++) {
            prs = find_own_property(&pr, q, JS_ATOM_constructor);
            if (prs) {
                if ((prs->flags & JS_PROP_TMASK) == JS_PROP_NORMAL && JS_IsFunction(ctx, pr->u.value)) {
                    const char *name = get_func_name(ctx, pr->u.value);
                    if (name && *name)
                        dbuf_putstr(s, name);
                    JS_FreeCString(ctx, name);
                    if (name && *name)
                        return;
                }
                break;
            }
        }
        dbuf_putstr(s, "Object");
        return;
    }
    dbuf_putstr(s, JS_AtomGetStr(ctx, buf, sizeof(buf), ctx->rt->class_array[p->class_id].class_name));
}

/* a value in a message; `is_new`: as it is after `new` */
static void js_put_value(JSContext *ctx, DynBuf *s, JSValueConst val, bool is_new)
{
    const char *str;
    size_t len;
    JSValue desc;

    switch (JS_VALUE_GET_NORM_TAG(val)) {
    case JS_TAG_OBJECT:
        if (is_new && JS_IsFunction(ctx, val)) {
            dbuf_putstr(s, "function");
            return;
        }
        if (!is_new)
            dbuf_putstr(s, "an instance of ");
        js_put_class_name(ctx, s, val);
        return;
    case JS_TAG_SYMBOL:
        if (!is_new) {
            dbuf_putstr(s, "a Symbol");
            return;
        }
        desc = js_symbol_toString(ctx, val, 0, NULL);
        str = JS_ToCString(ctx, desc);
        JS_FreeValue(ctx, desc);
        dbuf_putstr(s, str ? str : "Symbol()");
        JS_FreeCString(ctx, str);
        return;
    case JS_TAG_STRING:
    case JS_TAG_STRING_ROPE:
        str = JS_ToCStringLen(ctx, &len, val);
        if (str) {
            dbuf_putc(s, '"');
            dbuf_put(s, str, len);
            dbuf_putc(s, '"');
        }
        JS_FreeCString(ctx, str);
        return;
    default:
        str = JS_ToCString(ctx, val);
        dbuf_putstr(s, str ? str : "undefined");
        JS_FreeCString(ctx, str);
        return;
    }
}

/* `fmt` has a % where the name of the running C function goes */
static JSValue js_throw_method(JSContext *ctx, JSErrorEnum error_num, const char *fmt)
{
    JSStackFrame *sf = ctx->rt->current_stack_frame;
    const char *name = sf ? get_func_name(ctx, sf->cur_func) : NULL, *p = name ? name : "", *q;
    DynBuf s;

    if (!strncmp(p, "get ", 4))
        p += 4;
    js_dbuf_init(ctx, &s);
    for (; (q = strchr(fmt, '%')); fmt = q + 1) {
        dbuf_put(&s, fmt, q - fmt);
        dbuf_putstr(&s, p);
    }
    dbuf_putstr(&s, fmt);
    JS_FreeCString(ctx, name);
    return js_throw_dbuf(ctx, error_num, &s);
}

static JSValue js_throw_type(JSContext *ctx, const char *fmt)
{
    return js_throw_method(ctx, JS_TYPE_ERROR, fmt);
}

/* the first argument of a method must be a function */
static int check_callback(JSContext *ctx, JSValueConst func, const char *fmt)
{
    if (likely(JS_IsFunction(ctx, func)))
        return 0;
    js_throw_type(ctx, fmt);
    return -1;
}

/* the frame whose expression failed: the caller of the C functions */
static JSStackFrame *js_script_frame(JSContext *ctx)
{
    JSStackFrame *sf = ctx->rt->current_stack_frame;
    while (sf && !JS_GetFunctionBytecode(sf->cur_func))
        sf = sf->prev_frame;
    return sf;
}

static bool js_in_script(JSContext *ctx)
{
    JSStackFrame *sf = ctx->rt->current_stack_frame;
    return sf && JS_GetFunctionBytecode(sf->cur_func);
}

/* `val` is null or undefined. False if the text is not known; then nothing is
   thrown. */
static bool js_throw_not_object(JSContext *ctx, JSNoteKind kind, JSValueConst val)
{
    JSExprText e;
    DynBuf s;

    if (js_in_script(ctx)) {
        if (!js_find_expr(ctx, ctx->rt->current_stack_frame, kind, &e))
            return false;
    } else if (!js_find_expr(ctx, js_script_frame(ctx), JS_NOTE_CALL, &e) &&
               !js_find_expr(ctx, js_script_frame(ctx), JS_NOTE_NEW, &e)) {
        return false;
    }
    js_dbuf_init(ctx, &s);
    dbuf_printf(&s, "%s is not an object (evaluating '", JS_IsNull(val) ? "null" : "undefined");
    js_put_source(ctx, &s, e.text, e.start, e.end);
    dbuf_putstr(&s, "')");
    js_throw_dbuf(ctx, JS_TYPE_ERROR, &s);
    return true;
}

// The callee of a call, alone: as in Bun, a literal that became void 0, !0
// or !1 keeps the parentheses that it has in the call, (void 0)().
static void js_put_callee(JSContext *ctx, DynBuf *out, JSExprText *e)
{
    size_t at = out->size, n;
    const char *lit;

    js_put_source(ctx, out, e->text, e->start, e->mid);
    if (out->error)
        return;
    n = out->size - at;
    lit = n == 6 && !memcmp(out->buf + at, "void 0", 6) ? "void 0" :
          n == 2 && !memcmp(out->buf + at, "!0", 2) ? "!0" :
          n == 2 && !memcmp(out->buf + at, "!1", 2) ? "!1" : NULL;
    if (lit) {
        out->size = at;
        dbuf_putc(out, '(');
        dbuf_putstr(out, lit);
        dbuf_putc(out, ')');
    }
}

/* what is in `func_obj` was called */
static JSValue js_throw_not_function(JSContext *ctx, JSValueConst func_obj)
{
    JSStackFrame *sf = ctx->rt->current_stack_frame;
    JSExprText e;
    DynBuf s;

    js_dbuf_init(ctx, &s);
    if (js_find_expr(ctx, sf, JS_NOTE_CALL, &e)) {
        js_put_callee(ctx, &s, &e);
        dbuf_putstr(&s, " is not a function. (In '");
        js_put_source(ctx, &s, e.text, e.start, e.end);
        dbuf_putstr(&s, "', '");
        js_put_callee(ctx, &s, &e);
        dbuf_putstr(&s, "' is ");
        js_put_value(ctx, &s, func_obj, false);
        dbuf_putc(&s, ')');
    } else {
        js_put_value(ctx, &s, func_obj, true);
        dbuf_putstr(&s, " is not a function");
        if (js_find_expr(ctx, sf, JS_NOTE_TEMPLATE, &e)) {
            dbuf_putstr(&s, " (near '...");
            js_put_source(ctx, &s, e.text, e.start, e.end);
            dbuf_putstr(&s, "...')");
        }
    }
    return js_throw_dbuf(ctx, JS_TYPE_ERROR, &s);
}

static JSValue js_throw_not_constructor(JSContext *ctx, JSValueConst func_obj)
{
    JSExprText e;
    DynBuf s;

    js_dbuf_init(ctx, &s);
    js_put_value(ctx, &s, func_obj, true);
    dbuf_putstr(&s, " is not a constructor");
    if (js_find_expr(ctx, js_script_frame(ctx), JS_NOTE_NEW, &e)) {
        dbuf_putstr(&s, " (evaluating '");
        js_put_source(ctx, &s, e.text, e.start, e.end);
        /* Bun rewrites `new A()` as `new A` */
        if (!e.text->raw && !s.error && s.size > 2 && !memcmp(s.buf + s.size - 2, "()", 2))
            s.size -= 2;
        dbuf_putstr(&s, "')");
    }
    return js_throw_dbuf(ctx, JS_TYPE_ERROR, &s);
}

/* `in` and `instanceof`: "b<what> (evaluating 'a in b')" */
static JSValue js_throw_right_operand(JSContext *ctx, JSNoteKind kind,
                                      JSValueConst val, const char *what)
{
    JSExprText e;
    DynBuf s;
    bool found = js_find_expr(ctx, ctx->rt->current_stack_frame, kind, &e);

    js_dbuf_init(ctx, &s);
    if (found)
        js_put_source(ctx, &s, e.text, e.mid, e.end);
    else
        js_put_value(ctx, &s, val, true);
    dbuf_putstr(&s, what);
    if (found) {
        dbuf_putstr(&s, " (evaluating '");
        js_put_source(ctx, &s, e.text, e.start, e.end);
        dbuf_putstr(&s, "')");
    }
    return js_throw_dbuf(ctx, JS_TYPE_ERROR, &s);
}

static JSValue js_throw_private(JSContext *ctx, const char *what)
{
    JSExprText e;
    DynBuf s;

    js_dbuf_init(ctx, &s);
    dbuf_putstr(&s, what);
    if (js_find_expr(ctx, ctx->rt->current_stack_frame, JS_NOTE_PRIVATE, &e)) {
        dbuf_putstr(&s, " (evaluating '");
        js_put_source(ctx, &s, e.text, e.start, e.end);
        dbuf_putstr(&s, "')");
    }
    return js_throw_dbuf(ctx, JS_TYPE_ERROR, &s);
}

/* the method of an object that is not of the class `class_id` */
static JSValue js_throw_invalid_class(JSContext *ctx, JSValueConst obj, int class_id)
{
    char buf[ATOM_GET_STR_BUF_SIZE];
    const char *name = JS_AtomGetStr(ctx, buf, sizeof(buf), ctx->rt->class_array[class_id].class_name);
    JSExprText e;
    DynBuf s;

    switch (class_id) {
    case JS_CLASS_MAP:
    case JS_CLASS_SET:
        if (!JS_IsObject(obj) && js_find_expr(ctx, js_script_frame(ctx), JS_NOTE_CALL, &e)) {
            js_dbuf_init(ctx, &s);
            js_put_value(ctx, &s, obj, true);
            dbuf_putstr(&s, " is not an object (evaluating '");
            js_put_source(ctx, &s, e.text, e.start, e.end);
            dbuf_putstr(&s, "')");
            return js_throw_dbuf(ctx, JS_TYPE_ERROR, &s);
        }
        return JS_ThrowTypeError(ctx, "%s operation called on non-%s object", name, name);
    case JS_CLASS_WEAKMAP:
    case JS_CLASS_WEAKSET:
    case JS_CLASS_WEAK_REF:
    case JS_CLASS_FINALIZATION_REGISTRY:
        if (!JS_IsObject(obj))
            return JS_ThrowTypeError(ctx, "Called %s function on non-object", name);
        return JS_ThrowTypeError(ctx, "Called %s function on a non-%s object", name, name);
    case JS_CLASS_ARRAY_BUFFER:
    case JS_CLASS_SHARED_ARRAY_BUFFER:
        return JS_ThrowTypeError(ctx, "Receiver must be %s", name);
    case JS_CLASS_DATAVIEW:
        return JS_ThrowTypeError(ctx, "Receiver of DataView method must be a DataView");
    case JS_CLASS_PROMISE:
        return JS_ThrowTypeError(ctx, "|this| is not a Promise");
    case JS_CLASS_REGEXP:
        return JS_ThrowTypeError(ctx, "Builtin RegExp exec can only be called on a RegExp object");
    default:
        return JS_ThrowTypeError(ctx, "%s object expected", name);
    }
}

static JSValue js_throw_not_iterable(JSContext *ctx, JSValueConst val)
{
    switch (JS_VALUE_GET_NORM_TAG(val)) {
    case JS_TAG_OBJECT:
        return JS_ThrowTypeError(ctx, "{} is not iterable");
    case JS_TAG_INT:
    case JS_TAG_FLOAT64:
        return JS_ThrowTypeError(ctx, "number is not iterable");
    case JS_TAG_BOOL:
        return JS_ThrowTypeError(ctx, "%s is not iterable", JS_VALUE_GET_BOOL(val) ? "true" : "false");
    default:
        return JS_ThrowTypeError(ctx, "value is not iterable");
    }
}

/* quickjs-ng compatibility macros for quickts */
#ifndef BOOL
#define BOOL bool
#endif
#ifndef TRUE
#define TRUE true
#endif
#ifndef FALSE
#define FALSE false
#endif
#ifndef unlikely
#define unlikely js_unlikely
#endif
#ifndef likely
#define likely js_likely
#endif
/*
 * quickts - TypeScript and JSX inside the QuickJS parser.
 *
 * Included from core/compiler/emit.c, a part of tuxpo.c, after js_parse_seek_token()
 * so it can use the tokenizer, the position save/restore helpers and js_parse_error().
 *
 * This file is *erasure*: types are consumed as tokens and nothing is
 * emitted, so the bytecode is identical to what the same file with the types
 * stripped would produce. The two constructs that need real code generation
 * live next door: quickts_enum.h and quickts_jsx.h. (Constructor parameter
 * properties are the third, and are here because they hang off the parameter
 * list.)
 *
 * Deliberately not handled (see README.md, "What is not supported"):
 *   - method and function overload signatures
 *   - a namespace that declares values (rejected, not erased)
 *   - decorators (QuickJS has none)
 */

#define TS_MAX_DEPTH 96

static int js_parse_skip_parens_token(JSParseState *s, int *pbits,
                                      BOOL no_line_terminator);

/* ---------------------------------------------------------------- helpers */

/* Several constructs are decided by trying a type parse and backing out:
   `f<T>(x)` versus `f < T > (x)`, `(a): T => b` versus `c ? (a) : b`. During
   those attempts a failure is an answer, not an error, so it must not build
   a JSError with a backtrace -- doing that turned every '<' comparison in a
   36 KB app into an exception object and cost 54% of the parse time. */
#define ts_error(s, msg) ((s)->ts_quiet ? -1 : js_parse_error(s, msg))

static int ts_expect(JSParseState *s, int tok)
{
    if (s->token.val != tok) {
        if (s->ts_quiet)
            return -1;
        return js_parse_expect(s, tok);
    }
    return next_token(s);
}

/* Drop whatever exception a speculative parse left behind. */
static void ts_clear_error(JSParseState *s)
{
    JS_FreeValue(s->ctx, JS_GetException(s->ctx));
}

/* TRUE if the current token is the unescaped identifier `kw`. Compares the
   source bytes rather than an atom so quickjs-atom.h stays untouched: adding
   atoms there shifts every TOK_* value and the bytecode atom table.
   s->buf_ptr sits exactly one past the end of the current token. */
static BOOL ts_is_word(JSParseState *s, const char *kw)
{
    size_t len = strlen(kw);

    if (s->token.val != TOK_IDENT || s->token.u.ident.has_escape)
        return FALSE;
    if ((size_t)(s->buf_ptr - s->token.ptr) != len)
        return FALSE;
    return memcmp(s->token.ptr, kw, len) == 0;
}

/* Cheap raw lookahead: is the token after the current one the word `kw`?
   Reads source bytes rather than lexing, because the enum hook fires on
   every `const` in the file and a get_pos/next_token/seek_token round trip
   there cost 9% of the parse time on a 36 KB app. */
static BOOL ts_next_word_is(JSParseState *s, const char *kw)
{
    const uint8_t *p = s->buf_ptr, *end = s->buf_end;
    size_t len = strlen(kw);
    int c;

    for (;;) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' ||
                           *p == '\r' || *p == '\f' || *p == '\v'))
            p++;
        if (p + 1 < end && p[0] == '/' && p[1] == '/') {
            p += 2;
            while (p < end && *p != '\n')
                p++;
            continue;
        }
        if (p + 1 < end && p[0] == '/' && p[1] == '*') {
            p += 2;
            while (p + 1 < end && !(p[0] == '*' && p[1] == '/'))
                p++;
            p = (p + 1 < end) ? p + 2 : end;
            continue;
        }
        break;
    }
    if ((size_t)(end - p) < len || memcmp(p, kw, len) != 0)
        return FALSE;
    if ((size_t)(end - p) == len)
        return TRUE;
    c = p[len];
    return !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
             (c >= '0' && c <= '9') || c == '_' || c == '$' || c >= 128);
}

/* TRUE if the current token's source starts with '>' (i.e. it is one of
   > >= >> >>= >>> >>>=). Inside a type these must be split. */
static BOOL ts_starts_with_gt(JSParseState *s)
{
    switch (s->token.val) {
    case '>':
    case TOK_GTE:
    case TOK_SAR:
    case TOK_SAR_ASSIGN:
    case TOK_SHR:
    case TOK_SHR_ASSIGN:
        return TRUE;
    }
    return FALSE;
}

/* Consume exactly one '>' out of a >/>=/>>/>>>/... token by re-lexing from
   one byte past the token start. */
static __exception int ts_next_gt(JSParseState *s)
{
    s->buf_ptr = s->token.ptr + 1;
    s->got_lf = FALSE;
    return next_token(s);
}

/* TRUE if the current token's source starts with '<' as '<' or '<<'. Inside
   types and type-argument lists, '<<' opens two nested '<' regions
   (e.g. `new Wrapper<<T>(x: T) => Promise<T>>(...)`). */
static BOOL ts_starts_with_lt(JSParseState *s)
{
    return s->token.val == '<' || s->token.val == TOK_SHL;
}

/* Consume exactly one '<' out of a '<' or '<<' token. */
static __exception int ts_next_lt(JSParseState *s)
{
    if (s->token.val == TOK_SHL) {
        s->buf_ptr = s->token.ptr + 1;
        s->got_lf = FALSE;
        return next_token(s);
    }
    return next_token(s);
}

static __exception int ts_skip_type(JSParseState *s);

/* Skip a balanced ( ) / [ ] / { } / < > region, current token being the
   opener; leaves the token after the closer current. */
static __exception int ts_skip_bracketed(JSParseState *s)
{
    char stack[TS_MAX_DEPTH];
    int sp = 0;

    for (;;) {
        int t = s->token.val;

        if (t == TOK_EOF)
            return ts_error(s, "unexpected end of input in TypeScript type");

        if (t == '(' || t == '[' || t == '{' || t == '<') {
            if (sp >= TS_MAX_DEPTH)
                return ts_error(s, "TypeScript type nested too deeply");
            stack[sp++] = (char)t;
            if (next_token(s))
                return -1;
            continue;
        }
        if (t == TOK_SHL && (sp == 0 || stack[sp - 1] == '<')) {
            if (sp >= TS_MAX_DEPTH)
                return ts_error(s, "TypeScript type nested too deeply");
            stack[sp++] = '<';
            if (ts_next_lt(s))
                return -1;
            continue;
        }
        if (t == TOK_TEMPLATE) {
            /* `a${ ... }b`: the '}' that closes the hole resumes the
               template, exactly as js_parse_skip_parens_token() does. */
            if (s->token.u.str.sep != '`') {
                if (sp >= TS_MAX_DEPTH)
                    return ts_error(s, "TypeScript type nested too deeply");
                stack[sp++] = '`';
                if (next_token(s))
                    return -1;
                continue;
            }
            /* the closing part of the template */
            if (next_token(s))
                return -1;
            if (sp == 0)
                return 0;
            continue;
        }
        if (t == ')' || t == ']' || t == '}') {
            char want = t == ')' ? '(' : t == ']' ? '[' : '{';
            if (sp > 0 && t == '}' && stack[sp - 1] == '`') {
                sp--;
                free_token(s, &s->token);
                s->got_lf = FALSE;
                if (js_parse_template_part(s, s->buf_ptr))
                    return -1;
                continue;
            }
            if (sp == 0 || stack[sp - 1] != want)
                return ts_error(s, "unbalanced TypeScript type");
            sp--;
            if (next_token(s))
                return -1;
            if (sp == 0)
                return 0;
            continue;
        }
        if (ts_starts_with_gt(s)) {
            if (sp > 0 && stack[sp - 1] == '<') {
                sp--;
                if (ts_next_gt(s))
                    return -1;
                if (sp == 0)
                    return 0;
                continue;
            }
            if (ts_next_gt(s))
                return -1;
            continue;
        }
        if (next_token(s))
            return -1;
    }
}

/* ------------------------------------------------------------------ types */

/* The name of a type, a parameter or a type parameter: not a reserved word */
static BOOL ts_is_binding_name(JSParseState *s)
{
    int t = s->token.val;

    return t == TOK_IDENT || t == TOK_USING ||
        (t >= TOK_IMPLEMENTS && t <= TOK_AWAIT);
}

/* ';', or what lets it be left out */
static __exception int ts_decl_end(JSParseState *s)
{
    if (s->token.val == ';')
        return next_token(s);
    if (s->got_lf || s->token.val == '}' || s->token.val == TOK_EOF)
        return 0;
    return ts_error(s, "expecting ';'");
}

static __exception int ts_annotation(JSParseState *s);
static __exception int ts_params(JSParseState *s);
static int ts_param_modifiers(JSParseState *s);
static __exception int ts_skip_param_decorators(JSParseState *s);

/* `<T, in out U extends V = W>`, the current token being '<' */
static __exception int ts_skip_type_params(JSParseState *s)
{
    if (ts_next_lt(s))
        return -1;
    for (;;) {
        for (;;) {
            if (s->token.val == TOK_CONST || s->token.val == TOK_IN) {
                if (next_token(s))
                    return -1;
            } else if (ts_is_word(s, "out")) {
                int t = peek_token(s, FALSE);
                if (t == ',' || t == '>' || t == '=' || t == TOK_EXTENDS)
                    break;              /* it is the name */
                if (next_token(s))
                    return -1;
            } else {
                break;
            }
        }
        if (!ts_is_binding_name(s))
            return ts_error(s, "type parameter name expected");
        if (next_token(s))
            return -1;
        if (s->token.val == TOK_EXTENDS && (next_token(s) || ts_skip_type(s)))
            return -1;
        if (s->token.val == '=' && (next_token(s) || ts_skip_type(s)))
            return -1;
        if (s->token.val != ',')
            break;
        if (next_token(s))
            return -1;
        if (ts_starts_with_gt(s))
            break;
    }
    if (!ts_starts_with_gt(s))
        return ts_error(s, "'>' expected after the type parameters");
    return ts_next_gt(s);
}

/* `<T, U>`, the current token being '<' or '<<' */
static __exception int ts_skip_type_args(JSParseState *s)
{
    if (ts_next_lt(s))
        return -1;
    for (;;) {
        if (ts_skip_type(s))
            return -1;
        if (s->token.val != ',')
            break;
        if (next_token(s))
            return -1;
    }
    if (!ts_starts_with_gt(s))
        return ts_error(s, "'>' expected after the type arguments");
    return ts_next_gt(s);
}

/* An expression that is left out, up to ',' or `close` */
static __exception int ts_skip_value(JSParseState *s, int close)
{
    if (s->token.val == ',' || s->token.val == close)
        return ts_error(s, "expression expected");
    while (s->token.val != ',' && s->token.val != close) {
        if (s->token.val == TOK_EOF)
            return ts_error(s, "unexpected end of input");
        if (s->token.val == '(' || s->token.val == '[' || s->token.val == '{') {
            if (ts_skip_bracketed(s))
                return -1;
        } else if (next_token(s)) {
            return -1;
        }
    }
    return 0;
}

/* Parameters up to `close`, which is consumed. Used for the ones of a type or
   of a signature without a body; nothing is emitted. */
static __exception int ts_param_list(JSParseState *s, int close)
{
    while (s->token.val != close) {
        if (s->token.val == '@' && ts_skip_param_decorators(s))
            return -1;
        if (ts_param_modifiers(s) < 0)
            return -1;
        if (s->token.val == TOK_ELLIPSIS && next_token(s))
            return -1;
        if (s->token.val == '{' || s->token.val == '[') {
            if (ts_skip_bracketed(s))
                return -1;
        } else if (ts_is_binding_name(s) || s->token.val == TOK_THIS) {
            if (next_token(s))
                return -1;
        } else {
            return ts_error(s, "parameter name expected");
        }
        if (s->token.val == '?' && next_token(s))
            return -1;
        if (ts_annotation(s))
            return -1;
        if (s->token.val == '=') {
            /* an initializer is an error of the type checker */
            if (next_token(s) || ts_skip_value(s, close))
                return -1;
        }
        if (s->token.val == close)
            break;
        if (ts_expect(s, ','))
            return -1;
    }
    return next_token(s);
}

/* `(a: T, b?: U)` */
static __exception int ts_params(JSParseState *s)
{
    if (ts_expect(s, '('))
        return -1;
    return ts_param_list(s, ')');
}

/* `<T>(a: T): U` and the end of a type member */
static __exception int ts_member_end(JSParseState *s)
{
    if (s->token.val == ',')
        return next_token(s);
    return ts_decl_end(s);
}

static __exception int ts_signature(JSParseState *s)
{
    if (s->token.val == '<' && ts_skip_type_params(s))
        return -1;
    if (ts_params(s) || ts_annotation(s))
        return -1;
    return 0;
}

/* Current token is '('. TRUE when it opens the parameters of a function type
   rather than a parenthesised type. This is the rule that keeps
   `c ? (a) : (b) => d` a conditional expression and `(a): ((b) => c) => d` an
   arrow function -- same test TypeScript uses. */
static BOOL ts_paren_is_param_list(JSParseState *s)
{
    JSParsePos pos;
    BOOL ret = FALSE;
    int t;

    js_parse_get_pos(s, &pos);
    s->ts_quiet++;
    if (next_token(s))
        goto done;
    if (s->token.val == ')' || s->token.val == TOK_ELLIPSIS || s->token.val == '@') {
        ret = TRUE;
        goto done;
    }
    if (ts_param_modifiers(s) < 0)
        goto done;
    if (s->token.val == '{' || s->token.val == '[') {
        if (ts_skip_bracketed(s))
            goto done;
    } else if (ts_is_binding_name(s) || s->token.val == TOK_THIS) {
        if (next_token(s))
            goto done;
    } else {
        goto done;
    }
    t = s->token.val;
    ret = (t == ':' || t == ',' || t == '?' || t == '=' ||
           (t == ')' && next_token(s) == 0 && s->token.val == TOK_ARROW));
 done:
    s->ts_quiet--;
    ts_clear_error(s);
    if (js_parse_seek_token(s, &pos))
        return FALSE;
    return ret;
}

/* The rest of a function type, the current token being '<' or '(' */
static __exception int ts_function_type(JSParseState *s)
{
    if (s->token.val == '<' && ts_skip_type_params(s))
        return -1;
    if (ts_params(s) || ts_expect(s, TOK_ARROW))
        return -1;
    return ts_skip_type(s);
}

/* Current token is '[' in a type literal: `[key: string]: T`? */
static BOOL ts_is_index_signature(JSParseState *s)
{
    JSParsePos pos;
    BOOL ret = FALSE;
    int t;

    js_parse_get_pos(s, &pos);
    s->ts_quiet++;
    if (next_token(s))
        goto done;
    if (s->token.val == TOK_ELLIPSIS || s->token.val == ']') {
        ret = TRUE;
        goto done;
    }
    t = ts_param_modifiers(s);
    if (t != 0) {
        ret = t > 0;
        goto done;
    }
    if (!ts_is_binding_name(s) || next_token(s))
        goto done;
    t = s->token.val;
    if (t == '?') {
        if (next_token(s))
            goto done;
        t = s->token.val;
        ret = (t == ':' || t == ',' || t == ']');
    } else {
        ret = (t == ':' || t == ',');
    }
 done:
    s->ts_quiet--;
    ts_clear_error(s);
    if (js_parse_seek_token(s, &pos))
        return FALSE;
    return ret;
}

static BOOL ts_is_member_name(JSParseState *s)
{
    return token_is_ident(s->token.val) || s->token.val == TOK_STRING ||
        s->token.val == TOK_NUMBER || s->token.val == TOK_PRIVATE_NAME;
}

static BOOL ts_is_member_modifier(JSParseState *s)
{
    switch (s->token.val) {
    case TOK_PUBLIC:
    case TOK_PRIVATE:
    case TOK_PROTECTED:
    case TOK_STATIC:
        return TRUE;
    }
    return ts_is_word(s, "readonly") || ts_is_word(s, "public") ||
        ts_is_word(s, "private") || ts_is_word(s, "protected") ||
        ts_is_word(s, "static") || ts_is_word(s, "abstract") ||
        ts_is_word(s, "declare") || ts_is_word(s, "override") ||
        ts_is_word(s, "async") || ts_is_word(s, "accessor");
}

/* A member of an interface or of a type literal, with its separator */
static __exception int ts_type_member(JSParseState *s)
{
    BOOL is_accessor = FALSE;

    if (s->token.val == '(' || s->token.val == '<') {
        if (ts_signature(s))
            return -1;
        return ts_member_end(s);
    }
    if (s->token.val == TOK_NEW) {
        if (next_token(s))
            return -1;
        if (s->token.val != '(' && s->token.val != '<')
            goto have_name;
        if (ts_signature(s))
            return -1;
        return ts_member_end(s);
    }
    /* a modifier can also be the name of the member */
    while (ts_is_member_modifier(s)) {
        if (next_token(s))
            return -1;
        if (s->got_lf || !(s->token.val == '[' || ts_is_member_name(s)))
            goto have_name;
    }
    if (ts_is_word(s, "get") || ts_is_word(s, "set")) {
        if (next_token(s))
            return -1;
        if (!(s->token.val == '[' || ts_is_member_name(s)))
            goto have_name;
        is_accessor = TRUE;
    }
    if (s->token.val == '[') {
        if (!is_accessor && ts_is_index_signature(s)) {
            if (next_token(s) || ts_param_list(s, ']') || ts_annotation(s))
                return -1;
            return ts_member_end(s);
        }
        if (ts_skip_bracketed(s))
            return -1;
    } else if (s->token.val == TOK_PRIVATE_NAME) {
        return ts_error(s, "private names are not allowed outside class bodies");
    } else if (ts_is_member_name(s)) {
        if (next_token(s))
            return -1;
    } else {
        return ts_error(s, "property or signature expected");
    }
 have_name:
    if (s->token.val == '?' && next_token(s))
        return -1;
    if (is_accessor || s->token.val == '(' || s->token.val == '<') {
        if (ts_signature(s))
            return -1;
        if (is_accessor && s->token.val == '{')
            return ts_skip_bracketed(s);
    } else if (ts_annotation(s)) {
        return -1;
    }
    return ts_member_end(s);
}

/* The body of an interface, or a type literal; the current token is '{' */
static __exception int ts_type_members(JSParseState *s)
{
    if (js_check_stack_overflow(s->ctx->rt, 0)) {
        if (!s->ts_quiet)
            (void)JS_ThrowStackOverflow(s->ctx);
        return -1;
    }
    if (ts_expect(s, '{'))
        return -1;
    while (s->token.val != '}') {
        if (ts_type_member(s))
            return -1;
    }
    return next_token(s);
}

/* Current token is '{': `{ readonly [K in T]?: U }`? */
static BOOL ts_is_mapped_type(JSParseState *s)
{
    JSParsePos pos;
    BOOL ret = FALSE;
    int t = peek_token(s, FALSE);

    if (t == '+' || t == '-')
        return TRUE;
    if (t != '[' && !ts_next_word_is(s, "readonly"))
        return FALSE;
    js_parse_get_pos(s, &pos);
    s->ts_quiet++;
    if (next_token(s) == 0 &&
        !(ts_is_word(s, "readonly") && next_token(s)) &&
        s->token.val == '[' && next_token(s) == 0 && ts_is_binding_name(s) &&
        next_token(s) == 0)
        ret = (s->token.val == TOK_IN);
    s->ts_quiet--;
    ts_clear_error(s);
    if (js_parse_seek_token(s, &pos))
        return FALSE;
    return ret;
}

static __exception int ts_object_type(JSParseState *s)
{
    if (!ts_is_mapped_type(s))
        return ts_type_members(s);
    if (next_token(s))                          /* '{' */
        return -1;
    if ((s->token.val == '+' || s->token.val == '-') && next_token(s))
        return -1;
    if (ts_is_word(s, "readonly") && next_token(s))
        return -1;
    if (ts_expect(s, '['))
        return -1;
    if (!ts_is_binding_name(s))
        return ts_error(s, "type parameter name expected");
    if (next_token(s) || ts_expect(s, TOK_IN) || ts_skip_type(s))
        return -1;
    if (ts_is_word(s, "as") && (next_token(s) || ts_skip_type(s)))
        return -1;
    if (ts_expect(s, ']'))
        return -1;
    if ((s->token.val == '+' || s->token.val == '-') && next_token(s))
        return -1;
    if (s->token.val == '?' && next_token(s))
        return -1;
    if (ts_annotation(s))
        return -1;
    if (s->token.val != '}' && ts_member_end(s))
        return -1;
    return ts_expect(s, '}');
}

/* `[A, b: B, c?: C, ...D[]]` */
static __exception int ts_tuple_type(JSParseState *s)
{
    JSParsePos pos;

    if (next_token(s))                          /* '[' */
        return -1;
    while (s->token.val != ']') {
        if (s->token.val == TOK_ELLIPSIS && next_token(s))
            return -1;
        if (token_is_ident(s->token.val)) {
            int t = peek_token(s, FALSE);
            if (t == ':' || t == '?') {
                js_parse_get_pos(s, &pos);
                if (next_token(s))
                    return -1;
                if (s->token.val == '?' && next_token(s))
                    return -1;
                if (s->token.val == ':') {      /* a named element */
                    if (next_token(s))
                        return -1;
                } else if (js_parse_seek_token(s, &pos)) {
                    return -1;
                }
            }
        }
        if (ts_skip_type(s))
            return -1;
        if (s->token.val == '?' && next_token(s))
            return -1;
        if (s->token.val != ',')
            break;
        if (next_token(s))
            return -1;
    }
    return ts_expect(s, ']');
}

/* `("m", { with: { type: "json" } })` after `import` in a type */
static __exception int ts_import_type_args(JSParseState *s)
{
    if (ts_expect(s, '(') || ts_skip_type(s))
        return -1;
    if (s->token.val == ',') {
        if (next_token(s))
            return -1;
        if (s->token.val == '{') {
            if (next_token(s))
                return -1;
            if (s->token.val != TOK_WITH && !ts_is_word(s, "assert"))
                return ts_error(s, "expecting 'with'");
            if (next_token(s) || ts_expect(s, ':') || ts_expect(s, '{'))
                return -1;
            while (s->token.val != '}') {
                if (!token_is_ident(s->token.val) && s->token.val != TOK_STRING)
                    return ts_error(s, "identifier or string expected");
                if (next_token(s) || ts_expect(s, ':') || ts_skip_value(s, '}'))
                    return -1;
                if (s->token.val != ',')
                    break;
                if (next_token(s))
                    return -1;
            }
            if (ts_expect(s, '}'))
                return -1;
            if (s->token.val == ',' && next_token(s))
                return -1;
            if (ts_expect(s, '}'))
                return -1;
            if (s->token.val == ',' && next_token(s))
                return -1;
        }
    }
    return ts_expect(s, ')');
}

/* `.b.c<T>` after a name */
static __exception int ts_type_name_rest(JSParseState *s, BOOL is_typeof)
{
    while (s->token.val == '.') {
        if (next_token(s))
            return -1;
        if (!token_is_ident(s->token.val) &&
            !(is_typeof && s->token.val == TOK_PRIVATE_NAME))
            return ts_error(s, "identifier expected");
        if (next_token(s))
            return -1;
    }
    if (ts_starts_with_lt(s) && !s->got_lf)
        return ts_skip_type_args(s);
    return 0;
}

/* One "unit" of a type: a primary plus its postfixes. */
static __exception int ts_skip_type_unit(JSParseState *s)
{
    BOOL t;

    /* prefix type operators */
    for (;;) {
        if (s->token.val == '|' || s->token.val == '&') {
            if (next_token(s))
                return -1;
            continue;
        }
        /* `keyof.X`: a namespace may have the name of an operator */
        if ((ts_is_word(s, "unique") || ts_is_word(s, "keyof") ||
             ts_is_word(s, "readonly") || ts_is_word(s, "infer") ||
             ts_is_word(s, "asserts") || ts_is_word(s, "abstract")) &&
            peek_token(s, false) == '.')
            break;
        if (ts_is_word(s, "unique")) {
            if (next_token(s))
                return -1;
            if (!ts_is_word(s, "symbol"))
                return ts_error(s, "'symbol' expected");
            break;
        }
        if (ts_is_word(s, "keyof") || ts_is_word(s, "readonly") ||
            ts_is_word(s, "infer") ||
            ts_is_word(s, "asserts") || ts_is_word(s, "abstract")) {
            if (next_token(s))
                return -1;
            continue;
        }
        break;
    }

    switch (s->token.val) {
    case '(':
        if (ts_paren_is_param_list(s))
            return ts_function_type(s);
        if (next_token(s) || ts_skip_type(s) || ts_expect(s, ')'))
            return -1;
        break;
    case '<':
        return ts_function_type(s);
    case TOK_NEW:
        if (next_token(s))
            return -1;
        return ts_function_type(s);
    case '[':
        if (ts_tuple_type(s))
            return -1;
        break;
    case '{':
        if (ts_object_type(s))
            return -1;
        break;
    case TOK_TYPEOF:
        /* `typeof x.y<T>`, `typeof import("m").T` */
        if (next_token(s))
            return -1;
        if (s->token.val != TOK_IMPORT) {
            if (!token_is_ident(s->token.val))
                return ts_error(s, "identifier expected");
            if (next_token(s) || ts_type_name_rest(s, TRUE))
                return -1;
            break;
        }
        /* fall through */
    case TOK_IMPORT:
        if (next_token(s) || ts_import_type_args(s) || ts_type_name_rest(s, FALSE))
            return -1;
        break;
    case '-':
        if (next_token(s))
            return -1;
        if (s->token.val != TOK_NUMBER)
            return ts_error(s, "number expected in literal type");
        if (next_token(s))
            return -1;
        break;
    case TOK_TEMPLATE:
        if (s->token.u.str.sep != '`') {
            if (ts_skip_bracketed(s))   /* template literal type with holes */
                return -1;
        } else if (next_token(s)) {
            return -1;
        }
        break;
    case TOK_NUMBER:
    case TOK_STRING:
    case TOK_NULL:
    case TOK_TRUE:
    case TOK_FALSE:
    case TOK_VOID:
    case TOK_THIS:
    case TOK_CONST:   /* `x as const` */
        if (next_token(s))
            return -1;
        break;
    default:
        /* `x: break`: tsc reads a reserved word as the name of a type that it
           does not find, and the type is erased anyway */
        if (!ts_is_binding_name(s) &&
            !(s->token.val >= TOK_FIRST_KEYWORD && s->token.val <= TOK_LAST_KEYWORD))
            return ts_error(s, "TypeScript type expected");
        /* `x as number < y` is a comparison: these take no arguments */
        t = ts_is_word(s, "any") || ts_is_word(s, "unknown") ||
            ts_is_word(s, "number") || ts_is_word(s, "string") ||
            ts_is_word(s, "boolean") || ts_is_word(s, "bigint") ||
            ts_is_word(s, "symbol") || ts_is_word(s, "object") ||
            ts_is_word(s, "never") || ts_is_word(s, "undefined");
        if (next_token(s))
            return -1;
        if (!(t && s->token.val != '.') && ts_type_name_rest(s, FALSE))
            return -1;
        break;
    }

    /* indexed access and arrays */
    while (s->token.val == '[' && !s->got_lf) {
        if (next_token(s))
            return -1;
        if (s->token.val != ']' && ts_skip_type(s))
            return -1;
        if (ts_expect(s, ']'))
            return -1;
    }
    return 0;
}

/* A full type: unions, intersections, conditional types and `x is T`. */
static __exception int ts_skip_type(JSParseState *s)
{
    /* conditional and function types recurse; on a device whose render task
       has a few tens of KB of stack, a pathological type must fail cleanly
       rather than smash it. */
    if (js_check_stack_overflow(s->ctx->rt, 0)) {
        if (s->ts_quiet)
            return -1;
        (void)JS_ThrowStackOverflow(s->ctx);
        return -1;
    }
    if (ts_skip_type_unit(s))
        return -1;
    for (;;) {
        if (s->token.val == '|' || s->token.val == '&') {
            if (next_token(s))
                return -1;
            if (ts_skip_type_unit(s))
                return -1;
            continue;
        }
        if (ts_is_word(s, "is") && !s->got_lf) { /* type predicate: `a is Foo` */
            if (next_token(s))
                return -1;
            if (ts_skip_type_unit(s))
                return -1;
            continue;
        }
        if (s->token.val == TOK_EXTENDS && !s->got_lf) { /* conditional type / constraint */
            if (next_token(s))
                return -1;
            if (ts_skip_type(s))
                return -1;
            if (s->token.val != '?')
                break;
            if (next_token(s))
                return -1;
            if (ts_skip_type(s))
                return -1;
            if (ts_expect(s, ':'))
                return -1;
            if (ts_skip_type(s))
                return -1;
            continue;
        }
        break;
    }
    return 0;
}

/* ------------------------------------------------------------ entry points */

/* `: T` after a binding, a parameter or a parameter list. */
static __exception int ts_annotation(JSParseState *s)
{
    if (!s->ts || s->token.val != ':')
        return 0;
    if (next_token(s))
        return -1;
    return ts_skip_type(s);
}

/* `?` (optional) and `!` (definite assignment) markers before an annotation. */
static __exception int ts_opt_marker(JSParseState *s)
{
    if (!s->ts)
        return 0;
    if (s->token.val == '?' || s->token.val == '!') {
        if (next_token(s))
            return -1;
    }
    return 0;
}

/* Inside the `?` branch of a conditional, `(...) : T => body` is only an
   arrow function if the conditional's own ':' still follows the body:

       a ? (x): number => x : e     arrow in the true branch
       a ? (b) : c => d             conditional; `c => d` is the else branch

   tsc decides this by parsing the arrow and looking at the next token. This
   scans the body instead: a block is skipped whole, an expression is walked
   at bracket depth 0 (nested `?:` pairs counted) until a ':' (arrow) or a
   token that ends the expression (not an arrow). Current token is '=>'. */
static BOOL ts_arrow_body_then_colon(JSParseState *s)
{
    int depth_q = 0;

    if (next_token(s))
        return FALSE;
    if (s->token.val == '{')
        return ts_skip_bracketed(s) == 0 && s->token.val == ':';
    for (;;) {
        int t = s->token.val;
        if (t == '(' || t == '[' || t == '{' || t == TOK_TEMPLATE) {
            if (ts_skip_bracketed(s))
                return FALSE;
            continue;
        }
        if (t == '?') {
            depth_q++;
        } else if (t == ':') {
            if (depth_q == 0)
                return TRUE;
            depth_q--;
        } else if (t == ';' || t == ',' || t == ')' || t == ']' || t == '}' ||
                   t == TOK_EOF) {
            return FALSE;
        }
        if (next_token(s))
            return FALSE;
    }
}

/* Called from js_parse_skip_parens_token() when the token after a closing
   ')' / '}' / ']' is ':'. Parses the annotation and returns the token that
   follows it, so a return type does not hide the '=>' of an arrow function.
   The caller restores the parser position afterwards. */
static int ts_scan_past_annotation(JSParseState *s)
{
    int tok = ':';

    s->ts_quiet++;
    if (next_token(s) == 0 && ts_skip_type(s) == 0) {
        tok = s->token.val;
        if (tok == TOK_ARROW && s->ts_arrow_in_cond &&
            !ts_arrow_body_then_colon(s))
            tok = ':';
    }
    ts_clear_error(s);
    s->ts_quiet--;
    return tok;
}

/* `<T>(x: T) => x` at the head of an expression (the caller has already
   handled an `async` prefix). Returns 1 with the parser left on the '(' so
   the normal arrow path can take over. */
static int ts_try_generic_arrow(JSParseState *s)
{
    JSParsePos pos;

    if (!s->ts || s->token.val != '<')
        return 0;
    js_parse_get_pos(s, &pos);
    s->ts_quiet++;
    if (ts_skip_type_params(s) == 0 && s->token.val == '(' &&
        js_parse_skip_parens_token(s, NULL, TRUE) == TOK_ARROW) {
        s->ts_quiet--;
        return 1;
    }
    s->ts_quiet--;
    ts_clear_error(s);
    if (js_parse_seek_token(s, &pos))
        return -1;
    return 0;
}

/* `a as b`, a type named between the braces of an import or an export. A
   string is only a name of the other module: *pstring is set when it stands
   for a local one. */
static __exception int ts_skip_specifier(JSParseState *s, bool is_export, bool *pstring)
{
    bool is_string = s->token.val == TOK_STRING;

    if (!is_string && !token_is_ident(s->token.val))
        return ts_error(s, "identifier or string expected");
    if (is_string)
        *pstring = true;
    if (next_token(s))
        return -1;
    if (ts_is_word(s, "as")) {
        if (next_token(s))
            return -1;
        if (!(ts_is_binding_name(s) ||
              (is_export && (token_is_ident(s->token.val) || s->token.val == TOK_STRING))))
            return ts_error(s, "identifier expected");
        return next_token(s);
    }
    if (is_string && !is_export)
        return ts_error(s, "expecting 'as'");
    return 0;
}

/* An inline `type` specifier inside `import { ... }` / `export { ... }`:
   `import { type A, type B as C, D }`. Returns 1 when one was consumed,
   leaving the token on ',' or '}'.

   `type` on its own is an ordinary binding (`import { type }`), and so is
   `type as X`, which imports the name `type`; `type as` and `type as as X`
   name a type called `as`. */
static int ts_try_type_specifier(JSParseState *s, bool is_export, bool *pstring)
{
    JSParsePos pos;

    if (!s->ts || !ts_is_word(s, "type"))
        return 0;
    js_parse_get_pos(s, &pos);
    if (next_token(s))
        return -1;
    if (ts_is_word(s, "as")) {
        if (next_token(s))
            return -1;
        if (ts_is_word(s, "as")) {
            if (next_token(s))
                return -1;
            if (token_is_ident(s->token.val) || s->token.val == TOK_STRING) {
                if (!is_export && !ts_is_binding_name(s))
                    return ts_error(s, "identifier expected");
                return next_token(s) ? -1 : 1;
            }
        } else if (!token_is_ident(s->token.val) && s->token.val != TOK_STRING) {
            return 1;
        }
    } else if (token_is_ident(s->token.val) || s->token.val == TOK_STRING) {
        return ts_skip_specifier(s, is_export, pstring) ? -1 : 1;
    }
    return js_parse_seek_token(s, &pos);
}

/* `{ a, b as c, type d }` */
static __exception int ts_skip_specifiers(JSParseState *s, bool is_export, bool *pstring)
{
    if (ts_expect(s, '{'))
        return -1;
    while (s->token.val != '}') {
        int r = ts_try_type_specifier(s, is_export, pstring);
        if (r < 0 || (r == 0 && ts_skip_specifier(s, is_export, pstring)))
            return -1;
        if (s->token.val != ',')
            break;
        if (next_token(s))
            return -1;
    }
    return ts_expect(s, '}');
}

/* `import type ...` / `export type ...`: the whole statement is erased.
   Called with the token after `import` / `export` current. Returns 1 when a
   type-only clause was consumed. */
static int ts_try_type_only_clause(JSParseState *s, bool is_export)
{
    JSParsePos pos;
    bool has_string = false, has_from = true;

    if (!s->ts || !ts_is_word(s, "type"))
        return 0;
    js_parse_get_pos(s, &pos);
    if (next_token(s))
        return -1;
    /* `import type X`, `import type {`, `import type *`, `export type {` --
       but not `export type = ...` or `import type from './type'`, where
       `type` is the imported binding. */
    if (s->token.val == '{') {
        if (ts_skip_specifiers(s, is_export, &has_string))
            return -1;
        has_from = !is_export;
    } else if (s->token.val == '*') {
        if (next_token(s))                      /* '*' */
            return -1;
        if (ts_is_word(s, "as")) {              /* `* as ns` */
            if (next_token(s))
                return -1;
            if (!(ts_is_binding_name(s) ||
                  (is_export && (token_is_ident(s->token.val) || s->token.val == TOK_STRING))))
                return ts_error(s, "identifier expected");
            if (next_token(s))
                return -1;
        } else if (!is_export) {
            return ts_error(s, "expecting 'as'");
        }
    } else if (s->token.val == TOK_IDENT) {
        if (is_export)
            return ts_error(s, "expecting '{'");
        if (ts_is_word(s, "from")) {
            if (next_token(s))
                return -1;
            /* `import type from from "x"` and `import type from = ...` */
            if (!ts_is_word(s, "from") && s->token.val != '=')
                return js_parse_seek_token(s, &pos);
        } else if (next_token(s)) {             /* the default binding */
            return -1;
        }
        if (s->token.val == ',') {
            if (next_token(s))
                return -1;
            if (s->token.val == '{') {
                if (ts_skip_specifiers(s, false, &has_string))
                    return -1;
            } else if (s->token.val == '*') {
                if (next_token(s) || next_token(s) || next_token(s))
                    return -1;
            }
        } else if (s->token.val == '=') {       /* import type X = A.B; */
            do {
                if (next_token(s) || next_token(s))
                    return -1;
            } while (s->token.val == '.');
            if (s->token.val == '(' && ts_skip_bracketed(s))
                return -1;                      /* = require("x") */
            return ts_decl_end(s) ? -1 : 1;
        }
    } else {
        return js_parse_seek_token(s, &pos);
    }
    if (ts_is_word(s, "from")) {
        if (next_token(s))
            return -1;
        if (s->token.val != TOK_STRING)
            return ts_error(s, "string expected");
        if (next_token(s))
            return -1;
        if (s->token.val == TOK_WITH || (ts_is_word(s, "assert") && !s->got_lf)) {
            if (next_token(s))
                return -1;
            if (s->token.val != '{')
                return ts_error(s, "expecting '{'");
            if (ts_skip_bracketed(s))
                return -1;
        }
    } else if (has_from) {
        return ts_error(s, "from clause expected");
    } else if (has_string) {
        return ts_error(s, "string export name only allowed with 'from' clause");
    }
    return ts_decl_end(s) ? -1 : 1;
}

/* `<T, U extends V>` after a function, class or method name. */
static __exception int ts_type_params(JSParseState *s)
{
    if (!s->ts || s->token.val != '<')
        return 0;
    return ts_skip_type_params(s);
}

/* `implements A, B<C>` in a class heritage clause. */
static __exception int ts_implements_clause(JSParseState *s)
{
    if (!s->ts)
        return 0;
    if (s->token.val != TOK_IMPLEMENTS && !ts_is_word(s, "implements"))
        return 0;
    if (next_token(s))
        return -1;
    for (;;) {
        if (ts_skip_type(s))
            return -1;
        if (s->token.val != ',')
            break;
        if (next_token(s))
            return -1;
    }
    return 0;
}

/* `x as T` / `x satisfies T`, hooked into the relational precedence level. */
static BOOL ts_is_assertion_op(JSParseState *s)
{
    return s->ts && !s->got_lf &&
        (ts_is_word(s, "as") || ts_is_word(s, "satisfies"));
}

/* `f<T>(x)`: decide whether a '<' after an expression opens type arguments.
   The region must parse as a real type-argument list (`b && c` is not a type,
   so `x < b && c > (d)` stays a comparison), its closer must be a lone '>'
   (`a < b >= c` and `a < b >> c` are operators), and the token after it must
   be one tsc accepts after type arguments (canFollowTypeArgumentsInExpression
   in TypeScript's parser): `(` or a template always; `<` `>` `+` `-` never;
   otherwise anything on a new line, a binary operator, or a token that
   cannot start an expression. So `new Map<string, number>` at the end of a
   line ends the expression, as it does for tsc. */
static BOOL ts_token_starts_expr(JSParseState *s)
{
    switch (s->token.val) {
    case TOK_NUMBER:
    case TOK_STRING:
    case TOK_TEMPLATE:
    case TOK_REGEXP:
    case TOK_PRIVATE_NAME:
    case '[':
    case '{':
    case '!':
    case '~':
    case TOK_INC:
    case TOK_DEC:
    case TOK_THIS:
    case TOK_SUPER:
    case TOK_NULL:
    case TOK_TRUE:
    case TOK_FALSE:
    case TOK_FUNCTION:
    case TOK_CLASS:
    case TOK_NEW:
    case TOK_TYPEOF:
    case TOK_VOID:
    case TOK_DELETE:
    case TOK_AWAIT:
    case TOK_YIELD:
    case TOK_IMPORT:
    case TOK_LET:
        return TRUE;
    case TOK_IDENT:
        /* `as` and `satisfies` are binary operators to tsc */
        return !(ts_is_word(s, "as") || ts_is_word(s, "satisfies"));
    }
    return FALSE;
}

static BOOL ts_ends_type_args(JSParseState *s)
{
    switch (s->token.val) {
    case '(':
    case TOK_TEMPLATE:
        return TRUE;
    case '<':
    case '+':
    case '-':
        return FALSE;
    }
    if (ts_starts_with_gt(s))
        return FALSE;
    if (s->got_lf)
        return TRUE;
    /* binary operators, `in`/`instanceof`, and every token that cannot
       start an expression (`;` `,` `)` `]` `}` `.` `?.` `:` `?` `=` `=>`
       assignments, end of input, ...) */
    return !ts_token_starts_expr(s);
}

/* `<T, U>`: current token is '<'. Parses each argument as a type and
   consumes exactly one closing '>'. Quiet; -1 when it is not a type list. */
static int ts_skip_type_arg_list(JSParseState *s)
{
    if (ts_next_lt(s))
        return -1;
    for (;;) {
        if (ts_skip_type(s))
            return -1;
        if (s->token.val == ',') {
            if (next_token(s))
                return -1;
            continue;
        }
        break;
    }
    if (s->token.val != '>')
        return -1;
    return next_token(s);
}

static int ts_try_call_type_args(JSParseState *s)
{
    JSParsePos pos;

    if (!s->ts || !ts_starts_with_lt(s))
        return 0;
    js_parse_get_pos(s, &pos);
    s->ts_quiet++;
    if (ts_skip_type_arg_list(s) == 0 && ts_ends_type_args(s)) {
        s->ts_quiet--;
        return 1;
    }
    s->ts_quiet--;
    ts_clear_error(s);
    if (js_parse_seek_token(s, &pos))
        return -1;
    return 0;
}

/* `<Type>expr` (non-JSX TypeScript angle-bracket type assertion).
   Current token is '<' or '<<' (TOK_SHL). Consumes '<', skips the type,
   and consumes the matching '>'. */
static __exception int ts_skip_angle_assertion(JSParseState *s)
{
    /* `<<T>(x: T) => T>f` starts with an operator */
    if (s->token.val == TOK_SHL)
        return ts_error(s, "expression expected");
    if (next_token(s))
        return -1;
    if (ts_skip_type(s))
        return -1;
    if (!ts_starts_with_gt(s))
        return ts_error(s, "'>' expected in TypeScript type assertion");
    return ts_next_gt(s);
}

static int ts_try_type_decl(JSParseState *s, bool export_flag);
static __exception int ts_symbol_add(JSContext *ctx, TSSymbol *sym, JSAtom name);

/* `declare const|let|var` bindings; current token is the keyword.
   `export declare var x` in a namespace emits nothing either, but `x` is
   `N.x` in the body, so the namespace is not type-only. */
static int ts_skip_declare_var(JSParseState *s, bool export_flag)
{
    if (export_flag && s->ts_quiet)
        return ts_error(s, "not a type");
    if (next_token(s))
        return -1;
    for (;;) {
        if (s->token.val == '{' || s->token.val == '[') {
            if (ts_skip_bracketed(s))
                return -1;
        } else if (s->token.val == TOK_IDENT ||
                   (s->token.val >= TOK_FIRST_KEYWORD &&
                    s->token.val <= TOK_LAST_KEYWORD)) {
            if (export_flag && s->cur_func->ts_ns &&
                ts_symbol_add(s->ctx, s->cur_func->ts_ns, s->token.u.ident.atom))
                return -1;
            if (next_token(s))
                return -1;
        } else {
            return ts_error(s, "identifier expected in declaration");
        }
        if (ts_opt_marker(s) || ts_annotation(s))
            return -1;
        /* `declare const x = 1;` -- the initialiser of an ambient const
           is a literal or an enum reference, which the type parser
           accepts as a literal type or a qualified name. */
        if (s->token.val == '=') {
            if (next_token(s))
                return -1;
            if (ts_skip_type(s))
                return -1;
        }
        if (s->token.val != ',')
            break;
        if (next_token(s))
            return -1;
    }
    return ts_decl_end(s) ? -1 : 1;
}

/* `declare function f<T>(a: T): R;`; current token is `function`. */
static int ts_skip_declare_function(JSParseState *s)
{
    if (next_token(s))
        return -1;
    if (s->token.val == '*' && next_token(s))
        return -1;
    if (!token_is_ident(s->token.val))
        return ts_error(s, "function name expected in declaration");
    if (next_token(s))
        return -1;
    if (ts_type_params(s))
        return -1;
    if (s->token.val != '(')
        return ts_error(s, "'(' expected in function declaration");
    if (ts_params(s) || ts_annotation(s))
        return -1;
    if (s->token.val == '{')            /* an error of the type checker */
        return ts_skip_bracketed(s) ? -1 : 1;
    return ts_decl_end(s) ? -1 : 1;
}

/* A `namespace X { ... }` body, current token '{'. Called with ts_quiet set,
   to find out whether the namespace declares only types and erases cleanly;
   when it fails, quickts_namespace.h builds the object.

   Every statement of the body must be type-only: `interface`, `type X =`,
   `declare ...`, or a nested namespace that passes the same test, each
   optionally `export`ed. Anything else, at any depth, declares a value. */
static __exception int ts_note_type_ns(JSParseState *s, JSAtom name);
static __exception int ts_note_type_name(JSParseState *s, JSAtom name);
static __exception int ts_note_declared_value(JSParseState *s, JSAtom name);
static bool ts_is_type_ns(JSParseState *s, JSAtom name);
static bool ts_is_type_name(JSParseState *s, JSAtom name);

/* The names that a type-only namespace body declares, while it is read */
typedef struct {
    JSContext *ctx;
    JSAtom names[32];
    int count;
} TSTypeNames;

static void ts_type_names_add(TSTypeNames *t, JSAtom name)
{
    if (t->count < (int)countof(t->names))
        t->names[t->count++] = JS_DupAtom(t->ctx, name);
}

static bool ts_type_names_has(const TSTypeNames *t, JSAtom name)
{
    int i;

    for (i = 0; i < t->count; i++) {
        if (t->names[i] == name)
            return true;
    }
    return false;
}

/* The name declared by the type declaration that starts at the current
   token (`interface X`, `type X`, `namespace X`, `module X`), or
   JS_ATOM_NULL. The position does not change. */
static JSAtom ts_peek_type_name(JSParseState *s)
{
    JSParsePos pos;
    JSAtom name = JS_ATOM_NULL;

    if (!ts_is_word(s, "interface") && !ts_is_word(s, "type") &&
        !ts_is_word(s, "namespace") && !ts_is_word(s, "module"))
        return JS_ATOM_NULL;
    js_parse_get_pos(s, &pos);
    if (next_token(s) == 0 && s->token.val == TOK_IDENT)
        name = JS_DupAtom(s->ctx, s->token.u.ident.atom);
    if (js_parse_seek_token(s, &pos)) {
        JS_FreeAtom(s->ctx, name);
        return JS_ATOM_NULL;
    }
    return name;
}

/* `import X = A.B.C;` in the body of a namespace, the current token being
   `import`: 1 when A is a type (a type-only name of `t`, or a namespace that
   was erased), which makes X a type too. */
static int ts_skip_type_alias(JSParseState *s, TSTypeNames *t)
{
    JSAtom name;

    if (next_token(s))
        return -1;
    if (s->token.val != TOK_IDENT || s->token.u.ident.is_reserved)
        return ts_error(s, "not a type");
    name = JS_DupAtom(s->ctx, s->token.u.ident.atom);
    if (next_token(s) || s->token.val != '=' || next_token(s)) {
        JS_FreeAtom(s->ctx, name);
        return s->token.val == '=' ? -1 : ts_error(s, "not a type");
    }
    if (s->token.val != TOK_IDENT ||
        (!ts_type_names_has(t, s->token.u.ident.atom) &&
         !ts_is_type_ns(s, s->token.u.ident.atom))) {
        JS_FreeAtom(s->ctx, name);
        return ts_error(s, "not a type");
    }
    ts_type_names_add(t, name);
    JS_FreeAtom(s->ctx, name);
    for (;;) {
        if (next_token(s))
            return -1;
        if (s->token.val != '.')
            break;
        if (next_token(s))
            return -1;
        if (!token_is_ident(s->token.val))
            return ts_error(s, "not a type");
    }
    if (s->token.val == ';' && next_token(s))
        return -1;
    return 1;
}

static int ts_skip_namespace_body(JSParseState *s)
{
    TSTypeNames t;
    int ret = -1, i;

    if (js_check_stack_overflow(s->ctx->rt, 0)) {
        (void)JS_ThrowStackOverflow(s->ctx);
        return -1;
    }
    if (next_token(s))                      /* '{' */
        return -1;
    t.ctx = s->ctx;
    t.count = 0;
    for (;;) {
        bool exported;
        JSAtom name;

        if (s->token.val == '}') {
            ret = next_token(s) ? -1 : 1;
            break;
        }
        if (s->token.val == TOK_EOF) {
            ret = ts_error(s, "unterminated namespace");
            break;
        }
        if (s->token.val == ';') {
            if (next_token(s))
                break;
            continue;
        }
        exported = (s->token.val == TOK_EXPORT);
        if (exported && next_token(s))
            break;
        if (s->token.val == TOK_IMPORT) {
            ret = ts_skip_type_alias(s, &t);
            if (ret <= 0)
                break;
            continue;
        }
        name = ts_peek_type_name(s);
        ret = ts_try_type_decl(s, exported);
        if (ret > 0 && name != JS_ATOM_NULL)
            ts_type_names_add(&t, name);
        JS_FreeAtom(s->ctx, name);
        if (ret < 0)
            break;
        if (ret == 0) {
            ret = ts_error(s, "not a type");
            break;
        }
    }
    for (i = 0; i < t.count; i++)
        JS_FreeAtom(s->ctx, t.names[i]);
    return ret;
}

/* The body of an ambient namespace, the current token being '{', or with
   `file` set the whole of a declaration file. The type checker looks at the
   rest: here only the brackets and what can follow `export` are checked. */
static __exception int ts_skip_ambient_statements(JSParseState *s, bool file)
{
    if (!file && ts_expect(s, '{'))
        return -1;
    while (file ? s->token.val != TOK_EOF : s->token.val != '}') {
        switch (s->token.val) {
        case TOK_EOF:
            return ts_error(s, "expecting '}'");
        case '}':
            return ts_error(s, "unexpected '}'");
        case '(':
        case '[':
        case '{':
            if (ts_skip_bracketed(s))
                return -1;
            break;
        case TOK_TEMPLATE:
            if (s->token.u.str.sep != '`') {
                if (ts_skip_bracketed(s))
                    return -1;
            } else if (next_token(s)) {
                return -1;
            }
            break;
        case TOK_EXPORT:
            if (next_token(s))
                return -1;
            switch (s->token.val) {
            case TOK_VAR: case TOK_LET: case TOK_CONST: case TOK_USING:
            case TOK_FUNCTION: case TOK_CLASS: case TOK_ENUM: case TOK_INTERFACE:
            case TOK_DEFAULT: case TOK_IMPORT: case '{': case '*': case '=': case '@':
                break;
            default:
                if (!(ts_is_word(s, "declare") || ts_is_word(s, "abstract") ||
                      ts_is_word(s, "interface") || ts_is_word(s, "type") ||
                      ts_is_word(s, "namespace") || ts_is_word(s, "module") ||
                      ts_is_word(s, "async") || ts_is_word(s, "let") ||
                      ts_is_word(s, "global") || ts_is_word(s, "as")))
                    return ts_error(s, "declaration or statement expected");
            }
            break;
        default:
            if (next_token(s))
                return -1;
        }
    }
    return file ? 0 : next_token(s);
}

static __exception int ts_skip_ambient_body(JSParseState *s)
{
    return ts_skip_ambient_statements(s, false);
}

/* A declaration file (.d.ts) is an ambient context from start to end, as if
   each statement began with `declare`: `export const x: T;`, `export as
   namespace X`, `export default interface`... It declares types only, so tsc
   writes no JavaScript for it, and Tuxpo compiles it to a module or script
   that does nothing, with no imports and no exports. The current token is the
   first one of the file. */
static __exception int ts_skip_declaration_file(JSParseState *s)
{
    return ts_skip_ambient_statements(s, true);
}

/* What follows `declare`: a class, an enum, a namespace, a module or
   `global`. Returns 1 when it was consumed, 0 when it is something else. */
static int ts_skip_ambient(JSParseState *s)
{
    bool is_class = s->token.val == TOK_CLASS;

    if (ts_is_word(s, "abstract")) {
        is_class = peek_token(s, FALSE) == TOK_CLASS;
        if (is_class && next_token(s))
            return -1;
    }
    if (is_class) {
        if (next_token(s))
            return -1;
        if (ts_is_binding_name(s) && !(ts_is_word(s, "implements") || s->token.val == TOK_IMPLEMENTS) &&
            next_token(s))
            return -1;
        if (ts_type_params(s))
            return -1;
        while (s->token.val == TOK_EXTENDS || s->token.val == TOK_IMPLEMENTS ||
               ts_is_word(s, "implements")) {
            do {
                if (next_token(s) || ts_skip_type(s))
                    return -1;
                while (s->token.val == '(') {
                    if (ts_skip_bracketed(s))
                        return -1;
                }
            } while (s->token.val == ',');
        }
        if (s->token.val != '{')
            return ts_error(s, "expecting '{'");
        return ts_skip_bracketed(s) ? -1 : 1;
    }
    if (s->token.val == TOK_ENUM || s->token.val == TOK_CONST) {
        if (s->token.val == TOK_CONST && next_token(s))
            return -1;
        if (next_token(s))
            return -1;
        if (!ts_is_binding_name(s))
            return ts_error(s, "enum name expected");
        if (next_token(s))
            return -1;
        if (s->token.val != '{')
            return ts_error(s, "expecting '{'");
        return ts_skip_bracketed(s) ? -1 : 1;
    }
    if (ts_is_word(s, "global") && peek_token(s, FALSE) == '{') {
        if (next_token(s))
            return -1;
        return ts_skip_ambient_body(s) ? -1 : 1;
    }
    if (ts_is_word(s, "namespace") || ts_is_word(s, "module")) {
        if (next_token(s))
            return -1;
        if (s->token.val == TOK_STRING) {
            if (next_token(s))
                return -1;
            if (s->token.val == TOK_WITH) {
                if (next_token(s))
                    return -1;
                if (s->token.val != '{')
                    return ts_error(s, "expecting '{'");
                if (ts_skip_bracketed(s))
                    return -1;
            }
            if (s->token.val != '{')
                return ts_decl_end(s) ? -1 : 1;
        } else {
            if (!ts_is_binding_name(s))
                return ts_error(s, "namespace name expected");
            if (next_token(s))
                return -1;
            while (s->token.val == '.') {
                if (next_token(s))
                    return -1;
                if (!token_is_ident(s->token.val))
                    return ts_error(s, "identifier expected");
                if (next_token(s))
                    return -1;
            }
        }
        return ts_skip_ambient_body(s) ? -1 : 1;
    }
    if (ts_is_word(s, "async") && peek_token(s, TRUE) == TOK_FUNCTION) {
        if (next_token(s))
            return -1;
        return ts_skip_declare_function(s);
    }
    return 0;
}

/* An `interface` / `type` / `declare` / `namespace` statement. Returns 1 when
   a declaration was consumed, 0 when the statement is not TypeScript-only. */
static bool ts_at_namespace_level(JSParseState *s);
static __exception int ts_parse_namespace(JSParseState *s, bool export_flag);

static int ts_try_type_decl(JSParseState *s, bool export_flag)
{
    JSParsePos pos;
    JSAtom alias;
    int tok;

    if (!s->ts)
        return 0;

    /* `interface Foo<T> extends A, B { ... }` */
    if (s->token.val == TOK_INTERFACE || ts_is_word(s, "interface")) {
        tok = peek_token(s, FALSE);
        if (tok != TOK_IDENT && !(tok >= TOK_FIRST_KEYWORD && tok <= TOK_LAST_KEYWORD))
            return 0;
        if (next_token(s))
            return -1;
        /* a name of a type only, which `export default Foo` erases */
        if (!s->ts_quiet && s->token.val == TOK_IDENT && ts_note_type_name(s, s->token.u.ident.atom))
            return -1;
        if (next_token(s))                  /* the name */
            return -1;
        if (ts_type_params(s))
            return -1;
        if (s->token.val == TOK_EXTENDS) {
            if (next_token(s))
                return -1;
            for (;;) {
                if (ts_skip_type(s))
                    return -1;
                if (s->token.val != ',')
                    break;
                if (next_token(s))
                    return -1;
            }
        }
        if (s->token.val != '{')
            return ts_error(s, "'{' expected in interface declaration");
        if (ts_type_members(s))
            return -1;
        return 1;
    }

    /* `type Foo<T> = ...;` -- `type` is contextual, so only when the shape
       matches (`type` followed by a name followed by '<' or '='). */
    if (ts_is_word(s, "type")) {
        js_parse_get_pos(s, &pos);
        if (next_token(s))
            return -1;
        if (s->token.val != TOK_IDENT || s->got_lf) {
            if (js_parse_seek_token(s, &pos))
                return -1;
            return 0;
        }
        alias = JS_DupAtom(s->ctx, s->token.u.ident.atom);
        if (next_token(s)) {
            JS_FreeAtom(s->ctx, alias);
            return -1;
        }
        if (s->token.val != '=' && s->token.val != '<') {
            JS_FreeAtom(s->ctx, alias);
            if (js_parse_seek_token(s, &pos))
                return -1;
            return 0;
        }
        if (!s->ts_quiet && ts_note_type_name(s, alias)) {
            JS_FreeAtom(s->ctx, alias);
            return -1;
        }
        JS_FreeAtom(s->ctx, alias);
        if (ts_type_params(s))
            return -1;
        if (ts_expect(s, '='))
            return -1;
        if (ts_skip_type(s))
            return -1;
        return ts_decl_end(s) ? -1 : 1;
    }

    /* `declare ...`: ambient, nothing is emitted for the whole statement. */
    if (ts_is_word(s, "declare")) {
        js_parse_get_pos(s, &pos);
        if (next_token(s))
            return -1;
        if (s->got_lf ||
            !(s->token.val == TOK_IDENT || s->token.val == TOK_CONST ||
              s->token.val == TOK_VAR || s->token.val == TOK_LET ||
              s->token.val == TOK_FUNCTION || s->token.val == TOK_CLASS ||
              s->token.val == TOK_ENUM || s->token.val == TOK_INTERFACE ||
              s->token.val == TOK_IMPORT)) {
            if (js_parse_seek_token(s, &pos))
                return -1;
            return 0;
        }
        /* `declare var m`: a value of that name, for tsc, which `export = m`
           keeps though a namespace of only types has the name too */
        if (!s->ts_quiet && (s->token.val == TOK_VAR || s->token.val == TOK_LET || s->token.val == TOK_CONST ||
                             s->token.val == TOK_FUNCTION || s->token.val == TOK_CLASS)) {
            JSParsePos at;
            js_parse_get_pos(s, &at);
            if (next_token(s))
                return -1;
            if (s->token.val == TOK_IDENT && ts_note_declared_value(s, s->token.u.ident.atom))
                return -1;
            if (js_parse_seek_token(s, &at))
                return -1;
        }
        /* `declare const|let|var a: T, b?: U = 1;`: each annotation is
           parsed as a type, so `{ x: 1 } | null`, `Map<K, { v: V }>` and a
           union broken over several lines are consumed whole. */
        if ((s->token.val == TOK_CONST && !ts_next_word_is(s, "enum")) ||
            s->token.val == TOK_VAR || s->token.val == TOK_LET ||
            ts_is_word(s, "let"))
            return ts_skip_declare_var(s, export_flag);
        if (s->token.val == TOK_FUNCTION)
            return ts_skip_declare_function(s);
        if (s->token.val == TOK_INTERFACE || ts_is_word(s, "interface") ||
            ts_is_word(s, "type")) {
            int ret = ts_try_type_decl(s, false);
            if (ret == 0)
                return ts_error(s, "declaration expected");
            return ret;
        }
        tok = ts_skip_ambient(s);
        if (tok != 0)
            return tok;
        for (;;) {
            if (s->token.val == TOK_EOF)
                break;
            if (s->token.val == '(' || s->token.val == '[' ||
                s->token.val == '<') {
                if (ts_skip_bracketed(s))    /* a signature, keep going */
                    return -1;
                continue;
            }
            if (s->token.val == '{') {
                if (ts_skip_bracketed(s))    /* the declaration body ends it */
                    return -1;
                break;
            }
            if (s->token.val == ';') {
                if (next_token(s))
                    return -1;
                break;
            }
            if (next_token(s))
                return -1;
            if (s->got_lf)
                break;
        }
        return 1;
    }

    /* `namespace X { ... }` / `module X { ... }`: erased when it declares
       only types, otherwise see quickts_namespace.h. */
    if (ts_is_word(s, "namespace") || ts_is_word(s, "module")) {
        JSParsePos name_pos;
        JSAtom ns_name;
        js_parse_get_pos(s, &pos);
        if (next_token(s))
            return -1;
        if (s->token.val != TOK_IDENT || s->got_lf) {
            if (js_parse_seek_token(s, &pos))
                return -1;
            return 0;
        }
        js_parse_get_pos(s, &name_pos);
        ns_name = JS_DupAtom(s->ctx, s->token.u.ident.atom);
        for (;;) {
            tok = next_token(s);
            if (tok || s->token.val != '.')
                break;
            tok = next_token(s);
            if (tok)
                break;
        }
        if (tok || s->token.val != '{') {
            JS_FreeAtom(s->ctx, ns_name);
            if (tok || js_parse_seek_token(s, &pos))
                return -1;
            return 0;
        }
        s->ts_quiet++;
        tok = ts_skip_namespace_body(s);
        s->ts_quiet--;
        /* erased: an alias of it is a type (ts_parse_import_equals) */
        if (tok > 0 && !s->ts_quiet && ts_note_type_ns(s, ns_name)) {
            JS_FreeAtom(s->ctx, ns_name);
            return -1;
        }
        JS_FreeAtom(s->ctx, ns_name);
        if (tok > 0 || s->ts_quiet)
            return tok;
        ts_clear_error(s);
        if (!ts_at_namespace_level(s)) {
            if (js_parse_seek_token(s, &pos))
                return -1;
            return 0;
        }
        if (js_parse_seek_token(s, &name_pos) ||
            ts_parse_namespace(s, export_flag))
            return -1;
        s->ts_emitted = true;
        return 1;
    }

    return 0;
}

/* `abstract class ...`: swallow the modifier. Returns 1 when consumed. With a
   line break after it, `abstract` is an identifier. */
static int ts_try_abstract_class(JSParseState *s)
{
    JSParsePos pos;

    if (!s->ts || !ts_is_word(s, "abstract"))
        return 0;
    js_parse_get_pos(s, &pos);
    if (next_token(s))
        return -1;
    if (s->token.val == TOK_CLASS && !s->got_lf)
        return 1;
    if (js_parse_seek_token(s, &pos))
        return -1;
    return 0;
}

/* Class member modifiers. `static` is left to QuickJS; ordering is tsc's
   problem, not ours. */
static __exception int ts_member_modifiers(JSParseState *s)
{
    JSParsePos pos;

    if (!s->ts)
        return 0;
    for (;;) {
        BOOL erases = ts_is_word(s, "abstract") || ts_is_word(s, "declare");
        BOOL is_mod = erases ||
            s->token.val == TOK_PUBLIC || s->token.val == TOK_PRIVATE ||
            s->token.val == TOK_PROTECTED ||
            ts_is_word(s, "public") || ts_is_word(s, "private") ||
            ts_is_word(s, "protected") || ts_is_word(s, "readonly") ||
            ts_is_word(s, "override");
        if (!is_mod)
            return 0;
        /* `private` is also a legal member name: `private = 1`, `private()`. */
        js_parse_get_pos(s, &pos);
        if (next_token(s))
            return -1;
        if (s->token.val == '=' || s->token.val == '(' || s->token.val == ';' ||
            s->token.val == '}' || s->token.val == ':' || s->token.val == '?' ||
            s->token.val == '<' || s->got_lf) {
            if (js_parse_seek_token(s, &pos))
                return -1;
            return 0;
        }
        /* `abstract x: T` and `declare x: T` declare nothing at runtime:
           the whole member is erased by ts_try_skip_member_signature(). */
        if (erases)
            s->ts_member_erase = TRUE;
    }
}

/* Bodiless class members are erased whole: overload signatures
   (`find(id: string): Item;`), abstract methods, and `abstract` / `declare`
   fields. A field with `abstract` left in place would define an own property
   set to undefined, shadowing the subclass accessor it was declared for --
   so this is correctness, not tidiness.

   Runs before js_parse_class emits anything for the member. Returns 1 when
   a member was erased, 0 when the member is real and untouched. */
static int ts_try_skip_member_signature(JSParseState *s, BOOL keep_field)
{
    JSParsePos pos;
    BOOL erase_field = s->ts_member_erase, is_accessor = FALSE;
    int tok;

    s->ts_member_erase = FALSE;
    if (!s->ts)
        return 0;
    js_parse_get_pos(s, &pos);
    s->ts_quiet++;

    /* get / set / async prefix, unless that word is the member's own name */
    if (ts_is_word(s, "get") || ts_is_word(s, "set") || ts_is_word(s, "async")) {
        is_accessor = !ts_is_word(s, "async");
        if (next_token(s))
            goto back;
        if (s->token.val == '(' || s->token.val == ':' || s->token.val == ';' ||
            s->token.val == '=' || s->token.val == '}' || s->token.val == '?' ||
            s->token.val == '!' || s->token.val == '<') {
            is_accessor = FALSE;
            goto have_name;
        }
    }
    if (s->token.val == '*' && next_token(s))
        goto back;
    if (s->token.val == '[') {
        if (ts_skip_bracketed(s))
            goto back;
    } else if (token_is_ident(s->token.val) || s->token.val == TOK_STRING ||
               s->token.val == TOK_NUMBER || s->token.val == TOK_PRIVATE_NAME) {
        if (next_token(s))
            goto back;
    } else {
        goto back;
    }
 have_name:
    if ((s->token.val == '?' || s->token.val == '!') && next_token(s))
        goto back;
    if (s->token.val == '<' && ts_skip_type_params(s))
        goto back;
    if (s->token.val == '(') {
        /* the token after the parameter list and its return type */
        tok = js_parse_skip_parens_token(s, NULL, FALSE);
        if (tok == '{')
            goto back;                  /* a method with a body */
        s->ts_quiet--;
        if (ts_params(s) || ts_annotation(s))
            return -1;
        if (is_accessor && !erase_field)
            return ts_error(s, "expecting '{'");
        return ts_decl_end(s) ? -1 : 1;
    }
    if (!erase_field || keep_field)
        goto back;
    s->ts_quiet--;
    if (ts_annotation(s))
        return -1;
    return ts_decl_end(s) ? -1 : 1;

 back:
    s->ts_quiet--;
    ts_clear_error(s);
    if (js_parse_seek_token(s, &pos))
        return -1;
    return 0;
}

/* `function f(a: string): void;` -- an overload signature at statement level
   (also `export function`, `async function`). Called at the top of
   js_parse_function_decl2 before it creates anything. Returns 1 when a
   signature was erased. */
static int ts_try_skip_function_signature(JSParseState *s)
{
    JSParsePos pos;
    int tok;

    if (!s->ts)
        return 0;
    js_parse_get_pos(s, &pos);
    s->ts_quiet++;
    if (ts_is_word(s, "async") && next_token(s))
        goto back;
    if (s->token.val != TOK_FUNCTION || next_token(s))
        goto back;
    if (s->token.val == '*' && next_token(s))
        goto back;
    if (!token_is_ident(s->token.val) || next_token(s))
        goto back;
    if (s->token.val == '<' && ts_skip_type_params(s))
        goto back;
    if (s->token.val != '(')
        goto back;
    tok = js_parse_skip_parens_token(s, NULL, FALSE);
    if (tok == '{')
        goto back;
    s->ts_quiet--;
    if (ts_params(s) || ts_annotation(s))
        return -1;
    return ts_decl_end(s) ? -1 : 1;

 back:
    s->ts_quiet--;
    ts_clear_error(s);
    if (js_parse_seek_token(s, &pos))
        return -1;
    return 0;
}

/* js_parse_skip_parens_token() for the arrow-function test, telling the
   return-type extension whether it is inside the `?` branch of a
   conditional (see ts_arrow_body_then_colon). */
static int ts_skip_parens_arrow(JSParseState *s, BOOL in_cond_true)
{
    int tok;

    s->ts_arrow_in_cond = in_cond_true;
    tok = js_parse_skip_parens_token(s, NULL, TRUE);
    s->ts_arrow_in_cond = FALSE;
    return tok;
}

/* ------------------------------------- constructor parameter properties */

/* `constructor(public readonly x: number)` also assigns to `this`, so this
   is one of the three constructs here that emit code rather than erasing
   it. Returns 1 when a modifier was consumed. */
static int ts_param_modifiers(JSParseState *s)
{
    JSParsePos pos;
    int seen = 0;

    if (!s->ts)
        return 0;
    for (;;) {
        BOOL is_mod = s->token.val == TOK_PUBLIC || s->token.val == TOK_PRIVATE ||
            s->token.val == TOK_PROTECTED ||
            ts_is_word(s, "public") || ts_is_word(s, "private") ||
            ts_is_word(s, "protected") || ts_is_word(s, "readonly") ||
            ts_is_word(s, "override");
        if (!is_mod)
            return seen;
        js_parse_get_pos(s, &pos);
        if (next_token(s))
            return -1;
        /* a parameter that happens to be *named* `private` etc. */
        if (!(s->token.val == TOK_IDENT || s->token.val == TOK_THIS ||
              s->token.val == '{' || s->token.val == '[' ||
              ts_is_word(s, "readonly") || ts_is_word(s, "override"))) {
            if (js_parse_seek_token(s, &pos))
                return -1;
            return seen;
        }
        seen = 1;
    }
}

/* Returns -1 (with the out-of-memory exception pending) when the list cannot
   grow: carrying on would compile the constructor without `this.x = x`. */
static __exception int ts_record_param_prop(JSParseState *s, JSAtom name, int arg_idx)
{
    JSFunctionDef *fd = s->cur_func;
    TSParamProp *props;

    props = js_realloc(s->ctx, fd->ts_pprops,
                       sizeof(*props) * (fd->ts_pprop_count + 1));
    if (!props)
        return -1;
    fd->ts_pprops = props;
    props[fd->ts_pprop_count].name = JS_DupAtom(s->ctx, name);
    props[fd->ts_pprop_count].arg = arg_idx;
    fd->ts_pprop_count++;
    return 0;
}

/* the constructor: super() can be called in an arrow function */
static JSFunctionDef *ts_ctor(JSParseState *s)
{
    JSFunctionDef *fd = s->cur_func;

    while (fd->func_type == JS_PARSE_FUNC_ARROW && fd->parent)
        fd = fd->parent;
    return fd;
}

/* Emit `this.<name> = <arg>` for each recorded parameter property. Called at
   the top of a base-class constructor body, and after `super(...)` in a
   derived one -- the same two places QuickJS initialises class fields. */
static void ts_emit_param_props(JSParseState *s)
{
    JSFunctionDef *fd = ts_ctor(s);
    int i;

    for (i = 0; i < fd->ts_pprop_count; i++) {
        emit_op(s, OP_scope_get_var);
        emit_atom(s, JS_ATOM_this);
        emit_u16(s, 0);
        if (fd == s->cur_func) {
            emit_op(s, OP_get_arg);
            emit_u16(s, fd->ts_pprops[i].arg);
        } else {
            emit_op(s, OP_scope_get_var);
            emit_atom(s, fd->ts_pprops[i].name);
            emit_u16(s, 0);
        }
        emit_op(s, OP_put_field);
        emit_atom(s, fd->ts_pprops[i].name);
    }
}

/* The parameter properties are also fields, declared before the others: that
   is the order TypeScript gives to the keys. Their values only come later, in
   ts_emit_param_props(). */
static void ts_emit_param_fields(JSParseState *s)
{
    JSFunctionDef *fd = ts_ctor(s);
    int i;

    for (i = 0; i < fd->ts_pprop_count; i++) {
        emit_op(s, OP_scope_get_var);
        emit_atom(s, JS_ATOM_this);
        emit_u16(s, 0);
        emit_op(s, OP_undefined);
        emit_op(s, OP_define_field);
        emit_atom(s, fd->ts_pprops[i].name);
        emit_op(s, OP_drop);
    }
}

/* `[key: string]: T;`: an index signature, erased whole. Returns 1 when one
   was consumed. */
static int ts_try_index_signature(JSParseState *s)
{
    JSParsePos pos;

    if (!s->ts || s->token.val != '[')
        return 0;
    js_parse_get_pos(s, &pos);
    if (next_token(s))
        return -1;
    if (s->token.val != TOK_IDENT || peek_token(s, FALSE) != ':') {
        if (js_parse_seek_token(s, &pos))
            return -1;
        return 0;
    }
    if (next_token(s))          /* the key name */
        return -1;
    if (next_token(s))          /* ':' */
        return -1;
    if (ts_skip_type(s))
        return -1;
    if (ts_expect(s, ']'))
        return -1;
    if (ts_annotation(s))
        return -1;
    return ts_decl_end(s) ? -1 : 1;
}

/* Constructs that emit code instead of erasing it. quickts_namespace.h,
   quickts_enum.h and quickts_jsx.h need the parser flags and are included
   after them. */
#include "quickts_import.h"

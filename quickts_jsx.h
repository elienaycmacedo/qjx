/*
 * quickts: JSX lowering ("quicktsx").
 *
 *   <tag a={x} b="y" flag>{child}text</tag>
 *     ->  FACTORY("tag", {"a": x, "b": "y", "flag": true}, child, "text")
 *   <>a</>
 *     ->  FACTORY(FRAGMENT, null, "a")
 *
 * The factory receives (tag, props-or-null, ...children); the names default
 * to FrameOS's __frameosJsx / __frameosFragment and are build-time defines.
 *
 * JSX children are not JavaScript tokens, so this scans raw source bytes and
 * hands control back to the real tokenizer for every embedded expression:
 * point s->buf_ptr at the byte after '{', call next_token(), let
 * js_parse_assign_expr() emit the value, then resume raw scanning from
 * s->buf_ptr (which sits one past the closing '}'). That is the whole trick
 * that avoids a second tokenizer mode.
 *
 * Included from quickts.h.
 */

#ifndef TS_JSX_FACTORY
#define TS_JSX_FACTORY  "__frameosJsx"
#endif
#ifndef TS_JSX_FRAGMENT
#define TS_JSX_FRAGMENT "__frameosFragment"
#endif

#define TS_JSX_MAX_DEPTH 32

static __exception int js_parse_assign_expr(JSParseState *s);

typedef struct {
    char *buf;
    size_t len;
    size_t size;
    BOOL failed;
} TSBuf;

static void ts_buf_init(TSBuf *b)
{
    b->buf = NULL;
    b->len = 0;
    b->size = 0;
    b->failed = FALSE;
}

static void ts_buf_free(JSContext *ctx, TSBuf *b)
{
    js_free(ctx, b->buf);
    b->buf = NULL;
}

static void ts_buf_putc(JSContext *ctx, TSBuf *b, int c)
{
    if (b->failed)
        return;
    if (b->len + 1 > b->size) {
        size_t size = b->size ? b->size * 2 : 64;
        char *buf = js_realloc(ctx, b->buf, size);
        if (!buf) {
            b->failed = TRUE;
            return;
        }
        b->buf = buf;
        b->size = size;
    }
    b->buf[b->len++] = (char)c;
}

static void ts_buf_put(JSContext *ctx, TSBuf *b, const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        ts_buf_putc(ctx, b, s[i]);
}

static void ts_buf_put_utf8(JSContext *ctx, TSBuf *b, uint32_t c)
{
    if (c < 0x80) {
        ts_buf_putc(ctx, b, c);
    } else if (c < 0x800) {
        ts_buf_putc(ctx, b, 0xc0 | (c >> 6));
        ts_buf_putc(ctx, b, 0x80 | (c & 0x3f));
    } else if (c < 0x10000) {
        ts_buf_putc(ctx, b, 0xe0 | (c >> 12));
        ts_buf_putc(ctx, b, 0x80 | ((c >> 6) & 0x3f));
        ts_buf_putc(ctx, b, 0x80 | (c & 0x3f));
    } else {
        ts_buf_putc(ctx, b, 0xf0 | (c >> 18));
        ts_buf_putc(ctx, b, 0x80 | ((c >> 12) & 0x3f));
        ts_buf_putc(ctx, b, 0x80 | ((c >> 6) & 0x3f));
        ts_buf_putc(ctx, b, 0x80 | (c & 0x3f));
    }
}

/* JSX scanning runs ahead of the tokenizer, so s->token is stale; report
   errors against the raw pointer instead. */
static int ts_jsx_error(JSParseState *s, const uint8_t *p, const char *msg) { const uint8_t *old = s->token.ptr; s->token.ptr = p; int r = js_parse_error(s, "%s", msg); s->token.ptr = old; return r; }

static BOOL ts_jsx_space(int c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

/* Inside a tag, `//` and block comments are comments, not text. */
static const uint8_t *ts_jsx_skip_space(const uint8_t *p, const uint8_t *end)
{
    for (;;) {
        while (p < end && ts_jsx_space(*p))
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
        return p;
    }
}

/* `<Comp<T> prop={x} />`: TypeScript type arguments on a JSX element. The
   region is balanced angle brackets; strings inside it are skipped so a
   literal type like `Foo<">">` cannot end it early. */
static const uint8_t *ts_jsx_skip_type_args(const uint8_t *p, const uint8_t *end)
{
    int depth = 0;

    if (p >= end || *p != '<')
        return p;
    for (;;) {
        if (p >= end)
            return NULL;
        if (*p == '"' || *p == '\'' || *p == '`') {
            int quote = *p++;
            while (p < end && *p != quote) {
                if (*p == '\\' && p + 1 < end)
                    p++;
                p++;
            }
            if (p >= end)
                return NULL;
            p++;
            continue;
        }
        if (*p == '<') {
            depth++;
        } else if (*p == '>') {
            depth--;
            if (depth == 0)
                return p + 1;
        } else if (*p == '{' || *p == '}' || *p == ';') {
            return NULL;        /* not type arguments after all */
        }
        p++;
    }
}

static BOOL ts_jsx_ident_char(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_' || c == '$' || c == '-';
}

/* Read a JSX tag or attribute name into `out`, normalizing whitespace and
   comments around ':' (namespaced names, e.g. `svg : path`) and, when
   `allow_dot` is TRUE, around '.' (member tags, e.g. `A . B . C`). */
static BOOL ts_jsx_read_name(JSContext *ctx, const uint8_t **pp,
                             const uint8_t *end, TSBuf *out, BOOL allow_dot)
{
    const uint8_t *p = *pp;
    const uint8_t *start = p;
    BOOL has_colon = FALSE;

    while (p < end && ts_jsx_ident_char(*p))
        p++;
    if (p == start)
        return FALSE;
    ts_buf_put(ctx, out, (const char *)start, p - start);
    for (;;) {
        const uint8_t *q = ts_jsx_skip_space(p, end);
        if (q < end && *q == ':' && !has_colon) {
            const uint8_t *r = ts_jsx_skip_space(q + 1, end);
            const uint8_t *s2 = r;
            while (r < end && ts_jsx_ident_char(*r))
                r++;
            if (r == s2)
                break;
            ts_buf_putc(ctx, out, ':');
            ts_buf_put(ctx, out, (const char *)s2, r - s2);
            has_colon = TRUE;
            p = r;
            continue;
        }
        if (allow_dot && !has_colon && q < end && *q == '.') {
            const uint8_t *r = ts_jsx_skip_space(q + 1, end);
            const uint8_t *s2 = r;
            while (r < end && ts_jsx_ident_char(*r))
                r++;
            if (r == s2)
                break;
            ts_buf_putc(ctx, out, '.');
            ts_buf_put(ctx, out, (const char *)s2, r - s2);
            p = r;
            continue;
        }
        break;
    }
    *pp = p;
    return TRUE;
}

/* The named character references TypeScript and Babel decode in JSX: the
   HTML 4 set (252 names) plus &apos;. Sorted by name for a binary search.
   About 3 KB; define TS_JSX_NO_ENTITY_TABLE to keep only &amp; &lt; &gt;
   &quot; &apos; &nbsp; on a device that cannot spare it. */
typedef struct {
    const char *name;
    uint16_t cp;
} TSJsxEntity;

#ifndef TS_JSX_NO_ENTITY_TABLE
static const TSJsxEntity ts_jsx_entity_table[] = {
    { "AElig", 0x00c6 }, { "Aacute", 0x00c1 }, { "Acirc", 0x00c2 },
    { "Agrave", 0x00c0 }, { "Alpha", 0x0391 }, { "Aring", 0x00c5 },
    { "Atilde", 0x00c3 }, { "Auml", 0x00c4 }, { "Beta", 0x0392 },
    { "Ccedil", 0x00c7 }, { "Chi", 0x03a7 }, { "Dagger", 0x2021 },
    { "Delta", 0x0394 }, { "ETH", 0x00d0 }, { "Eacute", 0x00c9 },
    { "Ecirc", 0x00ca }, { "Egrave", 0x00c8 }, { "Epsilon", 0x0395 },
    { "Eta", 0x0397 }, { "Euml", 0x00cb }, { "Gamma", 0x0393 },
    { "Iacute", 0x00cd }, { "Icirc", 0x00ce }, { "Igrave", 0x00cc },
    { "Iota", 0x0399 }, { "Iuml", 0x00cf }, { "Kappa", 0x039a },
    { "Lambda", 0x039b }, { "Mu", 0x039c }, { "Ntilde", 0x00d1 },
    { "Nu", 0x039d }, { "OElig", 0x0152 }, { "Oacute", 0x00d3 },
    { "Ocirc", 0x00d4 }, { "Ograve", 0x00d2 }, { "Omega", 0x03a9 },
    { "Omicron", 0x039f }, { "Oslash", 0x00d8 }, { "Otilde", 0x00d5 },
    { "Ouml", 0x00d6 }, { "Phi", 0x03a6 }, { "Pi", 0x03a0 },
    { "Prime", 0x2033 }, { "Psi", 0x03a8 }, { "Rho", 0x03a1 },
    { "Scaron", 0x0160 }, { "Sigma", 0x03a3 }, { "THORN", 0x00de },
    { "Tau", 0x03a4 }, { "Theta", 0x0398 }, { "Uacute", 0x00da },
    { "Ucirc", 0x00db }, { "Ugrave", 0x00d9 }, { "Upsilon", 0x03a5 },
    { "Uuml", 0x00dc }, { "Xi", 0x039e }, { "Yacute", 0x00dd },
    { "Yuml", 0x0178 }, { "Zeta", 0x0396 }, { "aacute", 0x00e1 },
    { "acirc", 0x00e2 }, { "acute", 0x00b4 }, { "aelig", 0x00e6 },
    { "agrave", 0x00e0 }, { "alefsym", 0x2135 }, { "alpha", 0x03b1 },
    { "amp", 0x0026 }, { "and", 0x2227 }, { "ang", 0x2220 },
    { "apos", 0x0027 }, { "aring", 0x00e5 }, { "asymp", 0x2248 },
    { "atilde", 0x00e3 }, { "auml", 0x00e4 }, { "bdquo", 0x201e },
    { "beta", 0x03b2 }, { "brvbar", 0x00a6 }, { "bull", 0x2022 },
    { "cap", 0x2229 }, { "ccedil", 0x00e7 }, { "cedil", 0x00b8 },
    { "cent", 0x00a2 }, { "chi", 0x03c7 }, { "circ", 0x02c6 },
    { "clubs", 0x2663 }, { "cong", 0x2245 }, { "copy", 0x00a9 },
    { "crarr", 0x21b5 }, { "cup", 0x222a }, { "curren", 0x00a4 },
    { "dArr", 0x21d3 }, { "dagger", 0x2020 }, { "darr", 0x2193 },
    { "deg", 0x00b0 }, { "delta", 0x03b4 }, { "diams", 0x2666 },
    { "divide", 0x00f7 }, { "eacute", 0x00e9 }, { "ecirc", 0x00ea },
    { "egrave", 0x00e8 }, { "empty", 0x2205 }, { "emsp", 0x2003 },
    { "ensp", 0x2002 }, { "epsilon", 0x03b5 }, { "equiv", 0x2261 },
    { "eta", 0x03b7 }, { "eth", 0x00f0 }, { "euml", 0x00eb },
    { "euro", 0x20ac }, { "exist", 0x2203 }, { "fnof", 0x0192 },
    { "forall", 0x2200 }, { "frac12", 0x00bd }, { "frac14", 0x00bc },
    { "frac34", 0x00be }, { "frasl", 0x2044 }, { "gamma", 0x03b3 },
    { "ge", 0x2265 }, { "gt", 0x003e }, { "hArr", 0x21d4 },
    { "harr", 0x2194 }, { "hearts", 0x2665 }, { "hellip", 0x2026 },
    { "iacute", 0x00ed }, { "icirc", 0x00ee }, { "iexcl", 0x00a1 },
    { "igrave", 0x00ec }, { "image", 0x2111 }, { "infin", 0x221e },
    { "int", 0x222b }, { "iota", 0x03b9 }, { "iquest", 0x00bf },
    { "isin", 0x2208 }, { "iuml", 0x00ef }, { "kappa", 0x03ba },
    { "lArr", 0x21d0 }, { "lambda", 0x03bb }, { "lang", 0x2329 },
    { "laquo", 0x00ab }, { "larr", 0x2190 }, { "lceil", 0x2308 },
    { "ldquo", 0x201c }, { "le", 0x2264 }, { "lfloor", 0x230a },
    { "lowast", 0x2217 }, { "loz", 0x25ca }, { "lrm", 0x200e },
    { "lsaquo", 0x2039 }, { "lsquo", 0x2018 }, { "lt", 0x003c },
    { "macr", 0x00af }, { "mdash", 0x2014 }, { "micro", 0x00b5 },
    { "middot", 0x00b7 }, { "minus", 0x2212 }, { "mu", 0x03bc },
    { "nabla", 0x2207 }, { "nbsp", 0x00a0 }, { "ndash", 0x2013 },
    { "ne", 0x2260 }, { "ni", 0x220b }, { "not", 0x00ac },
    { "notin", 0x2209 }, { "nsub", 0x2284 }, { "ntilde", 0x00f1 },
    { "nu", 0x03bd }, { "oacute", 0x00f3 }, { "ocirc", 0x00f4 },
    { "oelig", 0x0153 }, { "ograve", 0x00f2 }, { "oline", 0x203e },
    { "omega", 0x03c9 }, { "omicron", 0x03bf }, { "oplus", 0x2295 },
    { "or", 0x2228 }, { "ordf", 0x00aa }, { "ordm", 0x00ba },
    { "oslash", 0x00f8 }, { "otilde", 0x00f5 }, { "otimes", 0x2297 },
    { "ouml", 0x00f6 }, { "para", 0x00b6 }, { "part", 0x2202 },
    { "permil", 0x2030 }, { "perp", 0x22a5 }, { "phi", 0x03c6 },
    { "pi", 0x03c0 }, { "piv", 0x03d6 }, { "plusmn", 0x00b1 },
    { "pound", 0x00a3 }, { "prime", 0x2032 }, { "prod", 0x220f },
    { "prop", 0x221d }, { "psi", 0x03c8 }, { "quot", 0x0022 },
    { "rArr", 0x21d2 }, { "radic", 0x221a }, { "rang", 0x232a },
    { "raquo", 0x00bb }, { "rarr", 0x2192 }, { "rceil", 0x2309 },
    { "rdquo", 0x201d }, { "real", 0x211c }, { "reg", 0x00ae },
    { "rfloor", 0x230b }, { "rho", 0x03c1 }, { "rlm", 0x200f },
    { "rsaquo", 0x203a }, { "rsquo", 0x2019 }, { "sbquo", 0x201a },
    { "scaron", 0x0161 }, { "sdot", 0x22c5 }, { "sect", 0x00a7 },
    { "shy", 0x00ad }, { "sigma", 0x03c3 }, { "sigmaf", 0x03c2 },
    { "sim", 0x223c }, { "spades", 0x2660 }, { "sub", 0x2282 },
    { "sube", 0x2286 }, { "sum", 0x2211 }, { "sup", 0x2283 },
    { "sup1", 0x00b9 }, { "sup2", 0x00b2 }, { "sup3", 0x00b3 },
    { "supe", 0x2287 }, { "szlig", 0x00df }, { "tau", 0x03c4 },
    { "there4", 0x2234 }, { "theta", 0x03b8 }, { "thetasym", 0x03d1 },
    { "thinsp", 0x2009 }, { "thorn", 0x00fe }, { "tilde", 0x02dc },
    { "times", 0x00d7 }, { "trade", 0x2122 }, { "uArr", 0x21d1 },
    { "uacute", 0x00fa }, { "uarr", 0x2191 }, { "ucirc", 0x00fb },
    { "ugrave", 0x00f9 }, { "uml", 0x00a8 }, { "upsih", 0x03d2 },
    { "upsilon", 0x03c5 }, { "uuml", 0x00fc }, { "weierp", 0x2118 },
    { "xi", 0x03be }, { "yacute", 0x00fd }, { "yen", 0x00a5 },
    { "yuml", 0x00ff }, { "zeta", 0x03b6 }, { "zwj", 0x200d },
    { "zwnj", 0x200c },
};
#else
static const TSJsxEntity ts_jsx_entity_table[] = {
    { "amp", 0x0026 }, { "apos", 0x0027 }, { "gt", 0x003e },
    { "lt", 0x003c }, { "nbsp", 0x00a0 }, { "quot", 0x0022 },
};
#endif

/* code point of the entity named e[0..len), or -1 */
static int ts_jsx_entity_lookup(const char *e, size_t len)
{
    int lo = 0;
    int hi = (int)(sizeof(ts_jsx_entity_table) / sizeof(ts_jsx_entity_table[0])) - 1;

    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        const char *n = ts_jsx_entity_table[mid].name;
        size_t nlen = strlen(n);
        int c = memcmp(e, n, len < nlen ? len : nlen);
        if (c == 0)
            c = (len > nlen) - (len < nlen);
        if (c == 0)
            return ts_jsx_entity_table[mid].cp;
        if (c < 0)
            hi = mid - 1;
        else
            lo = mid + 1;
    }
    return -1;
}

/* Named references from ts_jsx_entity_table, &#NN; and &#xHH; -- anything
   else is copied through verbatim. &nbsp; is U+00A0, not a plain space. */
static void ts_jsx_entities(JSContext *ctx, TSBuf *out, const char *in, size_t len)
{
    size_t i = 0;

    while (i < len) {
        size_t semi;
        size_t elen;
        const char *e;

        if (in[i] != '&') {
            ts_buf_putc(ctx, out, in[i]);
            i++;
            continue;
        }
        for (semi = i + 1; semi < len && in[semi] != ';'; semi++)
            continue;
        if (semi >= len) {
            ts_buf_putc(ctx, out, in[i]);
            i++;
            continue;
        }
        e = in + i + 1;
        elen = semi - i - 1;
        if (elen >= 2 && e[0] == '#') {
            uint32_t v = 0;
            size_t k = 1;
            int base = 10;
            BOOL ok = TRUE;
            if (e[1] == 'x' || e[1] == 'X') {
                base = 16;
                k = 2;
            }
            if (k >= elen)
                ok = FALSE;
            for (; k < elen && ok; k++) {
                int d = e[k];
                if (d >= '0' && d <= '9')
                    d -= '0';
                else if (base == 16 && d >= 'a' && d <= 'f')
                    d = d - 'a' + 10;
                else if (base == 16 && d >= 'A' && d <= 'F')
                    d = d - 'A' + 10;
                else
                    ok = FALSE;
                if (ok)
                    v = v * base + d;
                if (v > 0x10ffff)
                    ok = FALSE;
            }
            if (ok)
                ts_buf_put_utf8(ctx, out, v);
            else
                ts_buf_put(ctx, out, in + i, semi - i + 1);
        } else {
            int cp = ts_jsx_entity_lookup(e, elen);
            if (cp >= 0)
                ts_buf_put_utf8(ctx, out, (uint32_t)cp);
            else
                ts_buf_put(ctx, out, in + i, semi - i + 1);
        }
        i = semi + 1;
    }
}

/* JSX text, as TypeScript and Babel read it: whitespace that touches a line
   break goes, a line with nothing else on it goes, and the lines left are
   joined with a single space before entities are decoded. Whitespace with no
   line break in it stays: `{n} items` keeps " items", `<b>a</b> <b>c</b>`
   keeps the " " between them and `<a> x </a>` is " x ". */
static void ts_jsx_text(JSContext *ctx, TSBuf *out, const char *in, size_t len)
{
    TSBuf raw;
    size_t i;
    /* first non-space of the line, or none yet on a line after a break; the
       first line starts at 0 so its leading whitespace is kept */
    BOOL have_first = TRUE;
    size_t first = 0;
    BOOL have_last = FALSE; /* a non-space seen anywhere so far */
    size_t last = 0;
    BOOL joined = FALSE;

    ts_buf_init(&raw);
    for (i = 0; i < len; i++) {
        int c = (uint8_t)in[i];
        if (c == '\n' || c == '\r') {
            if (have_first && have_last) {
                if (joined)
                    ts_buf_putc(ctx, &raw, ' ');
                ts_buf_put(ctx, &raw, in + first, last - first + 1);
                joined = TRUE;
            }
            have_first = FALSE;
        } else if (!ts_jsx_space(c)) {
            last = i;
            have_last = TRUE;
            if (!have_first) {
                first = i;
                have_first = TRUE;
            }
        }
    }
    /* the last line keeps its trailing whitespace; a last line after a break
       with nothing on it never set `first`. A run with no break at all is
       kept whole, even when it is only spaces. */
    if (have_first) {
        if (joined)
            ts_buf_putc(ctx, &raw, ' ');
        ts_buf_put(ctx, &raw, in + first, len - first);
    }
    if (!raw.failed && raw.len > 0)
        ts_jsx_entities(ctx, out, raw.buf, raw.len);
    if (raw.failed)
        out->failed = TRUE;
    ts_buf_free(ctx, &raw);
}

static __exception int ts_jsx_emit_buf(JSParseState *s, TSBuf *b)
{
    if (b->failed)
        return -1;
    return ts_emit_string(s, b->buf ? b->buf : "", b->len);
}

/* Hand the byte at *pp (which must be '{') to the real parser, let it emit
   one assignment expression, and resume raw scanning after the '}'.
   *pempty is set when the braces held nothing but whitespace/comments. */
static __exception int ts_jsx_embedded_expr(JSParseState *s, const uint8_t **pp,
                                            BOOL *pempty, BOOL allow_spread)
{
    s->buf_ptr = *pp + 1;
    if (next_token(s))
        return -1;
    if (s->token.val == '}') {
        *pempty = TRUE;
        *pp = s->buf_ptr;
        return 0;
    }
    if (allow_spread && s->token.val == TOK_ELLIPSIS) {
        if (next_token(s))
            return -1;
    }
    if (js_parse_assign_expr(s))
        return -1;
    if (s->token.val != '}')
        return js_parse_error(s, "expecting '}' in JSX expression");
    *pempty = FALSE;
    *pp = s->buf_ptr;
    return 0;
}

static __exception int ts_jsx_element(JSParseState *s, const uint8_t **pp,
                                      int depth);

/* Children, up to the matching closing tag. Each child leaves one value on
   the stack; returns how many, or -1. */
static int ts_jsx_children(JSParseState *s, const uint8_t **pp,
                           const char *name, size_t name_len, int depth)
{
    const uint8_t *p = *pp;
    const uint8_t *end = s->buf_end;
    int count = 0;

    for (;;) {
        if (p >= end)
            return ts_jsx_error(s, p, "unterminated JSX element");
        if (p[0] == '<' && p + 1 < end && p[1] == '/') {
            const uint8_t *q = ts_jsx_skip_space(p + 2, end);
            if (name_len > 0) {
                TSBuf cname;
                BOOL ok;
                ts_buf_init(&cname);
                ok = ts_jsx_read_name(s->ctx, &q, end, &cname, TRUE);
                if (cname.failed) {
                    ts_buf_free(s->ctx, &cname);
                    return -1;
                }
                if (!ok || cname.len != name_len ||
                    memcmp(cname.buf, name, name_len) != 0) {
                    ts_buf_free(s->ctx, &cname);
                    return ts_jsx_error(s, p, "mismatched JSX closing tag");
                }
                ts_buf_free(s->ctx, &cname);
            }
            q = ts_jsx_skip_space(q, end);
            if (q >= end || *q != '>')
                return ts_jsx_error(s, q, "expecting '>' in JSX closing tag");
            *pp = q + 1;
            return count;
        }
        if (p[0] == '<') {
            if (ts_jsx_element(s, &p, depth + 1))
                return -1;
            count++;
            continue;
        }
        if (p[0] == '{') {
            BOOL empty;
            if (ts_jsx_embedded_expr(s, &p, &empty, TRUE))
                return -1;
            if (!empty)
                count++;
            continue;
        }
        {
            const uint8_t *start = p;
            TSBuf text;
            int ret;
            while (p < end && *p != '<' && *p != '{')
                p++;
            ts_buf_init(&text);
            ts_jsx_text(s->ctx, &text, (const char *)start, p - start);
            if (text.failed) {
                ts_buf_free(s->ctx, &text);
                return -1;
            }
            if (text.len == 0) {
                ts_buf_free(s->ctx, &text);
                continue;
            }
            ret = ts_jsx_emit_buf(s, &text);
            ts_buf_free(s->ctx, &text);
            if (ret)
                return -1;
            count++;
        }
    }
}

/* Attributes, leaving one value on the stack: the props object, or null. */
static __exception int ts_jsx_props(JSParseState *s, const uint8_t **pp, int depth)
{
    const uint8_t *p = *pp;
    const uint8_t *end = s->buf_end;
    BOOL any;

    p = ts_jsx_skip_space(p, end);
    any = (p < end && *p != '>' && *p != '/');
    if (!any) {
        emit_op(s, OP_null);
        *pp = p;
        return 0;
    }
    emit_op(s, OP_object);

    for (;;) {
        p = ts_jsx_skip_space(p, end);
        if (p >= end)
            return ts_jsx_error(s, p, "unterminated JSX attributes");
        if (*p == '>' || *p == '/')
            break;
        if (*p == '{') {
            /* {...spread} */
            BOOL empty;
            if (ts_jsx_embedded_expr(s, &p, &empty, TRUE))
                return -1;
            if (!empty) {
                emit_op(s, OP_null);        /* dummy excludeList */
                emit_op(s, OP_copy_data_properties);
                emit_u8(s, 2 | (1 << 2) | (0 << 5));
                emit_op(s, OP_drop);        /* excludeList */
                emit_op(s, OP_drop);        /* source */
            }
            continue;
        }
        {
            TSBuf aname;
            JSAtom name;
            int ret;
            ts_buf_init(&aname);
            if (!ts_jsx_read_name(s->ctx, &p, end, &aname, FALSE)) {
                ts_buf_free(s->ctx, &aname);
                return ts_jsx_error(s, p, "invalid JSX attribute name");
            }
            if (aname.failed) {
                ts_buf_free(s->ctx, &aname);
                return -1;
            }
            name = JS_NewAtomLen(s->ctx, aname.buf, aname.len);
            ts_buf_free(s->ctx, &aname);
            if (name == JS_ATOM_NULL)
                return -1;
            p = ts_jsx_skip_space(p, end);
            if (p >= end || *p != '=') {
                emit_op(s, OP_push_true);        /* bare attribute */
            } else {
                p++;
                p = ts_jsx_skip_space(p, end);
                if (p < end && (*p == '"' || *p == '\'')) {
                    int quote = *p++;
                    const uint8_t *vstart = p;
                    TSBuf val;
                    while (p < end && *p != quote)
                        p++;
                    if (p >= end) {
                        JS_FreeAtom(s->ctx, name);
                        return ts_jsx_error(s, p, "unterminated JSX attribute");
                    }
                    ts_buf_init(&val);
                    ts_jsx_entities(s->ctx, &val, (const char *)vstart, p - vstart);
                    p++;                    /* closing quote */
                    ret = ts_jsx_emit_buf(s, &val);
                    ts_buf_free(s->ctx, &val);
                    if (ret) {
                        JS_FreeAtom(s->ctx, name);
                        return -1;
                    }
                } else if (p < end && *p == '{') {
                    BOOL empty;
                    if (ts_jsx_embedded_expr(s, &p, &empty, FALSE)) {
                        JS_FreeAtom(s->ctx, name);
                        return -1;
                    }
                    if (empty)
                        emit_op(s, OP_push_true);
                } else if (p < end && *p == '<') {
                    if (ts_jsx_element(s, &p, depth + 1)) {
                        JS_FreeAtom(s->ctx, name);
                        return -1;
                    }
                } else {
                    JS_FreeAtom(s->ctx, name);
                    return ts_jsx_error(s, p, "invalid JSX attribute value");
                }
            }
            emit_op(s, OP_define_field);
            emit_atom(s, name);
            JS_FreeAtom(s->ctx, name);
        }
    }
    *pp = p;
    return 0;
}

/* A tag name: lower-case first letter, or one containing '-' or ':', is a
   string; anything else is an expression (`Foo`, `Foo.Bar`). */
static __exception int ts_jsx_emit_tag(JSParseState *s, const char *name, size_t len)
{
    size_t i;
    BOOL as_string;

    if (len == 0)
        return ts_emit_string(s, "", 0);
    as_string = (name[0] >= 'a' && name[0] <= 'z');
    for (i = 0; i < len && !as_string; i++)
        if (name[i] == '-' || name[i] == ':')
            as_string = TRUE;
    if (as_string)
        return ts_emit_string(s, name, len);

    /* `Foo` or `Foo.Bar.Baz` */
    {
        size_t start = 0, k = 0;
        JSAtom atom;
        while (k <= len) {
            if (k == len || name[k] == '.') {
                atom = JS_NewAtomLen(s->ctx, name + start, k - start);
                if (atom == JS_ATOM_NULL)
                    return -1;
                if (start == 0) {
                    ts_emit_get_var(s, atom);
                } else {
                    emit_op(s, OP_get_field);
                    emit_atom(s, atom);
                }
                JS_FreeAtom(s->ctx, atom);
                start = k + 1;
            }
            k++;
        }
    }
    return 0;
}

/* *pp points at '<'. Emits FACTORY(tag, props, ...children) and leaves *pp
   just past the element. */
static __exception int ts_jsx_element(JSParseState *s, const uint8_t **pp,
                                      int depth)
{
    const uint8_t *p = *pp;
    const uint8_t *end = s->buf_end;
    JSAtom factory;
    TSBuf tag_name;
    int children, argc = 2;

    if (depth > TS_JSX_MAX_DEPTH)
        return ts_jsx_error(s, p, "JSX nested too deeply");
    if (p >= end || *p != '<')
        return ts_jsx_error(s, p, "expecting JSX element");
    p = ts_jsx_skip_space(p + 1, end);

    factory = JS_NewAtom(s->ctx, TS_JSX_FACTORY);
    if (factory == JS_ATOM_NULL)
        return -1;
    ts_emit_get_var(s, factory);
    JS_FreeAtom(s->ctx, factory);

    if (p < end && *p == '>') {
        /* <>...</> (allowing whitespace/comments inside <> and </>) */
        JSAtom fragment = JS_NewAtom(s->ctx, TS_JSX_FRAGMENT);
        if (fragment == JS_ATOM_NULL)
            return -1;
        ts_emit_get_var(s, fragment);
        JS_FreeAtom(s->ctx, fragment);
        emit_op(s, OP_null);
        p++;
        children = ts_jsx_children(s, &p, NULL, 0, depth);
        if (children < 0)
            return -1;
        argc += children;
        goto emit_call;
    }

    ts_buf_init(&tag_name);
    if (!ts_jsx_read_name(s->ctx, &p, end, &tag_name, TRUE)) {
        ts_buf_free(s->ctx, &tag_name);
        return ts_jsx_error(s, p, "invalid JSX tag name");
    }
    if (tag_name.failed || ts_jsx_emit_tag(s, tag_name.buf, tag_name.len)) {
        ts_buf_free(s->ctx, &tag_name);
        return -1;
    }

    if (s->ts && p < end && *p == '<') {
        const uint8_t *after = ts_jsx_skip_type_args(p, end);
        if (after)
            p = after;
    }

    if (ts_jsx_props(s, &p, depth)) {
        ts_buf_free(s->ctx, &tag_name);
        return -1;
    }

    if (p + 1 < end && p[0] == '/' && p[1] == '>') {
        ts_buf_free(s->ctx, &tag_name);
        p += 2;
        goto emit_call;
    }
    if (p >= end || *p != '>') {
        ts_buf_free(s->ctx, &tag_name);
        return ts_jsx_error(s, p, "expecting '>' in JSX element");
    }
    p++;
    children = ts_jsx_children(s, &p, tag_name.buf, tag_name.len, depth);
    ts_buf_free(s->ctx, &tag_name);
    if (children < 0)
        return -1;
    argc += children;

 emit_call:
    if (argc > 65535)
        return ts_jsx_error(s, p, "too many JSX children");
    emit_op(s, OP_call);
    emit_u16(s, argc);
    *pp = p;
    return 0;
}

/* Entry point from js_parse_postfix_expr: the current token is '<' and JSX
   is enabled, so it starts an element. */
static __exception int ts_parse_jsx(JSParseState *s)
{
    const uint8_t *p = s->token.ptr;

    if (ts_jsx_element(s, &p, 0))
        return -1;
    s->buf_ptr = p;
    return next_token(s);
}

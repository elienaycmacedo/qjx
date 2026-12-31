/*
 * quickts: JSX lowering ("quicktsx").
 *
 * <tag a={x}>{child}text</tag> becomes what tsc, Babel and Bun make of it:
 *
 *   automatic  jsx("tag", {"a": x, children: [child, "text"]}, key)
 *              jsxDEV("tag", {...}, key, isStatic, undefined, this)
 *   classic    React.createElement("tag", {"a": x}, child, "text")
 *
 * The comments @jsxRuntime, @jsxImportSource, @jsx and @jsxFrag choose which.
 * The functions of the automatic runtime are bound to names that no source
 * can write ("<jsx>"), and their import is added after the file was parsed,
 * by ts_jsx_add_imports().
 *
 * JSX children are not JavaScript tokens, so this scans raw source bytes and
 * hands control back to the real tokenizer for every embedded expression:
 * point s->buf_ptr at the byte after '{', call next_token(), let
 * js_parse_assign_expr() emit the value, then resume raw scanning from
 * s->buf_ptr (which sits one past the closing '}'). That is the whole trick
 * that avoids a second tokenizer mode.
 *
 * Included from core/compiler/literals.c, a part of wirch.c.
 */

/* the names imported by the automatic runtime */
typedef enum {
    TS_JSX_JSX,
    TS_JSX_JSXS,
    TS_JSX_JSXDEV,
    TS_JSX_FRAG,
    TS_JSX_CREATE_ELEMENT,  /* from the package itself, not its runtime */
    TS_JSX_IMPORT_COUNT
} TSJsxImport;

static const char *const ts_jsx_import_names[TS_JSX_IMPORT_COUNT] = {
    "jsx", "jsxs", "jsxDEV", "Fragment", "createElement",
};

/* An element being lowered */
typedef struct {
    int func_pos;           /* the atom of the function, to be patched */
    int key_start, key_end; /* code of the key, moved after the children */
    int base;               /* values of the call under the children */
    bool classic;
    bool create_element;    /* the key comes after a {...spread} */
    bool spread;            /* a {...spread} attribute was seen */
    bool array;             /* a {...spread} child: array and index on the stack */
} TSJsxElement;

static int add_import(JSParseState *s, JSModuleDef *m,
                      JSAtom local_name, JSAtom import_name);
static int add_req_module_entry(JSContext *ctx, JSModuleDef *m,
                                JSAtom module_name, JSValueConst attributes,
                                JSImportPhaseEnum phase);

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
static int ts_jsx_error(JSParseState *s, const uint8_t *p, const char *msg)
{
    JSToken old = s->token;
    const uint8_t *q = s->token.ptr;
    int r;

    /* the line of p, and not the one of the token before it */
    for (; q < p; q++) {
        if (*q == '\n' || (*q == '\r' && q + 1 < s->buf_end && q[1] != '\n')) {
            s->token.line_num++;
            s->token.line_start = q + 1;
        }
    }
    s->token.ptr = p;
    r = js_parse_error(s, "%s", msg);
    s->token.line_num = old.line_num;
    s->token.line_start = old.line_start;
    s->token.ptr = old.ptr;
    return r;
}

/* Give the source back to the tokenizer at p, counting the lines that were
   scanned here: the positions of what comes next depend on it. */
static void ts_jsx_resume(JSParseState *s, const uint8_t *p)
{
    const uint8_t *q = s->buf_ptr;

    while (q < p) {
        int len = 0;
        if (*q == '\n')
            len = 1;
        else if (*q == '\r')
            len = (q + 1 < p && q[1] == '\n') ? 2 : 1;
        else if (*q == 0xe2 && p - q >= 3 && q[1] == 0x80 && (q[2] == 0xa8 || q[2] == 0xa9))
            len = 3;            /* U+2028 and U+2029 */
        if (len) {
            q += len;
            s->line_num++;
            s->line_start = q;
            s->eol = q - 1;
        } else {
            q++;
        }
    }
    s->mark = p;
    s->buf_ptr = p;
}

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

static const uint8_t *ts_jsx_skip_type_args(JSParseState *s, const uint8_t *p);

static BOOL ts_jsx_ident_char(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_' || c == '$' || c == '-' || c >= 0x80;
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

/* the number of '#NN' or '#xHH': 1, 0 if it is not one, or -1 if there is no
   such code point */
static int ts_jsx_number(const char *e, size_t len, uint32_t *pv)
{
    uint32_t v = 0;
    size_t k = 1;
    int base = 10;
    BOOL neg = FALSE, big = FALSE;

    if (k < len && (e[k] == 'x' || e[k] == 'X')) {
        base = 16;
        k++;
    }
    if (k < len && e[k] == '-') {
        neg = TRUE;
        k++;
    }
    if (k >= len)
        return 0;
    for (; k < len; k++) {
        int d = e[k];
        if (d >= '0' && d <= '9')
            d -= '0';
        else if (base == 16 && d >= 'a' && d <= 'f')
            d = d - 'a' + 10;
        else if (base == 16 && d >= 'A' && d <= 'F')
            d = d - 'A' + 10;
        else
            return 0;
        if (!big)
            v = v * base + d;
        if (v > 0x10ffff)
            big = TRUE;
    }
    if (big || (neg && v))
        return -1;
    *pv = v;
    return 1;
}

/* the references of a text or an attribute, in the source: an impossible code
   point is an error, as in Bun */
static __exception int ts_jsx_check_entities(JSParseState *s, const uint8_t *p,
                                             const uint8_t *end)
{
    const uint8_t *semi;
    uint32_t v;
    char msg[96];

    for (; p < end; p++) {
        if (*p != '&' || p + 1 >= end || p[1] != '#')
            continue;
        semi = memchr(p, ';', end - p);
        if (!semi)
            break;
        if (ts_jsx_number((const char *)p + 1, semi - p - 1, &v) < 0) {
            snprintf(msg, sizeof(msg), "JSX entity escape is too big: %.*s",
                     (int)min_int(semi - p - 1, 40), (const char *)p + 1);
            return ts_jsx_error(s, p, msg);
        }
    }
    return 0;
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
            uint32_t v;
            BOOL ok = ts_jsx_number(e, elen, &v) > 0;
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
   *pempty is set when the braces held nothing but whitespace/comments.
   `...` is accepted, and reported, when pspread is not NULL. */
static __exception int ts_jsx_embedded_expr(JSParseState *s, const uint8_t **pp,
                                            BOOL *pempty, BOOL *pspread)
{
    if (pspread)
        *pspread = FALSE;
    ts_jsx_resume(s, *pp + 1);
    if (next_token(s))
        return -1;
    if (s->token.val == '}') {
        *pempty = TRUE;
        *pp = s->buf_ptr;
        return 0;
    }
    if (pspread && s->token.val == TOK_ELLIPSIS) {
        *pspread = TRUE;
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

static __exception int ts_jsx_element(JSParseState *s, const uint8_t **pp);

/* A child was pushed. From the first {...spread} child
   on they are collected in an array, as the arguments of a call are. */
static void ts_jsx_child_done(JSParseState *s, const TSJsxElement *e, BOOL spread)
{
    if (!e->array)
        return;
    if (spread) {
        emit_op(s, OP_append);
    } else {
        /* array idx val */
        emit_op(s, OP_define_array_el);
        emit_op(s, OP_inc);
    }
}

static BOOL ts_jsx_is_spread(const uint8_t *p, const uint8_t *end)
{
    p = ts_jsx_skip_space(p + 1, end);
    return end - p >= 3 && p[0] == '.' && p[1] == '.' && p[2] == '.';
}

/* Children, up to the matching closing tag. Each child leaves one value on
   the stack; returns how many, or -1. */
static int ts_jsx_children(JSParseState *s, const uint8_t **pp,
                           const char *name, size_t name_len,
                           TSJsxElement *e)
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
            if (ts_jsx_element(s, &p))
                return -1;
            ts_jsx_child_done(s, e, FALSE);
            count++;
            continue;
        }
        if (p[0] == '{') {
            BOOL empty, spread;
            if (!e->array && ts_jsx_is_spread(p, end)) {
                if (e->base + count > 65535)
                    return ts_jsx_error(s, p, "too many JSX children");
                emit_op(s, OP_array_from);
                emit_u16(s, e->base + count);
                emit_op(s, OP_push_i32);
                emit_u32(s, e->base + count);
                e->array = true;
            }
            if (ts_jsx_embedded_expr(s, &p, &empty, &spread))
                return -1;
            if (!empty) {
                ts_jsx_child_done(s, e, spread);
                count++;
            }
            continue;
        }
        {
            const uint8_t *start = p;
            TSBuf text;
            int ret;
            while (p < end && *p != '<' && *p != '{')
                p++;
            if (ts_jsx_check_entities(s, start, p))
                return -1;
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
            ts_jsx_child_done(s, e, FALSE);
            count++;
        }
    }
}

/* Move the code in [start, end) of the current function to its end. */
static __exception int ts_move_code_to_end(JSParseState *s, int start, int end)
{
    JSFunctionDef *fd = s->cur_func;
    uint8_t *buf = fd->byte_code.buf, *tmp;
    int size = fd->byte_code.size, len = end - start, i;

    if (len == 0 || end == size)
        return 0;
    tmp = js_malloc(s->ctx, len);
    if (!tmp)
        return -1;
    memcpy(tmp, buf + start, len);
    memmove(buf + start, buf + end, size - end);
    memcpy(buf + size - len, tmp, len);
    js_free(s->ctx, tmp);
    /* the position of a label is the one after its OP_label */
    for (i = 0; i < fd->label_count; i++) {
        LabelSlot *ls = &fd->label_slots[i];
        if (ls->pos > end)
            ls->pos -= len;
        else if (ls->pos > start)
            ls->pos += size - end;
    }
    fd->last_opcode_pos = -1;
    return 0;
}

/* `key` was set twice, or it needs to go in the props after all: discard the
   first value, still evaluating it. */
static __exception int ts_jsx_drop_key(JSParseState *s, TSJsxElement *e)
{
    if (e->key_end == e->key_start)
        return 0;
    if (ts_move_code_to_end(s, e->key_start, e->key_end))
        return -1;
    emit_op(s, OP_drop);
    e->key_start = e->key_end = 0;
    return 0;
}

/* The key goes in the props after all, in its place among the others. */
static __exception int ts_jsx_key_to_prop(JSParseState *s, TSJsxElement *e, JSAtom name)
{
    int end = s->cur_func->byte_code.size;

    if (e->key_end == e->key_start)
        return 0;
    emit_op(s, OP_define_field);
    emit_atom(s, name);
    if (ts_move_code_to_end(s, e->key_end, end))
        return -1;
    e->key_start = e->key_end = 0;
    return 0;
}

/* `{name}`, `{a.name}`, `{a["name"]}` or `{"name"}` as an attribute: finds
   the name. The expression itself is checked when it is compiled. */
static BOOL ts_jsx_punned(const uint8_t *p, const uint8_t *end,
                          const uint8_t **pname, size_t *plen)
{
    BOOL dot = TRUE, first = TRUE;

    for (p++;; first = FALSE) {
        const uint8_t *start;
        BOOL bracket = FALSE;

        p = ts_jsx_skip_space(p, end);
        if (p >= end)
            return FALSE;
        if (!dot) {
            if (*p == '}' || *p == '!')
                return TRUE;
            if (end - p > 2 && ((p[0] == 'a' && p[1] == 's' && lre_is_space(p[2])) ||
                                (end - p > 9 && !memcmp(p, "satisfies", 9))))
                return TRUE;
            if (*p == '?' && end - p > 1 && p[1] == '.')
                p++;
            if (*p == '.') {
                p++;
                dot = TRUE;
                continue;
            }
            if (*p != '[')
                return FALSE;
            bracket = TRUE;
            p = ts_jsx_skip_space(p + 1, end);
        }
        if (p < end && (*p == '"' || *p == '\'') && (bracket || first)) {
            int quote = *p++;
            start = p;
            while (p < end && *p != quote) {
                if (*p == '\\' || *p == '\n')
                    return FALSE;
                p++;
            }
            if (p >= end)
                return FALSE;
            *plen = p++ - start;
            if (bracket) {
                p = ts_jsx_skip_space(p, end);
                if (p >= end || *p++ != ']')
                    return FALSE;
            }
        } else {
            if (bracket)
                return FALSE;
            start = p;
            while (p < end && (*p >= 0x80 || *p == '_' || *p == '$' ||
                               (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                               (*p >= '0' && *p <= '9' && p > start) ||
                               (*p == '\\' && end - p > 2 && p[1] == 'u'))) {
                if (*p == '\\' && p[2] == '{') {
                    while (p < end && *p != '}' && *p != '\n')
                        p++;
                    if (p >= end || *p != '}')
                        return FALSE;
                }
                p++;
            }
            *plen = p - start;
            if (*plen == 0)
                return FALSE;
#define TS_IS_WORD(w) (*plen == sizeof(w) - 1 && !memcmp(start, w, sizeof(w) - 1))
            if (first && (TS_IS_WORD("this") || TS_IS_WORD("true") ||
                          TS_IS_WORD("false") || TS_IS_WORD("null")))
                return FALSE;
#undef TS_IS_WORD
        }
        *pname = start;
        dot = FALSE;
    }
}

/* Attributes, leaving one value on the stack: the props object, or null. */
static __exception int ts_jsx_props(JSParseState *s, const uint8_t **pp,
                                    TSJsxElement *e)
{
    const uint8_t *p = *pp;
    const uint8_t *end = s->buf_end;
    BOOL any;

    p = ts_jsx_skip_space(p, end);
    any = (p < end && *p != '>' && *p != '/');
    if (!any) {
        emit_op(s, e->classic ? OP_null : OP_object);
        *pp = p;
        return 0;
    }
    emit_op(s, OP_object);

    for (;;) {
        const uint8_t *pun = NULL;
        size_t pun_len = 0;

        p = ts_jsx_skip_space(p, end);
        if (p >= end)
            return ts_jsx_error(s, p, "unterminated JSX attributes");
        if (*p == '>' || *p == '/')
            break;
        if (*p == '{' && !ts_jsx_punned(p, end, &pun, &pun_len)) {
            pun = NULL;
            /* {...spread} */
            BOOL empty, spread;
            if (ts_jsx_embedded_expr(s, &p, &empty, &spread))
                return -1;
            if (!spread)
                return ts_jsx_error(s, p, "expecting '...' in JSX attributes");
            e->spread = true;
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
            int ret, value_pos;
            BOOL bare = FALSE, is_key = FALSE;
            ts_buf_init(&aname);
            if (pun) {
                const uint8_t *pun_end = pun + pun_len;
                while (pun < pun_end) {
                    if (*pun == '\\') {
                        int c;
                        pun++;
                        c = lre_parse_escape(&pun, true);
                        if (c < 0)
                            break;  /* the expression is refused below */
                        ts_buf_put_utf8(s->ctx, &aname, c);
                    } else {
                        ts_buf_putc(s->ctx, &aname, *pun++);
                    }
                }
            } else if ((*p >= '0' && *p <= '9') ||
                !ts_jsx_read_name(s->ctx, &p, end, &aname, FALSE)) {
                ts_buf_free(s->ctx, &aname);
                return ts_jsx_error(s, p, "invalid JSX attribute name");
            }
            if (aname.failed) {
                ts_buf_free(s->ctx, &aname);
                return -1;
            }
            name = JS_NewAtomLen(s->ctx, aname.buf, aname.len);
            if (!e->classic)
                is_key = aname.len == 3 && !memcmp(aname.buf, "key", 3);
            ts_buf_free(s->ctx, &aname);
            if (name == JS_ATOM_NULL)
                return -1;
            if (is_key) {
                /* the key can only override one that came in a spread as a
                   property, and then only createElement() will do */
                if (e->spread)
                    e->create_element = true;
                if (e->spread ? ts_jsx_key_to_prop(s, e, name) : ts_jsx_drop_key(s, e)) {
                    JS_FreeAtom(s->ctx, name);
                    return -1;
                }
                is_key = !e->create_element;
            }
            value_pos = s->cur_func->byte_code.size;
            p = ts_jsx_skip_space(p, end);
            if (!pun && (p >= end || *p != '=')) {
                /* a bare `key` is ignored, as in Bun; tsc makes it `true` */
                bare = TRUE;
                if (!is_key)
                    emit_op(s, OP_push_true);
            } else {
                if (!pun)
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
                    if (ts_jsx_check_entities(s, vstart, p)) {
                        JS_FreeAtom(s->ctx, name);
                        return -1;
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
                    if (ts_jsx_embedded_expr(s, &p, &empty, NULL)) {
                        JS_FreeAtom(s->ctx, name);
                        return -1;
                    }
                    if (empty) {
                        JS_FreeAtom(s->ctx, name);
                        return ts_jsx_error(s, p, "expecting an expression in JSX attribute");
                    }
                } else if (p < end && *p == '<') {
                    if (ts_jsx_element(s, &p)) {
                        JS_FreeAtom(s->ctx, name);
                        return -1;
                    }
                } else {
                    JS_FreeAtom(s->ctx, name);
                    return ts_jsx_error(s, p, "invalid JSX attribute value");
                }
            }
            if (is_key) {
                if (!bare) {
                    e->key_start = value_pos;
                    e->key_end = s->cur_func->byte_code.size;
                }
            } else if (name == JS_ATOM___proto__ && !pun) {
                emit_op(s, OP_set_proto);   /* as in an object literal */
            } else {
                emit_op(s, OP_define_field);
                emit_atom(s, name);
            }
            JS_FreeAtom(s->ctx, name);
        }
    }
    *pp = p;
    return 0;
}

/* `this` may still be missing in the constructor of a derived class. At the top
   of a CommonJS module, asking for it is what tells the format of the file. */
static JSFunctionDef *ts_jsx_this_func(JSParseState *s)
{
    JSFunctionDef *fd = s->cur_func;

    while (fd->func_type == JS_PARSE_FUNC_ARROW && fd->parent)
        fd = fd->parent;
    return fd;
}

static BOOL ts_jsx_has_this(JSParseState *s)
{
    JSFunctionDef *fd = ts_jsx_this_func(s);

    return !fd->is_derived_class_constructor && (fd->parent || !s->cjs);
}

/* What is not defined is reported where the tag names it. */
static void ts_jsx_emit_loc(JSParseState *s, const uint8_t *ptr)
{
    const uint8_t *q = s->buf_ptr, *line_start = s->line_start;
    int line_num = s->line_num;

    for (; q < ptr; q++) {
        if (*q == '\n' || (*q == '\r' && q[1] != '\n')) {
            line_num++;
            line_start = q + 1;
        }
    }
    emit_source_loc_quiet(s, line_num, get_col_num(s, line_start, ptr));
}

/* `Foo` or `Foo.Bar.Baz`; `last_op` reads the last member */
static __exception int ts_jsx_emit_path(JSParseState *s, const char *name, size_t len,
                                        int last_op)
{
    size_t start = 0, k;

    for (k = 0; k <= len; k++) {
        JSAtom atom;
        if (k < len && name[k] != '.')
            continue;
        atom = JS_NewAtomLen(s->ctx, name + start, k - start);
        if (atom == JS_ATOM_NULL)
            return -1;
        if (start == 0 && atom == JS_ATOM_this && s->cjs && !ts_jsx_has_this(s)) {
            emit_op(s, OP_undefined);
        } else if (start == 0) {
            ts_emit_get_var(s, atom);
        } else {
            emit_op(s, k == len ? last_op : OP_get_field);
            emit_atom(s, atom);
        }
        JS_FreeAtom(s->ctx, atom);
        start = k + 1;
    }
    return 0;
}

/* A tag name: lower-case first letter, or one containing '-' or ':', is a
   string; anything else is an expression (`Foo`, `Foo.Bar`). */
static __exception int ts_jsx_emit_tag(JSParseState *s, const char *name, size_t len,
                                       const uint8_t *ptr)
{
    size_t i;
    BOOL as_string;

    if (len == 0)
        return ts_emit_string(s, "", 0);
    as_string = (name[0] >= 'a' && name[0] <= 'z');
    if (memchr(name, '.', len)) {
        if (memchr(name, '-', len))
            return js_parse_error(s, "invalid JSX tag name");
        as_string = FALSE;      /* `<motion.div>` */
    }
    for (i = 0; i < len && !as_string; i++)
        if (name[i] == '-' || name[i] == ':')
            as_string = TRUE;
    if (as_string)
        return ts_emit_string(s, name, len);

    ts_jsx_emit_loc(s, ptr);
    return ts_jsx_emit_path(s, name, len, OP_get_field);
}

/* the local name of an imported function */
static JSAtom ts_jsx_local_name(JSContext *ctx, TSJsxImport which)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "<%s>", ts_jsx_import_names[which]);
    return JS_NewAtom(ctx, buf);
}

static __exception int ts_jsx_emit_import(JSParseState *s, TSJsxImport which)
{
    JSAtom atom = ts_jsx_local_name(s->ctx, which);

    if (atom == JS_ATOM_NULL)
        return -1;
    s->jsx_opt.used |= 1 << which;
    ts_emit_get_var(s, atom);
    JS_FreeAtom(s->ctx, atom);
    return 0;
}

/* Read the @jsx comments. They count wherever they are in the file, and the
   last one wins, so look at all of it before lowering the first element. A
   light scan is enough: a comment is told from a string, and that is all. */
static void ts_jsx_read_comments(JSParseState *s)
{
    TSJsxOptions *o = &s->jsx_opt;
    const uint8_t *p = s->buf_start, *end = s->buf_end, *stop;
    BOOL block;

    o->scanned = true;
    while (p < end) {
        if (*p == '"' || *p == '\'') {
            int quote = *p++;
            stop = p;
            while (stop < end && *stop != quote && *stop != '\n')
                stop += (*stop == '\\' && stop + 1 < end) ? 2 : 1;
            /* an apostrophe in a JSX text has no pair in its line */
            if (stop < end && *stop == quote)
                p = stop + 1;
            continue;
        }
        if (p[0] != '/' || p + 1 >= end || (p[1] != '/' && p[1] != '*')) {
            p++;
            continue;
        }
        block = (p[1] == '*');
        p += 2;
        for (stop = p; stop < end; stop++) {
            if (block ? (stop + 1 < end && stop[0] == '*' && stop[1] == '/') : *stop == '\n')
                break;
        }
        while (p < stop) {
            const uint8_t *name, *value;
            size_t name_len, len;

            if (*p++ != '@' || stop - p < 3 || memcmp(p, "jsx", 3))
                continue;
            name = p;
            while (p < stop && ts_jsx_ident_char(*p))
                p++;
            name_len = p - name;
            while (p < stop && ts_jsx_space(*p))
                p++;
            value = p;
            while (p < stop && !ts_jsx_space(*p))
                p++;
            len = p - value;
            if (len == 0 || value == name + name_len)
                continue;
            if (name_len == 10 && !memcmp(name, "jsxRuntime", 10)) {
                if (len == 7 && !memcmp(value, "classic", 7))
                    o->classic = true;
                else if (len == 9 && !memcmp(value, "automatic", 9))
                    o->classic = false;
            } else if (name_len == 15 && !memcmp(name, "jsxImportSource", 15)) {
                o->source = (const char *)value;
                o->source_len = len;
            } else if (name_len == 7 && !memcmp(name, "jsxFrag", 7)) {
                o->fragment = (const char *)value;
                o->fragment_len = len;
            } else if (name_len == 3) {
                o->factory = (const char *)value;
                o->factory_len = len;
            }
        }
        p = stop;
    }
}

/* The value of @jsx or @jsxFrag: a name, a path, `null` or a string. Returns
   1 when it left an object under the value, to be the `this` of a call. */
static int ts_jsx_emit_classic_name(JSParseState *s, const char *name, size_t len,
                                    BOOL is_call)
{
    BOOL method = is_call && memchr(name, '.', len) != NULL;

    if (len >= 2 && (name[0] == '"' || name[0] == '\'') && name[len - 1] == name[0])
        return ts_emit_string(s, name + 1, len - 2);
    if (len == 4 && !memcmp(name, "null", 4)) {
        emit_op(s, OP_null);
        return 0;
    }
    if (ts_jsx_emit_path(s, name, len, method ? OP_get_field2 : OP_get_field))
        return -1;
    return method;
}

/* Change the function an element calls, once the element is known. */
static __exception int ts_jsx_set_function(JSParseState *s, const TSJsxElement *e,
                                           TSJsxImport which)
{
    uint8_t *p = s->cur_func->byte_code.buf + e->func_pos;
    JSAtom atom;

    if (dbuf_error(&s->cur_func->byte_code))
        return 0;       /* reported by js_create_function() */
    atom = ts_jsx_local_name(s->ctx, which);
    if (atom == JS_ATOM_NULL)
        return -1;
    s->jsx_opt.used |= 1 << which;
    JS_FreeAtom(s->ctx, get_u32(p));
    put_u32(p, atom);
    return 0;
}

/* The import statements of the automatic runtime. It loads before anything
   the file itself imports. */
static __exception int ts_jsx_add_imports(JSParseState *s)
{
    JSContext *ctx = s->ctx;
    JSFunctionDef *fd = s->cur_func;
    JSModuleDef *m = fd->module;
    TSJsxOptions *o = &s->jsx_opt;
    const char *source = o->source ? o->source : "react";
    int len = o->source ? (int)o->source_len : 5, i, pass, idx, first, front = 0;

    if (!m)
        return js_parse_error(s, "the automatic JSX runtime needs a module");
    for (pass = 0; pass < 2; pass++) {
        /* the runtime, then the package for createElement() */
        int mask = pass ? 1 << TS_JSX_CREATE_ELEMENT : (1 << TS_JSX_CREATE_ELEMENT) - 1;
        JSReqModuleEntry entry;
        JSAtom name;
        DynBuf b;

        if (!(o->used & mask))
            continue;
        js_dbuf_init(ctx, &b);
        dbuf_put(&b, (const uint8_t *)source, len);
        if (!pass)
            dbuf_putstr(&b, o->dev ? "/jsx-dev-runtime" : "/jsx-runtime");
        if (dbuf_error(&b)) {
            dbuf_free(&b);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        name = JS_NewAtomLen(ctx, (const char *)b.buf, b.size);
        dbuf_free(&b);
        if (name == JS_ATOM_NULL)
            return -1;
        idx = add_req_module_entry(ctx, m, name, JS_UNDEFINED,
                                   JS_IMPORT_PHASE_EVALUATION);
        JS_FreeAtom(ctx, name);
        if (idx < 0)
            return -1;
        first = m->import_entries_count;
        for (i = 0; i < TS_JSX_IMPORT_COUNT; i++) {
            JSAtom local, import;
            int ret;

            if (!(o->used & mask & (1 << i)))
                continue;
            local = ts_jsx_local_name(ctx, i);
            import = JS_NewAtom(ctx, ts_jsx_import_names[i]);
            ret = (local == JS_ATOM_NULL || import == JS_ATOM_NULL) ? -1 :
                add_import(s, m, local, import);
            JS_FreeAtom(ctx, local);
            JS_FreeAtom(ctx, import);
            if (ret)
                return -1;
        }
        for (i = first; i < m->import_entries_count; i++)
            m->import_entries[i].req_module_idx = idx;
        if (idx <= front) {     /* the file imports it, and first */
            front = idx + 1;
            continue;
        }
        /* move the entry from idx to front */
        entry = m->req_module_entries[idx];
        memmove(&m->req_module_entries[front + 1], &m->req_module_entries[front],
                (idx - front) * sizeof(entry));
        m->req_module_entries[front] = entry;
#define MOVED(n) ((n) == idx ? front : (n) >= front && (n) < idx ? (n) + 1 : (n))
        for (i = 0; i < m->import_entries_count; i++)
            m->import_entries[i].req_module_idx = MOVED(m->import_entries[i].req_module_idx);
        for (i = 0; i < m->export_entries_count; i++) {
            JSExportEntry *me = &m->export_entries[i];
            if (me->export_type == JS_EXPORT_TYPE_INDIRECT)
                me->u.req_module_idx = MOVED(me->u.req_module_idx);
        }
        for (i = 0; i < m->star_export_entries_count; i++)
            m->star_export_entries[i].req_module_idx = MOVED(m->star_export_entries[i].req_module_idx);
#undef MOVED
        front++;
    }
    return 0;
}

/* The end of an element: everything is on the stack but the key. */
static __exception int ts_jsx_finish(JSParseState *s, TSJsxElement *e, int children,
                                     BOOL method)
{
    BOOL is_static = children > 1 || e->array, dev = s->jsx_opt.dev;
    BOOL has_key = e->key_end != e->key_start;
    JSAtom name;
    int argc;

    if (e->create_element && ts_jsx_set_function(s, e, TS_JSX_CREATE_ELEMENT))
        return -1;
    if (e->classic || e->create_element) {
        if (e->array) {
            /* func [obj] array idx */
            emit_op(s, OP_drop);
            if (method) {
                emit_op(s, OP_perm3);
            } else {
                emit_op(s, OP_undefined);
                emit_op(s, OP_swap);
            }
            emit_op(s, OP_apply);
            emit_u16(s, 0);
        } else {
            emit_op(s, method ? OP_call_method : OP_call);
            emit_u16(s, e->base + children);
        }
        return 0;
    }

    if (e->array) {
        emit_op(s, OP_drop);        /* idx */
    } else if (children > 1) {
        emit_op(s, OP_array_from);
        emit_u16(s, children);
    }
    if (children > 0 || e->array) {
        name = JS_NewAtom(s->ctx, "children");
        if (name == JS_ATOM_NULL)
            return -1;
        emit_op(s, OP_define_field);
        emit_atom(s, name);
        JS_FreeAtom(s->ctx, name);
    }
    argc = 2;
    if (has_key && ts_move_code_to_end(s, e->key_start, e->key_end))
        return -1;
    if (has_key || dev)
        argc++;
    if (dev) {
        if (!has_key)
            emit_op(s, OP_undefined);
        emit_op(s, is_static ? OP_push_true : OP_push_false);
        emit_op(s, OP_undefined);               /* source */
        if (ts_jsx_has_this(s)) {
            ts_emit_get_var(s, JS_ATOM_this);   /* self */
        } else if (s->cjs && ts_jsx_this_func(s) == ts_root(s->cur_func)) {
            JSFunctionDef *root = ts_root(s->cur_func);
            if (root->ts_self == JS_ATOM_NULL) {
                root->ts_self = JS_NewAtom(s->ctx, "<self>");
                if (root->ts_self == JS_ATOM_NULL)
                    return -1;
            }
            ts_emit_get_var(s, root->ts_self);
        } else {
            emit_op(s, OP_undefined);
        }
        argc += 3;
    } else if (is_static && ts_jsx_set_function(s, e, TS_JSX_JSXS)) {
        return -1;
    }
    emit_op(s, OP_call);
    emit_u16(s, argc);
    return 0;
}

/* *pp points at '<'. Emits the call that makes the element and leaves *pp
   just past it. */
static __exception int ts_jsx_element(JSParseState *s, const uint8_t **pp)
{
    const uint8_t *tag_ptr;
    const uint8_t *p = *pp;
    const uint8_t *end = s->buf_end;
    TSBuf tag_name;
    int children, method = 0;
    TSJsxOptions *o = &s->jsx_opt;
    TSJsxElement elem = { 0 }, *e = &elem;

    if (js_check_stack_overflow(s->ctx->rt, 0))
        return ts_jsx_error(s, p, "JSX nested too deeply");
    if (p >= end || *p != '<')
        return ts_jsx_error(s, p, "expecting JSX element");
    p = ts_jsx_skip_space(p + 1, end);

    if (!o->scanned)
        ts_jsx_read_comments(s);
    e->classic = o->classic;
    if (e->classic) {
        const char *name = o->factory ? o->factory : "React.createElement";
        method = ts_jsx_emit_classic_name(s, name, o->factory ? o->factory_len : strlen(name), TRUE);
        if (method < 0)
            return -1;
        e->base = 2;
    } else {
        if (ts_jsx_emit_import(s, o->dev ? TS_JSX_JSXDEV : TS_JSX_JSX))
            return -1;
        e->func_pos = s->cur_func->last_opcode_pos + 1;
    }

    if (p < end && *p == '>') {
        /* <>...</> (allowing whitespace/comments inside <> and </>) */
        if (e->classic) {
            const char *name = o->fragment ? o->fragment : "React.Fragment";
            if (ts_jsx_emit_classic_name(s, name, o->fragment ? o->fragment_len : strlen(name), FALSE))
                return -1;
        } else if (ts_jsx_emit_import(s, TS_JSX_FRAG)) {
            return -1;
        }
        emit_op(s, e->classic ? OP_null : OP_object);
        p++;
        children = ts_jsx_children(s, &p, NULL, 0, e);
        if (children < 0)
            return -1;
        goto emit_call;
    }

    ts_buf_init(&tag_name);
    tag_ptr = p;
    if (!ts_jsx_read_name(s->ctx, &p, end, &tag_name, TRUE)) {
        ts_buf_free(s->ctx, &tag_name);
        return ts_jsx_error(s, p, "invalid JSX tag name");
    }
    if (tag_name.failed || ts_jsx_emit_tag(s, tag_name.buf, tag_name.len, tag_ptr)) {
        ts_buf_free(s->ctx, &tag_name);
        return -1;
    }

    if (s->ts && p < end && *p == '<') {
        p = ts_jsx_skip_type_args(s, p);
        if (!p) {
            ts_buf_free(s->ctx, &tag_name);
            return -1;
        }
    }

    if (ts_jsx_props(s, &p, e)) {
        ts_buf_free(s->ctx, &tag_name);
        return -1;
    }
    if (e->create_element)
        e->base = 2;            /* the children are arguments */

    if (p + 1 < end && p[0] == '/' && p[1] == '>') {
        ts_buf_free(s->ctx, &tag_name);
        p += 2;
        children = 0;
        goto emit_call;
    }
    if (p >= end || *p != '>') {
        ts_buf_free(s->ctx, &tag_name);
        return ts_jsx_error(s, p, "expecting '>' in JSX element");
    }
    p++;
    children = ts_jsx_children(s, &p, tag_name.buf, tag_name.len, e);
    ts_buf_free(s->ctx, &tag_name);
    if (children < 0)
        return -1;

 emit_call:
    if (2 + children > 65535)
        return ts_jsx_error(s, p, "too many JSX children");
    *pp = p;
    return ts_jsx_finish(s, e, children, method);
}

/* `<Comp<T> prop={x} />`: TypeScript type arguments on a JSX element. p is at
   the '<'; returns what follows the '>' that closes it, or NULL after an
   error. That '>' may be the start of a token such as '>='. */
static const uint8_t *ts_jsx_skip_type_args(JSParseState *s, const uint8_t *p)
{
    ts_jsx_resume(s, p);
    if (next_token(s) || ts_next_lt(s))
        return NULL;
    for (;;) {
        if (ts_skip_type(s))
            return NULL;
        if (s->token.val != ',')
            break;
        if (next_token(s))
            return NULL;
    }
    if (!ts_starts_with_gt(s)) {
        ts_error(s, "'>' expected after the type arguments");
        return NULL;
    }
    return s->token.ptr + 1;
}

/* The '{' at p: returns what follows its '}', or NULL. */
static const uint8_t *ts_jsx_scan_braces(JSParseState *s, const uint8_t *p)
{
    ts_jsx_resume(s, p);
    if (next_token(s) || js_parse_skip_parens(s, NULL, false, &p))
        return NULL;
    return p;
}

/* For the lookahead of js_parse_skip_parens(): p points at a '<' that may
   start an element. Returns what follows the element, or NULL if it is
   something else, such as the type parameters of an arrow function. */
static const uint8_t *ts_jsx_scan(JSParseState *s, const uint8_t *p)
{
    const uint8_t *end = s->buf_end, *name, *q;
    size_t len;
    BOOL first = TRUE;

    if (js_check_stack_overflow(s->ctx->rt, 0))
        return NULL;
    name = p = ts_jsx_skip_space(p + 1, end);
    while (p < end && (ts_jsx_ident_char(*p) || *p == '.' || *p == ':'))
        p++;
    len = p - name;
    if (len) {
        q = ts_jsx_skip_space(p, end);
        while (q < end && (*q == '.' || *q == ':')) {       /* `<a . b>` */
            p = ts_jsx_skip_space(q + 1, end);
            while (p < end && ts_jsx_ident_char(*p))
                p++;
            q = ts_jsx_skip_space(p, end);
        }
        if (s->ts && p < end && *p == '<' && !(p = ts_jsx_skip_type_args(s, p)))
            return NULL;
    } else if (p >= end || *p != '>') {
        return NULL;
    }
    for (;; first = FALSE) {
        p = ts_jsx_skip_space(p, end);
        if (p >= end)
            return NULL;
        if (*p == '>')
            break;
        if (*p == '/')
            return p + 1 < end && p[1] == '>' ? p + 2 : NULL;
        if (*p == '{') {
            if (!(p = ts_jsx_scan_braces(s, p)))
                return NULL;
            continue;
        }
        for (q = p; p < end && (ts_jsx_ident_char(*p) || *p == ':'); p++)
            continue;
        if (p == q)
            return NULL;
        len = first && p - q == 7 && !memcmp(q, "extends", 7) ? 0 : len;
        p = ts_jsx_skip_space(p, end);
        if (p >= end)
            return NULL;
        if (*p == ':') {                                    /* `a : b` */
            p = ts_jsx_skip_space(p + 1, end);
            while (p < end && ts_jsx_ident_char(*p))
                p++;
            p = ts_jsx_skip_space(p, end);
        }
        if (p >= end || *p != '=') {
            if (!len)
                return NULL;                                /* `<T extends U>` */
            continue;
        }
        len = len ? len : 1;
        p = ts_jsx_skip_space(p + 1, end);
        if (p >= end)
            return NULL;
        if (*p == '"' || *p == '\'') {
            p = memchr(p + 1, *p, end - p - 1);
            if (p)
                p++;
        } else if (*p == '{') {
            p = ts_jsx_scan_braces(s, p);
        } else {
            p = *p == '<' ? ts_jsx_scan(s, p) : NULL;
        }
        if (!p)
            return NULL;
    }
    for (p++;;) {
        while (p < end && *p != '<' && *p != '{')
            p++;
        if (p >= end)
            return NULL;
        if (*p == '<' && p + 1 < end && p[1] == '/')
            break;
        p = *p == '<' ? ts_jsx_scan(s, p) : ts_jsx_scan_braces(s, p);
        if (!p)
            return NULL;
    }
    /* the name tells `<T>(x) => x` in a type from an element */
    p = ts_jsx_skip_space(p + 2, end);
    q = name;
    while (p < end && *p != '>') {
        if (ts_jsx_ident_char(*p) || *p == '.' || *p == ':') {
            q = ts_jsx_skip_space(q, end);
            if (*q++ != *p)
                return NULL;
            p++;
        } else {
            const uint8_t *r = ts_jsx_skip_space(p, end);
            if (r == p)
                return NULL;
            p = r;
        }
    }
    if (p >= end)
        return NULL;
    q = ts_jsx_skip_space(q, end);
    return ts_jsx_ident_char(*q) && q > name && ts_jsx_ident_char(q[-1]) ? NULL : p + 1;
}

/* Entry point from js_parse_postfix_expr: the current token is '<' and JSX
   is enabled, so it starts an element. */
static __exception int ts_parse_jsx(JSParseState *s)
{
    const uint8_t *p = s->token.ptr;

    if (ts_jsx_element(s, &p))
        return -1;
    ts_jsx_resume(s, p);
    return next_token(s);
}

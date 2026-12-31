// The global console and the timers, in C: libc.c includes this file, so it reaches the timers of
// quickjs-libc.c. The output is Bun 1.5.0's. console.Console and util.inspect stay in JavaScript
// (console.js, inspect.js) and load at their first use, with the helpers of host_natives().

#include <ctype.h>

/* ---------- state of one thread's console ---------- */

enum { K_NAME, K_MESSAGE, K_STACK, K_CAUSE, K_CODE, K_ERRORS, K_CONSTRUCTOR, K_PROTOTYPE, K_LENGTH, K_SIZE,
       K_PROTO, K_LOOKUP_GETTER, K_HAS_OWN, K_LINE, K_COLUMN, K_TAG, K_CUSTOM, K_DISPOSE, K_TO_PRIMITIVE,
       K_ITERATOR, K_ASYNC_ITERATOR, K_NEXT, K_DONE, K_VALUE, K_RETURN, K_COUNT };
static const char *const key_names[K_NAME + 15] = { "name", "message", "stack", "cause", "code", "errors", "constructor", "prototype", "length", "size", "__proto__", "__lookupGetter__", "hasOwnProperty", "line", "column" };

typedef struct Label { struct Label *next; char *text; size_t len; double value; } Label;
typedef struct Live { int id; JSValue obj; } Live;
typedef struct Lines { char *file, *text; size_t len; uint32_t *starts, count; } Lines;

typedef struct Host {
    JSContext *ctx;
    JSAtom keys[K_COUNT];
    /* kept at the start: the program may change or delete the prototypes' ones */
    JSValue fn_text, err_text, date_iso, date_time, re_text, sym_describe, bool_value, str_value, map_each, set_each,
            obj_proto, dom_ctor, dom_proto, iter_proto, promise_ctor, json, global;
    JSValue con, trace, natives, inspector, temporals, error_protos;
    int group, paints[3], ids;
    double next_depth;
    char *env_force, *env_no, *env_term, *cwd;
    bool have_force, have_no, have_term, have_temporals;
    Label *counts, *times;
    Live *live; int nlive, clive;
    Lines texts[8]; int ntexts;
    JSClassID classes[3];
} Host;
static _Thread_local Host *host;
/* class ids belong to a runtime: a worker has its own, kept with its console */
#define timeout_class (host->classes[0])
#define immediate_class (host->classes[1])
#define input_class (host->classes[2])

struct Fmt;
static void host_write(int fd, const char *s, size_t n);
static int fmt_value(struct Fmt *f, JSValueConst v, bool quote);

/* ---------- small helpers ---------- */

/* the length of UTF-8 (or WTF-8) text in UTF-16 units, as String.prototype.length counts */
static int64_t u16len(const char *s, size_t n)
{
    int64_t k = 0;
    for (size_t i = 0; i < n; i++) { uint8_t c = s[i]; if ((c & 0xc0) != 0x80) k += c >= 0xf0 ? 2 : 1; }
    return k;
}
static bool above_latin1(const char *s, size_t n) { for (size_t i = 0; i < n; i++) if ((uint8_t)s[i] >= 0xc4) return true; return false; }
static bool all_ascii(const char *s, size_t n) { for (size_t i = 0; i < n; i++) if ((uint8_t)s[i] >= 0x80) return false; return true; }
/* the byte offset of UTF-16 index k */
static size_t u16_to_byte(const char *s, size_t n, int64_t k)
{
    size_t i = 0;
    while (i < n && k > 0) { uint8_t c = s[i]; size_t w = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4; k -= w == 4 ? 2 : 1; i += w; }
    return i > n ? n : i;
}
static bool is_word(uint8_t c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
static bool is_ident(const char *s, size_t n)   /* /^[A-Za-z_$][\w$]*$/ */
{
    if (!n || (s[0] >= '0' && s[0] <= '9')) return false;
    for (size_t i = 0; i < n; i++) if (!is_word(s[i]) && s[i] != '$') return false;
    return true;
}
static bool starts(const char *s, size_t n, const char *p) { size_t k = strlen(p); return n >= k && !memcmp(s, p, k); }
static bool same(const char *s, size_t n, const char *p) { return n == strlen(p) && !memcmp(s, p, n); }
static bool has(const char *s, size_t n, const char *p) { size_t k = strlen(p); for (size_t i = 0; i + k <= n; i++) if (!memcmp(s + i, p, k)) return true; return false; }
static void put(DynBuf *b, const char *s) { dbuf_putstr(b, s); }
static void puts_n(DynBuf *b, const char *s, size_t n) { dbuf_put(b, (const uint8_t *)s, n); }
static void spaces(DynBuf *b, int64_t n) { while (n-- > 0) dbuf_putc(b, ' '); }
static void put_int(DynBuf *b, int64_t v) { dbuf_printf(b, "%" PRId64, v); }

/* String(v) of a number, with -0 as "-0", and n after a bigint */
static int digits(JSContext *ctx, DynBuf *b, JSValueConst v)
{
    size_t n; const char *s;
    if (JS_IsNumber(v)) { double d; JS_ToFloat64(ctx, &d, v); if (d == 0 && signbit(d)) { put(b, "-0"); return 0; } }
    if (!(s = JS_ToCStringLen(ctx, &n, v))) return -1;
    puts_n(b, s, n); JS_FreeCString(ctx, s);
    if (JS_IsBigInt(v)) dbuf_putc(b, 'n');
    return 0;
}
static JSAtom atom_index(JSContext *ctx, int64_t i)
{
    char t[24];
    if (i >= 0 && i <= 0xfffffffe) return JS_NewAtomUInt32(ctx, (uint32_t)i);
    snprintf(t, sizeof t, "%" PRId64, i); return JS_NewAtom(ctx, t);
}
static JSValue call0(JSContext *ctx, JSValueConst fn, JSValueConst self) { return JS_Call(ctx, fn, self, 0, NULL); }
static const char *cstr(JSContext *ctx, JSValueConst v, size_t *n) { return JS_ToCStringLen(ctx, n, v); }
/* the class name, as N.classOf gave it: Proxy for a proxy */
static void class_of(JSContext *ctx, JSValueConst v, char out[48])
{
    JSAtom at; const char *s;
    out[0] = 0;
    if (!JS_IsObject(v)) return;
    if (JS_IsProxy(v)) { strcpy(out, "Proxy"); return; }
    at = JS_GetClassName(JS_GetRuntime(ctx), JS_GetClassID(v));
    if ((s = JS_AtomToCString(ctx, at))) { snprintf(out, 48, "%s", s); JS_FreeCString(ctx, s); }
    JS_FreeAtom(ctx, at);
}
/* null for a revoked proxy, as N.proxyTarget */
static JSValue proxy_target(JSContext *ctx, JSValueConst v, bool handler)
{
    JSValue r = handler ? JS_GetProxyHandler(ctx, v) : JS_GetProxyTarget(ctx, v);
    if (JS_IsException(r)) { JS_FreeValue(ctx, JS_GetException(ctx)); return JS_NULL; }
    return r;
}
static void free_desc(JSContext *ctx, JSPropertyDescriptor *d) { JS_FreeValue(ctx, d->value); JS_FreeValue(ctx, d->getter); JS_FreeValue(ctx, d->setter); }
/* -1: exception; 0: none; 1: d holds the descriptor, an accessor when getter or setter is not undefined */
static int own_desc(JSContext *ctx, JSValueConst o, JSAtom k, JSPropertyDescriptor *d)
{
    int r = JS_GetOwnProperty(ctx, d, o, k);
    if (r > 0 && !(d->flags & JS_PROP_GETSET)) { d->getter = JS_UNDEFINED; d->setter = JS_UNDEFINED; }
    return r;
}
static bool is_accessor(JSPropertyDescriptor *d) { return (d->flags & JS_PROP_GETSET) != 0; }
static bool is_root(JSContext *ctx, JSValueConst p)   /* Object.prototype, from this context or another */
{
    JSValue q; JSPropertyDescriptor d; int r; bool ok;
    if (JS_VALUE_GET_PTR(p) == JS_VALUE_GET_PTR(host->obj_proto) && JS_IsObject(p)) return true;
    q = JS_GetPrototype(ctx, p);
    if (JS_IsException(q)) { JS_FreeValue(ctx, JS_GetException(ctx)); return false; }
    ok = JS_IsNull(q); JS_FreeValue(ctx, q);
    if (!ok) return false;
    r = own_desc(ctx, p, host->keys[K_LOOKUP_GETTER], &d);
    if (r < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); return false; }
    ok = r > 0 && !is_accessor(&d) && JS_IsFunction(ctx, d.value); if (r > 0) free_desc(ctx, &d);
    if (!ok) return false;
    r = own_desc(ctx, p, host->keys[K_HAS_OWN], &d);
    if (r < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); return false; }
    if (r > 0) free_desc(ctx, &d);
    return r > 0;
}
static bool same_obj(JSValueConst a, JSValueConst b) { return JS_IsObject(a) && JS_IsObject(b) && JS_VALUE_GET_PTR(a) == JS_VALUE_GET_PTR(b); }
static bool is_typed(const char *k)   /* /^(?:(?:Big)?(?:Int|Uint)\d+|Uint8Clamped|Float\d+)Array$/ */
{
    size_t n = strlen(k); const char *p = k;
    if (n < 6 || strcmp(k + n - 5, "Array")) return false;
    n -= 5;
    if (n == 12 && !memcmp(k, "Uint8Clamped", 12)) return true;
    if (!strncmp(p, "Float", 5)) p += 5;
    else { if (!strncmp(p, "Big", 3)) p += 3; if (!strncmp(p, "Uint", 4)) p += 4; else if (!strncmp(p, "Int", 3)) p += 3; else return false; }
    if (p == k + n || !(*p >= '0' && *p <= '9')) return false;
    while (p < k + n) { if (!(*p >= '0' && *p <= '9')) return false; p++; }
    return true;
}
static bool is_rest(const char *k) { return !strcmp(k, "Map Iterator") || !strcmp(k, "Set Iterator"); }

/* Bun writes \u001B in 8-bit strings and \u001b in 16-bit ones */
static int quote_text(JSContext *ctx, DynBuf *b, JSValueConst v)
{
    JSValue q = JS_JSONStringify(ctx, v, JS_UNDEFINED, JS_UNDEFINED); size_t n, vn; const char *s, *t; bool upper;
    if (JS_IsException(q)) return -1;
    if (!(s = cstr(ctx, q, &n))) { JS_FreeValue(ctx, q); return -1; }
    upper = false;
    if (has(s, n, "\\u00")) { if (!(t = cstr(ctx, v, &vn))) { JS_FreeCString(ctx, s); JS_FreeValue(ctx, q); return -1; } upper = !above_latin1(t, vn); JS_FreeCString(ctx, t); }
    for (size_t i = 0; i < n; i++) {
        if (upper && s[i] == '\\' && i + 1 < n) {
            if (i + 5 < n && s[i + 1] == 'u' && s[i + 2] == '0' && s[i + 3] == '0') { put(b, "\\u00"); dbuf_putc(b, toupper((uint8_t)s[i + 4])); dbuf_putc(b, toupper((uint8_t)s[i + 5])); i += 5; continue; }
            dbuf_putc(b, s[i]); dbuf_putc(b, s[++i]); continue;
        }
        dbuf_putc(b, s[i]);
    }
    JS_FreeCString(ctx, s); JS_FreeValue(ctx, q);
    return 0;
}
/* Symbol(description) */
static int sym_text(JSContext *ctx, DynBuf *b, JSValueConst s)
{
    JSValue d = call0(ctx, host->sym_describe, s); size_t n; const char *t;
    if (JS_IsException(d)) return -1;
    put(b, "Symbol(");
    if (!JS_IsUndefined(d)) { if (!(t = cstr(ctx, d, &n))) { JS_FreeValue(ctx, d); return -1; } puts_n(b, t, n); JS_FreeCString(ctx, t); }
    dbuf_putc(b, ')'); JS_FreeValue(ctx, d);
    return 0;
}
/* String(v) into b; -1 on an exception */
static int text_of(JSContext *ctx, DynBuf *b, JSValueConst v)
{
    size_t n; const char *s;
    if (JS_IsSymbol(v)) return sym_text(ctx, b, v);
    if (!(s = cstr(ctx, v, &n))) return -1;
    puts_n(b, s, n); JS_FreeCString(ctx, s); return 0;
}
/* the property key as text: a symbol as Symbol(...) */
static int key_text(JSContext *ctx, DynBuf *b, JSAtom k, bool *symbol)
{
    JSValue v = JS_AtomToValue(ctx, k); int r;
    *symbol = JS_IsSymbol(v);
    r = text_of(ctx, b, v); JS_FreeValue(ctx, v); return r;
}

/* ---------- the formatter ---------- */

typedef struct Fmt {
    JSContext *ctx;
    DynBuf out;
    int64_t est;
    int indent, depth;
    double max;
    bool single, colors, hot;
    JSValue *seen; int nseen, cseen;
} Fmt;

static void fmt_init(Fmt *f, JSContext *ctx, bool single)
{
    memset(f, 0, sizeof *f); f->ctx = ctx; dbuf_init(&f->out); f->single = single; f->indent = host->group;
    f->max = host->next_depth; host->next_depth = 2;
}
static void fmt_free(Fmt *f) { dbuf_free(&f->out); free(f->seen); }
static void add(Fmt *f, const char *s, size_t n, int64_t est) { puts_n(&f->out, s, n); f->est += est; }
static void adds(Fmt *f, const char *s) { size_t n = strlen(s); add(f, s, n, u16len(s, n)); }
static void ink(Fmt *f, int code, const char *s, size_t n, int64_t est)   /* the colors of Bun.inspect; the count does not change */
{
    if (f->colors) dbuf_printf(&f->out, "\x1b[0m\x1b[%dm", code);
    puts_n(&f->out, s, n); if (f->colors) put(&f->out, "\x1b[0m"); f->est += est;
}
static void inks(Fmt *f, int code, const char *s) { size_t n = strlen(s); ink(f, code, s, n, u16len(s, n)); }
static void mark(Fmt *f, int code, const char *s, size_t n, int64_t est)   /* without the leading \x1b[0m */
{
    if (f->colors) dbuf_printf(&f->out, "\x1b[%dm", code);
    puts_n(&f->out, s, n); if (f->colors) put(&f->out, "\x1b[0m"); f->est += est;
}
static void comma(Fmt *f) { put(&f->out, f->colors ? "\x1b[0m\x1b[2m,\x1b[0m" : ","); }
static void key(Fmt *f, const char *s, size_t n)
{
    if (f->colors) { put(&f->out, "\x1b[0m"); puts_n(&f->out, s, n); put(&f->out, "\x1b[2m:\x1b[0m "); } else { puts_n(&f->out, s, n); put(&f->out, ": "); }
    f->est += u16len(s, n) + 2;
}
static void line(Fmt *f) { dbuf_putc(&f->out, '\n'); spaces(&f->out, 2 * f->indent); f->est = f->indent * 2; }
static bool seen(Fmt *f, JSValueConst o) { for (int i = 0; i < f->nseen; i++) if (same_obj(f->seen[i], o)) return true; return false; }
static int push_seen(Fmt *f, JSValueConst o)
{
    if (f->nseen == f->cseen) { int c = f->cseen ? 2 * f->cseen : 8; JSValue *s = realloc(f->seen, c * sizeof *s); if (!s) return -1; f->seen = s; f->cseen = c; }
    f->seen[f->nseen++] = o; return 0;
}

/* the name the function or class has in the source; the "name" property only for native ones */
static int name_of(JSContext *ctx, DynBuf *b, JSValueConst fn)
{
    JSValue text = call0(ctx, host->fn_text, fn), own; size_t n; const char *s; JSPropertyDescriptor d; int r; char k[48];
    if (JS_IsException(text)) return -1;
    if (!(s = cstr(ctx, text, &n))) { JS_FreeValue(ctx, text); return -1; }
    if (has(s, n, "[native code]")) {
        r = own_desc(ctx, fn, host->keys[K_NAME], &d);
        if (r < 0) goto fail;
        if (r > 0) {
            bool ok = !is_accessor(&d) && JS_IsString(d.value);
            if (ok) r = text_of(ctx, b, d.value);
            free_desc(ctx, &d);
            if (ok) { JS_FreeCString(ctx, s); JS_FreeValue(ctx, text); return r; }
        }
    }
    own = JS_GetSourceFunctionName(ctx, fn);
    if (JS_IsException(own)) goto fail;
    if (!JS_IsUndefined(own)) { r = text_of(ctx, b, own); JS_FreeValue(ctx, own); JS_FreeCString(ctx, s); JS_FreeValue(ctx, text); return r; }
    class_of(ctx, fn, k);
    if (strcmp(k, "Proxy") && starts(s, n, "class")) {   /* /^class\s+(?!extends\b)([^\s{<(\/]+)/ */
        size_t i = 5, j;
        if (i < n && isspace((uint8_t)s[i])) {
            while (i < n && isspace((uint8_t)s[i])) i++;
            if (!(starts(s + i, n - i, "extends") && (i + 7 == n || !is_word(s[i + 7])))) {
                for (j = i; j < n && !isspace((uint8_t)s[j]) && !strchr("{<(/", s[j]); j++);
                if (j > i) puts_n(b, s + i, j - i);
            }
        }
    }
    JS_FreeCString(ctx, s); JS_FreeValue(ctx, text); return 0;
fail:
    JS_FreeCString(ctx, s); JS_FreeValue(ctx, text); return -1;
}
/* the constructors of the language and the web print as classes; only Promise prints as a function, as in Bun */
static int native_class(JSContext *ctx, JSValueConst fn)
{
    JSPropertyDescriptor d, c; int r, ok = 0; JSValue text; size_t n; const char *s;
    if (same_obj(fn, host->promise_ctor)) return 0;
    if ((r = own_desc(ctx, fn, host->keys[K_PROTOTYPE], &d)) <= 0) return r;
    if (!(d.flags & JS_PROP_WRITABLE) || is_accessor(&d)) {
        if (JS_IsObject(d.value)) {
            r = own_desc(ctx, d.value, host->keys[K_CONSTRUCTOR], &c);
            if (r < 0) { free_desc(ctx, &d); return -1; }
            if (r > 0) { ok = !is_accessor(&c) && same_obj(c.value, fn); free_desc(ctx, &c); }
        }
    }
    free_desc(ctx, &d);
    if (!ok) return 0;
    text = call0(ctx, host->fn_text, fn);
    if (JS_IsException(text)) return -1;
    if (!(s = cstr(ctx, text, &n))) { JS_FreeValue(ctx, text); return -1; }
    ok = has(s, n, "[native code]"); JS_FreeCString(ctx, s); JS_FreeValue(ctx, text);
    return ok;
}
static int fn_text(Fmt *f, DynBuf *b, JSValueConst fn)
{
    JSContext *ctx = f->ctx; char kind[48]; DynBuf name; JSValue text, sup; size_t n; const char *s; int r = -1, cls;
    class_of(ctx, fn, kind);
    if (!strcmp(kind, "Proxy")) {
        JSValue t = proxy_target(ctx, fn, false);
        if (JS_IsNull(t)) { put(b, "<Revoked Proxy>"); return 0; }
        if (JS_IsFunction(ctx, t)) r = fn_text(f, b, t); else { put(b, "[Function]"); r = 0; }
        JS_FreeValue(ctx, t); return r;
    }
    dbuf_init(&name);
    if (name_of(ctx, &name, fn)) goto done;
    { size_t skip = 0; while (starts((char *)name.buf + skip, name.size - skip, "bound ")) skip += 6; if (skip) { memmove(name.buf, name.buf + skip, name.size - skip); name.size -= skip; } }
    text = call0(ctx, host->fn_text, fn);
    if (JS_IsException(text)) goto done;
    if (!(s = cstr(ctx, text, &n))) { JS_FreeValue(ctx, text); goto done; }
    cls = starts(s, n, "class"); JS_FreeCString(ctx, s); JS_FreeValue(ctx, text);
    if (!cls && (cls = native_class(ctx, fn)) < 0) goto done;
    if (cls) {
        DynBuf sn; dbuf_init(&sn);
        sup = JS_GetPrototype(ctx, fn);
        if (JS_IsException(sup)) { dbuf_free(&sn); goto done; }
        if (JS_IsFunction(ctx, sup) && name_of(ctx, &sn, sup)) { JS_FreeValue(ctx, sup); dbuf_free(&sn); goto done; }
        JS_FreeValue(ctx, sup);
        put(b, "[class ");
        if (name.size) puts_n(b, (char *)name.buf, name.size); else put(b, "(anonymous)");
        if (sn.size) { put(b, " extends "); puts_n(b, (char *)sn.buf, sn.size); }
        dbuf_putc(b, ']'); dbuf_free(&sn); r = 0; goto done;
    }
    {
        const char *k = !strcmp(kind, "AsyncFunction") || !strcmp(kind, "GeneratorFunction") || !strcmp(kind, "AsyncGeneratorFunction") ? kind : "Function";
        dbuf_printf(b, "[%s", k);
        if (name.size) { put(b, ": "); puts_n(b, (char *)name.buf, name.size); }
        dbuf_putc(b, ']'); r = 0;
    }
done:
    dbuf_free(&name); return r;
}
static int ctor_name(JSContext *ctx, DynBuf *b, JSValueConst o)
{
    JSValue p = JS_DupValue(ctx, o), q; JSPropertyDescriptor d; int r;
    while (JS_IsObject(p) && !is_root(ctx, p)) {
        r = own_desc(ctx, p, host->keys[K_CONSTRUCTOR], &d);
        if (r < 0) { JS_FreeValue(ctx, p); return -1; }
        if (r > 0) {
            if (!is_accessor(&d) && JS_IsFunction(ctx, d.value)) { r = name_of(ctx, b, d.value); free_desc(ctx, &d); JS_FreeValue(ctx, p); return r; }
            free_desc(ctx, &d);
        }
        q = JS_GetPrototype(ctx, p); JS_FreeValue(ctx, p);
        if (JS_IsException(q)) return -1;
        p = q;
    }
    JS_FreeValue(ctx, p); return 0;
}
/* Symbol.toStringTag only as a value: a getter does not count, as in Bun, but on %IteratorPrototype% */
static int tag_of(JSContext *ctx, DynBuf *b, JSValueConst o)
{
    JSValue p = JS_DupValue(ctx, o), q, t = JS_UNDEFINED; JSPropertyDescriptor d; int r; size_t n; const char *s;
    while (JS_IsObject(p)) {
        r = own_desc(ctx, p, host->keys[K_TAG], &d);
        if (r < 0) { JS_FreeValue(ctx, p); return -1; }
        if (r > 0) {
            if (is_accessor(&d)) { if (same_obj(p, host->iter_proto)) t = JS_GetProperty(ctx, o, host->keys[K_TAG]); }
            else t = JS_DupValue(ctx, d.value);
            free_desc(ctx, &d); JS_FreeValue(ctx, p);
            if (JS_IsException(t)) return -1;
            if (JS_IsString(t)) { if (!(s = cstr(ctx, t, &n))) { JS_FreeValue(ctx, t); return -1; } puts_n(b, s, n); JS_FreeCString(ctx, s); }
            JS_FreeValue(ctx, t); return 0;
        }
        q = JS_GetPrototype(ctx, p); JS_FreeValue(ctx, p);
        if (JS_IsException(q)) return -1;
        p = q;
    }
    JS_FreeValue(ctx, p); return 0;
}
/* an instance of Intl.X, whose getters show their values */
static int is_intl(JSContext *ctx, JSValueConst o)
{
    DynBuf t; JSValue intl, c; int r = 0;
    if (!JS_IsObject(o)) return 0;
    dbuf_init(&t);
    if (tag_of(ctx, &t, o)) { dbuf_free(&t); return -1; }
    if (t.size > 5 && !memcmp(t.buf, "Intl.", 5)) {
        intl = JS_GetPropertyStr(ctx, host->global, "Intl");
        if (JS_IsException(intl)) { dbuf_free(&t); return -1; }
        if (JS_IsObject(intl)) {
            JSAtom a = JS_NewAtomLen(ctx, (char *)t.buf + 5, t.size - 5);
            c = JS_GetProperty(ctx, intl, a); JS_FreeAtom(ctx, a);
            if (JS_IsException(c)) r = -1;
            else if (JS_IsFunction(ctx, c)) r = JS_IsInstanceOf(ctx, o, c);
            JS_FreeValue(ctx, c);
        }
        JS_FreeValue(ctx, intl);
    }
    dbuf_free(&t); return r;
}
/* the prototypes of Temporal's classes, whose getters show their values; read at the first need, since the engine makes Temporal at its first use */
static int is_temporal(JSContext *ctx, JSValueConst o)
{
    uint32_t n, i; JSValue t;
    if (!host->have_temporals) {
        JSValue list = JS_NewArray(ctx), ns = JS_GetPropertyStr(ctx, host->global, "Temporal"); JSPropertyEnum *tab; uint32_t len, k = 0;
        if (JS_IsException(ns)) { JS_FreeValue(ctx, list); return -1; }
        if (JS_IsObject(ns) && !JS_GetOwnPropertyNames(ctx, &tab, &len, ns, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK)) {
            for (i = 0; i < len; i++) {
                JSPropertyDescriptor d; int r = own_desc(ctx, ns, tab[i].atom, &d);
                if (r > 0) {
                    if (!is_accessor(&d) && JS_IsObject(d.value)) {
                        JSValue p = JS_GetProperty(ctx, d.value, host->keys[K_PROTOTYPE]);
                        if (JS_IsObject(p)) JS_SetPropertyUint32(ctx, list, k++, p); else JS_FreeValue(ctx, p);
                    }
                    free_desc(ctx, &d);
                }
                if (JS_HasException(ctx)) JS_FreeValue(ctx, JS_GetException(ctx));
            }
            JS_FreePropertyEnum(ctx, tab, len);
        }
        if (JS_HasException(ctx)) JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, ns); host->temporals = list; host->have_temporals = true;
    }
    {
        int64_t len; JS_GetLength(ctx, host->temporals, &len); n = len;
        for (i = 0; i < n; i++) { t = JS_GetPropertyUint32(ctx, host->temporals, i); bool hit = same_obj(t, o); JS_FreeValue(ctx, t); if (hit) return 1; }
    }
    return 0;
}

static int fmt_field(Fmt *f, JSValueConst v)   /* Bun paints a string that is a property value twice */
{
    bool twice = f->colors && JS_IsString(v); int r;
    if (twice) put(&f->out, "\x1b[0m\x1b[32m");
    r = fmt_value(f, v, true);
    if (twice) put(&f->out, "\x1b[0m");
    return r;
}
static int fmt_prop(Fmt *f, JSValueConst o, JSAtom k, JSValueConst self)
{
    JSContext *ctx = f->ctx; JSPropertyDescriptor d; int r = own_desc(ctx, o, k, &d), t;
    if (r < 0) return -1;
    if (!r) return fmt_value(f, JS_UNDEFINED, true);
    if (!JS_IsUndefined(self) && !JS_IsUndefined(d.getter)) {
        if ((t = is_temporal(ctx, o)) < 0) goto fail;
        if (t) { JSValue v = JS_GetProperty(ctx, self, k); if (JS_IsException(v)) { JS_FreeValue(ctx, JS_GetException(ctx)); v = JS_UNDEFINED; } r = fmt_value(f, v, true); JS_FreeValue(ctx, v); free_desc(ctx, &d); return r; }
        if ((t = is_intl(ctx, self)) < 0) goto fail;
        if (t) { JSValue v = JS_GetProperty(ctx, self, k); if (JS_IsException(v)) goto fail; r = fmt_value(f, v, true); JS_FreeValue(ctx, v); free_desc(ctx, &d); return r; }
    }
    if (is_accessor(&d)) {
        bool g = !JS_IsUndefined(d.getter), s = !JS_IsUndefined(d.setter);
        const char *m = g ? s ? "[Getter/Setter]" : "[Getter]" : "[Setter]"; mark(f, 36, m, strlen(m), strlen(m)); r = 0;
    } else r = fmt_field(f, d.value);
    free_desc(ctx, &d); return r;
fail:
    free_desc(ctx, &d); return -1;
}

static int fmt_fn(Fmt *f, JSValueConst v)
{
    DynBuf b; int64_t cost = 0; dbuf_init(&b);
    if (fn_text(f, &b, v)) { dbuf_free(&b); return -1; }
    if (b.size > 8 && starts((char *)b.buf, b.size, "[class ") && b.buf[b.size - 1] == ']') {   /* the costs were measured in Bun */
        const char *in = (char *)b.buf + 7; size_t n = b.size - 8, i, c1 = n, c2 = 0;
        for (i = 0; i + 9 <= n; i++) if (!memcmp(in + i, " extends ", 9)) { c1 = i; c2 = n - i - 9; break; }
        if (!(c1 == 11 && !memcmp(in, "(anonymous)", 11))) cost = u16len(in, c1) + (c2 ? u16len(in + c1 + 9, c2) : 0);
    }
    mark(f, 36, (char *)b.buf, b.size, cost); dbuf_free(&b); return 0;
}

static int fmt_bytes(Fmt *f, const char *name, JSValueConst a)
{
    JSContext *ctx = f->ctx; int64_t len, n, i; DynBuf *b = &f->out;
    if (JS_GetLength(ctx, a, &len)) return -1;
    dbuf_printf(b, "%s(%" PRId64 ") [", name, len);
    if (len) {
        n = len < 513 ? len : 513;
        for (i = 0; i < n; i++) {
            JSValue v = JS_GetPropertyInt64(ctx, a, i);
            if (JS_IsException(v)) return -1;
            put(b, i ? f->colors ? "\x1b[2m,\x1b[0m " : ", " : " ");
            if (f->colors) put(b, "\x1b[0m\x1b[33m");
            if (digits(ctx, b, v)) { JS_FreeValue(ctx, v); return -1; }
            if (f->colors) { put(b, "\x1b[0m"); if (i < len - 1) put(b, "\x1b[0m"); }
            JS_FreeValue(ctx, v);
        }
        if (n < len) dbuf_printf(b, ", ... %" PRId64 " more", len - n);
        dbuf_putc(b, ' ');
    }
    dbuf_putc(b, ']'); f->est += len ? 2 : 0;
    return 0;
}

/* the keys of a list that are not its items */
static int extra_keys(JSContext *ctx, JSValueConst a, JSPropertyEnum **ptab, uint32_t *plen, uint32_t *pn)
{
    JSPropertyEnum *tab; uint32_t len, i, k = 0;
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, a, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK)) return -1;
    for (i = 0; i < len; i++) {
        JSAtom at = tab[i].atom; JSValue kv = JS_AtomToValue(ctx, at); bool keep;
        if (JS_IsSymbol(kv)) keep = true;
        else { uint32_t idx; size_t n; const char *s = cstr(ctx, kv, &n); keep = s && !same(s, n, "length");
               if (keep && n && n <= 10 && s[0] >= '0' && s[0] <= '9' && (n == 1 || s[0] != '0')) { char *e; unsigned long long x = strtoull(s, &e, 10); idx = (uint32_t)x; keep = !(e == s + n && x <= 0xffffffffULL && (unsigned long long)idx == x); }
               if (s) JS_FreeCString(ctx, s); }
        JS_FreeValue(ctx, kv);
        if (keep) {
            JSPropertyDescriptor d; int r = own_desc(ctx, a, at, &d);
            if (r < 0) { JS_FreePropertyEnum(ctx, tab, len); return -1; }
            keep = r > 0 && (d.flags & JS_PROP_ENUMERABLE); if (r > 0) free_desc(ctx, &d);
        }
        if (keep) { JSAtom t = tab[k].atom; tab[k].atom = at; tab[i].atom = t; k++; }
    }
    *ptab = tab; *plen = len; *pn = k; return 0;
}
static void sep(Fmt *f, bool *broke)
{
    comma(f); f->est++;
    if (!f->single && f->est > 80) { *broke = true; line(f); } else add(f, " ", 1, 1);
}
static int fmt_array(Fmt *f, JSValueConst a)
{
    JSContext *ctx = f->ctx; JSValue lv = JS_GetProperty(ctx, a, host->keys[K_LENGTH]), first = JS_UNDEFINED; double len; JSPropertyEnum *tab; uint32_t tlen, nx, j;
    bool big = false, broke = false; int64_t n = 0, i; int r;
    if (JS_IsException(lv) || JS_ToFloat64(ctx, &len, lv)) { JS_FreeValue(ctx, lv); return -1; }
    JS_FreeValue(ctx, lv);
    if (extra_keys(ctx, a, &tab, &tlen, &nx)) return -1;
    if (!(len > 0) && !nx) { JS_FreePropertyEnum(ctx, tab, tlen); adds(f, "[]"); return 0; }
    f->indent++; f->est += 2;
    { JSAtom a0 = atom_index(ctx, 0); r = JS_HasProperty(ctx, a, a0); JS_FreeAtom(ctx, a0); }
    if (r < 0) goto fail;
    if (r && JS_IsException(first = JS_GetPropertyUint32(ctx, a, 0))) goto fail;
    if (JS_IsObject(first) && !JS_IsFunction(ctx, first)) { char k[48]; class_of(ctx, first, k); big = strcmp(k, "RegExp") && strcmp(k, "String") && strcmp(k, "Number") && strcmp(k, "Boolean"); }
    else big = JS_IsFunction(ctx, first);
    JS_FreeValue(ctx, first);
    if (!f->single && (big || len > 10 || f->est > 80)) { broke = true; dbuf_putc(&f->out, '['); line(f); if (len > 10) f->est++; } else add(f, "[ ", 2, 2);
    for (i = 0; i < len; i++) {
        JSAtom ai;
        if (n >= 100) { dbuf_putc(&f->out, ','); line(f); { char t[64]; snprintf(t, sizeof t, "... %.17g more items", len - i); adds(f, t); } broke = true; break; }
        if (n) sep(f, &broke);
        ai = atom_index(ctx, i);
        r = JS_HasProperty(ctx, a, ai); JS_FreeAtom(ctx, ai);
        if (r < 0) goto fail;
        if (!r) {
            int64_t k = i; char t[64];
            for (;;) { if (++k >= len) break; ai = atom_index(ctx, k); r = JS_HasProperty(ctx, a, ai); JS_FreeAtom(ctx, ai); if (r < 0) goto fail; if (r) break; }
            if (k - i == 1) inks(f, 2, "empty item"); else { snprintf(t, sizeof t, "%" PRId64 " x empty items", k - i); inks(f, 2, t); }
            i = k - 1;
        } else {
            JSValue v = JS_GetPropertyInt64(ctx, a, i);
            if (JS_IsException(v) || fmt_value(f, v, true)) { JS_FreeValue(ctx, v); goto fail; }
            if (f->colors && JS_IsString(v)) put(&f->out, "\x1b[0m");
            JS_FreeValue(ctx, v);
        }
        n++;
    }
    for (j = 0; j < nx; j++) {
        DynBuf s; bool symbol; dbuf_init(&s);
        if (n++) sep(f, &broke);
        if (key_text(ctx, &s, tab[j].atom, &symbol)) { dbuf_free(&s); goto fail; }
        if (symbol) { dbuf_putc(&f->out, '['); puts_n(&f->out, (char *)s.buf, s.size); dbuf_putc(&f->out, ']'); f->est += u16len((char *)s.buf, s.size) + 2 + 1; put(&f->out, ": "); }
        else {
            if (is_ident((char *)s.buf, s.size)) puts_n(&f->out, (char *)s.buf, s.size);
            else { JSValue kv = JS_AtomToValue(ctx, tab[j].atom); r = quote_text(ctx, &f->out, kv); JS_FreeValue(ctx, kv); if (r) { dbuf_free(&s); goto fail; } }
            put(&f->out, ": "); f->est += u16len((char *)s.buf, s.size) + 1;
        }
        dbuf_free(&s);
        if (fmt_prop(f, a, tab[j].atom, JS_UNDEFINED)) goto fail;
    }
    JS_FreePropertyEnum(ctx, tab, tlen);
    f->indent--;
    if (broke) { line(f); dbuf_putc(&f->out, ']'); f->est = 1; } else { add(f, " ]", 2, 2); if (f->est > 80) f->est = 0; }
    return 0;
fail:
    JS_FreePropertyEnum(ctx, tab, tlen); return -1;
}

typedef struct { Fmt *f; bool map; int i; } Each;
static JSValue each_item(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv, int magic, JSValueConst *data)
{
    double p; Each *e; Fmt *f;
    JS_ToFloat64(ctx, &p, data[0]); e = (Each *)(uintptr_t)p; f = e->f;
    if (f->single) { if (e->i++) { comma(f); f->est++; } add(f, " ", 1, 1); } else { int64_t s = f->est; line(f); f->est = s; }
    if (e->map) { if (fmt_value(f, argv[1], true)) return JS_EXCEPTION; add(f, ": ", 2, 0); }
    if (fmt_value(f, argv[0], true)) return JS_EXCEPTION;
    if (!f->single) { comma(f); f->est++; }
    return JS_UNDEFINED;
}
static int fmt_collection(Fmt *f, JSValueConst o, bool map)
{
    JSContext *ctx = f->ctx; JSValue size = JS_GetProperty(ctx, o, host->keys[K_SIZE]), fn, r; int64_t start; Each e = { f, map, 0 }; JSValue data;
    if (JS_IsException(size)) return -1;
    if (!JS_ToBool(ctx, size)) { JS_FreeValue(ctx, size); adds(f, map ? "Map {}" : "Set {}"); f->est -= 6; return 0; }
    start = f->est;
    { DynBuf h; dbuf_init(&h); put(&h, map ? "Map(" : "Set("); if (text_of(ctx, &h, size)) { dbuf_free(&h); JS_FreeValue(ctx, size); return -1; } put(&h, ") {"); add(f, (char *)h.buf, h.size, u16len((char *)h.buf, h.size)); dbuf_free(&h); }
    JS_FreeValue(ctx, size);
    f->indent++; if (!f->single) f->est = start;   /* here a line break does not reset the count */
    data = JS_NewFloat64(ctx, (double)(uintptr_t)&e);
    fn = JS_NewCFunctionData(ctx, each_item, 3, 0, 1, &data);
    if (JS_IsException(fn)) return -1;
    r = JS_Call(ctx, map ? host->map_each : host->set_each, o, 1, (JSValueConst *)&fn); JS_FreeValue(ctx, fn);
    if (JS_IsException(r)) return -1;
    JS_FreeValue(ctx, r);
    f->indent--;
    if (f->single) adds(f, " }"); else { int64_t e2 = f->est; line(f); dbuf_putc(&f->out, '}'); f->est = e2; }
    return 0;
}
static int fmt_rest(Fmt *f, const char *kind, JSValueConst o)   /* what is left in a Map or Set iterator: only looks, it does not consume */
{
    JSContext *ctx = f->ctx; JSValue items = JS_PreviewMapIterator(ctx, o, false); int64_t n, i;
    if (JS_IsException(items) || JS_GetLength(ctx, items, &n)) { JS_FreeValue(ctx, items); return -1; }
    for (const char *p = kind; *p; p++) if (*p != ' ') dbuf_putc(&f->out, *p);
    put(&f->out, " { ");
    if (!n) { spaces(&f->out, 2 * f->indent); dbuf_putc(&f->out, '}'); JS_FreeValue(ctx, items); return 0; }
    f->indent++;
    for (i = 0; i < n; i++) {
        JSValue v = JS_GetPropertyInt64(ctx, items, i);
        line(f);
        if (JS_IsException(v) || fmt_value(f, v, true)) { JS_FreeValue(ctx, v); JS_FreeValue(ctx, items); return -1; }
        JS_FreeValue(ctx, v); dbuf_putc(&f->out, ',');
    }
    f->indent--; line(f); dbuf_putc(&f->out, '}'); JS_FreeValue(ctx, items);
    return 0;
}

typedef struct { JSValue p; JSAtom k; bool code; } Item;
static int fmt_plain(Fmt *f, JSValueConst o, const char *kind)
{
    JSContext *ctx = f->ctx; JSValue proto = JS_GetPrototype(ctx, o), p, q; DynBuf name, tag; bool bare, ns = false, nullp;
    Item *items = NULL; int nitems = 0, citems = 0, shown, i, r = -1, depth;
    JSAtom *used = NULL; int nused = 0, cused = 0;
    if (JS_IsException(proto)) return -1;
    nullp = JS_IsNull(proto);
    dbuf_init(&name); dbuf_init(&tag);
    if (tag_of(ctx, &tag, o)) goto done;
    if (nullp) {
        if (same((char *)tag.buf, tag.size, "Module") || same((char *)tag.buf, tag.size, "ImportMeta")) puts_n(&name, (char *)tag.buf, tag.size);
        else put(&name, "[Object: null prototype]");
        if (tag.size && name.buf[0] == '[') { name.size = 0; puts_n(&name, (char *)tag.buf, tag.size); }
    } else if (ctor_name(ctx, &name, o)) goto done;
    if (!nullp && tag.size && (!name.size || same((char *)name.buf, name.size, "Object") || same((char *)name.buf, name.size, "Iterator"))) { name.size = 0; puts_n(&name, (char *)tag.buf, tag.size); }
    bare = !strcmp(kind, "Generator") || !strcmp(kind, "AsyncGenerator") || !strcmp(kind, "String Iterator");
    if (same((char *)name.buf, name.size, "Object") || bare) name.size = 0;
    if ((r = is_intl(ctx, o)) < 0) goto done;
    if (r) { name.size = 0; puts_n(&name, (char *)tag.buf + 5, tag.size - 5); }
    else if (starts((char *)name.buf, name.size, "Temporal.")) { DynBuf c; dbuf_init(&c); if (ctor_name(ctx, &c, o)) { dbuf_free(&c); r = -1; goto done; } if (c.size) { name.size = 0; puts_n(&name, (char *)c.buf, c.size); } dbuf_free(&c); }
    r = -1;
    if (same((char *)tag.buf, tag.size, "Module")) { int e = JS_IsExtensible(ctx, o); if (e < 0) goto done; ns = !e; }
    p = JS_DupValue(ctx, o);
    for (depth = 0; JS_IsObject(p) && !is_root(ctx, p) && depth < 5 && !bare && !(depth && ns); depth++) {
        JSPropertyEnum *tab; uint32_t len, k;
        if (JS_GetOwnPropertyNames(ctx, &tab, &len, p, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK)) { JS_FreeValue(ctx, p); goto done; }
        for (k = 0; k < len; k++) {
            JSAtom at = tab[k].atom; JSPropertyDescriptor d; int g, u; bool skip = false;
            for (u = 0; u < nused; u++) if (used[u] == at) { skip = true; break; }
            if (skip || at == host->keys[K_CONSTRUCTOR] || (at == host->keys[K_PROTO] && !same_obj(p, o))) continue;
            if (at == host->keys[K_STACK]) { int dom = JS_IsInstanceOf(ctx, o, host->dom_ctor); if (dom < 0) { JS_FreePropertyEnum(ctx, tab, len); JS_FreeValue(ctx, p); goto done; } if (dom) continue; }
            g = own_desc(ctx, p, at, &d);
            if (g < 0) { if (!ns) { JS_FreePropertyEnum(ctx, tab, len); JS_FreeValue(ctx, p); goto done; } JS_FreeValue(ctx, JS_GetException(ctx)); continue; }   /* in a module cycle, what is not initialized yet is left out */
            if (!g) continue;
            skip = (same_obj(p, o) || at == host->keys[K_TAG]) && !(d.flags & JS_PROP_ENUMERABLE);
            free_desc(ctx, &d);
            if (skip) continue;
            if (nused == cused) { cused = cused ? 2 * cused : 16; used = realloc(used, cused * sizeof *used); }
            used[nused++] = JS_DupAtom(ctx, at);
            if (nitems == citems) { citems = citems ? 2 * citems : 16; items = realloc(items, citems * sizeof *items); }
            items[nitems].p = JS_DupValue(ctx, p); items[nitems].k = JS_DupAtom(ctx, at); items[nitems].code = false; nitems++;
        }
        JS_FreePropertyEnum(ctx, tab, len);
        q = JS_GetPrototype(ctx, p); JS_FreeValue(ctx, p);
        if (JS_IsException(q)) goto done;
        p = q;
    }
    JS_FreeValue(ctx, p);
    if (same_obj(proto, host->dom_proto)) {   /* in Bun's order: code first */
        JSAtom code = host->keys[K_CODE]; Item *s = malloc((nitems ? nitems : 1) * sizeof *s); int k = 0;
        for (i = 0; i < nitems; i++) if (items[i].k == code) s[k++] = items[i];
        for (i = 0; i < nitems; i++) if (items[i].k != code) s[k++] = items[i];
        memcpy(items, s, nitems * sizeof *s); free(s);
    }
    /* Symbol.toStringTag of the object itself is left out unless it is a getter */
    shown = 0;
    for (i = 0; i < nitems; i++) {
        bool keep = items[i].k != host->keys[K_TAG] || !same_obj(items[i].p, o);
        if (!keep) { JSPropertyDescriptor d; int g = own_desc(ctx, items[i].p, items[i].k, &d); if (g < 0) goto done; if (g > 0) { keep = !JS_IsUndefined(d.getter); free_desc(ctx, &d); } }
        items[i].code = keep; shown += keep;
    }
    if (!shown) for (i = 0; i < nitems; i++) { items[i].code = true; shown++; }
    if (name.size) { puts_n(&f->out, (char *)name.buf, name.size); dbuf_putc(&f->out, ' '); }
    if (!shown) { put(&f->out, "{}"); r = 0; goto done; }
    put(&f->out, "{"); f->indent++;
    {
        int n = 0;
        for (i = 0; i < nitems; i++) {
            DynBuf s; bool symbol, ident; JSAtom k = items[i].k;
            if (!items[i].code) continue;
            n++; if (f->single) { if (n > 1) { comma(f); f->est++; } add(f, " ", 1, 1); } else line(f);
            dbuf_init(&s);
            if (key_text(ctx, &s, k, &symbol)) { dbuf_free(&s); goto done; }
            ident = !symbol && is_ident((char *)s.buf, s.size);
            if (f->colors && symbol) { put(&f->out, "\x1b[0m\x1b[2m[\x1b[0m\x1b[34m"); puts_n(&f->out, (char *)s.buf, s.size); put(&f->out, "\x1b[0m\x1b[2m]:\x1b[0m "); f->est += u16len((char *)s.buf, s.size) + 4; }
            else if (f->colors && !ident) {
                DynBuf qt; JSValue kv = JS_AtomToValue(ctx, k); int e; dbuf_init(&qt); e = quote_text(ctx, &qt, kv); JS_FreeValue(ctx, kv);
                if (e) { dbuf_free(&qt); dbuf_free(&s); goto done; }
                put(&f->out, "\x1b[0m\x1b[32m"); puts_n(&f->out, (char *)qt.buf, qt.size); put(&f->out, "\x1b[0m\x1b[2m:\x1b[0m "); f->est += u16len((char *)qt.buf, qt.size) + 2; dbuf_free(&qt);
            } else if (symbol) { DynBuf t; dbuf_init(&t); dbuf_putc(&t, '['); puts_n(&t, (char *)s.buf, s.size); dbuf_putc(&t, ']'); key(f, (char *)t.buf, t.size); dbuf_free(&t); }
            else if (ident) key(f, (char *)s.buf, s.size);
            else { DynBuf qt; JSValue kv = JS_AtomToValue(ctx, k); int e; dbuf_init(&qt); e = quote_text(ctx, &qt, kv); JS_FreeValue(ctx, kv); if (e) { dbuf_free(&qt); dbuf_free(&s); goto done; } key(f, (char *)qt.buf, qt.size); dbuf_free(&qt); }
            f->est -= symbol ? 1 : ident ? 2 : 3;
            dbuf_free(&s);
            if (fmt_prop(f, items[i].p, k, o)) goto done;
            if (!f->single) comma(f);
        }
        f->indent--;
        if (f->single) adds(f, " }"); else { int64_t e = f->est + (n > 1 ? 3 : 2); line(f); dbuf_putc(&f->out, '}'); f->est = e; }
    }
    r = 0;
done:
    for (i = 0; i < nitems; i++) { JS_FreeValue(ctx, items[i].p); JS_FreeAtom(ctx, items[i].k); }
    for (i = 0; i < nused; i++) JS_FreeAtom(ctx, used[i]);
    free(items); free(used); dbuf_free(&name); dbuf_free(&tag); JS_FreeValue(ctx, proto);
    return r;
}

/* ---------- errors: their frames and the source lines above them ---------- */

typedef struct { char *s; size_t n; } Str;
typedef struct { Str *v; int n, c; } Strs;
static void strs_add(Strs *a, const char *s, size_t n)
{
    if (a->n == a->c) { a->c = a->c ? 2 * a->c : 8; a->v = realloc(a->v, a->c * sizeof *a->v); }
    a->v[a->n].s = malloc(n + 1); memcpy(a->v[a->n].s, s, n); a->v[a->n].s[n] = 0; a->v[a->n].n = n; a->n++;
}
static void strs_free(Strs *a) { for (int i = 0; i < a->n; i++) free(a->v[i].s); free(a->v); a->v = NULL; a->n = a->c = 0; }

/* the frames of error.stack, without the native ones and those of the host */
static void frames_of(const char *st, size_t n, Strs *out)
{
    size_t i = 0;
    while (i <= n) {
        size_t e = i; while (e < n && st[e] != '\n') e++;
        const char *l = st + i; size_t ln = e - i, p = 0;
        while (p < ln && (l[p] == ' ' || l[p] == '\t' || l[p] == '\r' || l[p] == '\v' || l[p] == '\f')) p++;
        if (ln - p >= 3 && !memcmp(l + p, "at ", 3)) {
            const char *r = l + p + 3; size_t rn = ln - p - 3, k, fn_end = SIZE_MAX;
            for (k = 0; k + 1 < rn; k++) if (r[k] == ' ' && r[k + 1] == '(') { fn_end = k; break; }
            const char *loc = fn_end == SIZE_MAX ? r : r + fn_end + 2; size_t locn = fn_end == SIZE_MAX ? rn : rn - fn_end - 2;
            if (locn && loc[locn - 1] == ')') locn--;
            if (!same(loc, locn, "native") && !starts(loc, locn, "wirch:")) {
                bool top = fn_end == SIZE_MAX || same(r, fn_end, "<eval>") || same(r, fn_end, "<module>");
                if (top) strs_add(out, loc, locn);
                else { DynBuf b; dbuf_init(&b); puts_n(&b, r, fn_end); put(&b, " ("); puts_n(&b, loc, locn); dbuf_putc(&b, ')'); strs_add(out, (char *)b.buf, b.size); dbuf_free(&b); }
            }
        }
        i = e + 1;
    }
}
/* the text of a file, or of -e, split in lines; a few are kept */
static Lines *lines_of(JSContext *ctx, const char *file, size_t fn)
{
    Lines *l; size_t n, i; uint8_t *s = NULL; const char *src = NULL;
    for (int k = 0; k < host->ntexts; k++) if (strlen(host->texts[k].file) == fn && !memcmp(host->texts[k].file, file, fn)) return host->texts[k].text ? &host->texts[k] : NULL;
    if (host->ntexts > 7) { for (int k = 0; k < host->ntexts; k++) { free(host->texts[k].file); free(host->texts[k].text); free(host->texts[k].starts); } host->ntexts = 0; }
    l = &host->texts[host->ntexts++]; memset(l, 0, sizeof *l);
    l->file = malloc(fn + 1); memcpy(l->file, file, fn); l->file[fn] = 0;
    if (!strcmp(l->file, "<cmdline>")) { if (qjs_expr) { src = qjs_expr; n = strlen(qjs_expr); } }
    else if ((s = js_load_file(ctx, &n, l->file))) { if (n < 8 << 20) src = (char *)s; }
    if (!src) { if (s) js_free(ctx, s); return NULL; }
    l->text = malloc(n + 1); memcpy(l->text, src, n); l->text[n] = 0; l->len = n;
    if (s) js_free(ctx, s);
    l->count = 1; for (i = 0; i < n; i++) if (l->text[i] == '\n') l->count++;
    l->starts = malloc((l->count + 1) * sizeof *l->starts); l->count = 0; l->starts[l->count++] = 0;
    for (i = 0; i < n; i++) if (l->text[i] == '\n') l->starts[l->count++] = i + 1;
    l->starts[l->count] = n + 1;
    return l;
}
static Str line_at(Lines *l, uint32_t k) { Str s = { l->text + l->starts[k], l->starts[k + 1] - 1 - l->starts[k] }; return s; }   /* k from 0 */
static bool white_at(const char *s, size_t n, size_t i, size_t *w)   /* a character that String.prototype.trim removes */
{
    uint8_t c = s[i]; const uint8_t *p = (const uint8_t *)s + i, *e; uint32_t u;
    if (c == ' ' || (c >= 9 && c <= 13)) { *w = 1; return true; }
    if (c < 0x80) return false;
    u = utf8_decode(p, &e); *w = e - p;
    return u == 0xa0 || u == 0x1680 || (u >= 0x2000 && u <= 0x200a) || u == 0x2028 || u == 0x2029 || u == 0x202f || u == 0x205f || u == 0x3000 || u == 0xfeff;
}
static size_t trim_end(const char *s, size_t n)
{
    for (;;) {
        size_t i = n, w; if (!n) return 0;
        while (i > 0 && ((uint8_t)s[i - 1] & 0xc0) == 0x80) i--;
        if (i > 0) i--;
        while (i < n && ((uint8_t)s[i] & 0xc0) == 0x80) i--;
        if (white_at(s, n, i, &w) && i + w == n) n = i; else return n;
    }
}
static size_t cut(const char *t, size_t n)   /* the line cut at 1024 bytes, if longer than 341 units */
{
    size_t i = 0;
    if (u16len(t, n) <= 341) return n;
    while (i < n) { uint8_t c = t[i]; size_t w = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4; if (i + w > 1024) break; i += w; }
    return i;
}

static const char *const words35[] = { "async", "await", "break", "case", "catch", "class", "const", "continue", "debugger", "default", "do", "else", "export", "extends", "finally", "for", "function", "if", "import", "in", "instanceof", "let", "new", "return", "static", "super", "switch", "throw", "try", "typeof", "var", "void", "while", "with", "yield", NULL };
static const char *const words33[] = { "null", "undefined", "true", "false", "this", NULL };
static const char *const words34[] = { "as", "type", "interface", "enum", "declare", "namespace", "abstract", "private", "public", "protected", "readonly", "implements", NULL };
static int word_color(const char *s, size_t n)
{
    for (int i = 0; words35[i]; i++) if (same(s, n, words35[i])) return 35;
    for (int i = 0; words33[i]; i++) if (same(s, n, words33[i])) return 33;
    if (same(s, n, "delete")) return 31;
    for (int i = 0; words34[i]; i++) if (same(s, n, words34[i])) return 34;
    return 0;
}
static void dye(DynBuf *b, int code, const char *s, size_t n) { dbuf_printf(b, "\x1b[0m\x1b[%dm", code); puts_n(b, s, n); put(b, "\x1b[0m"); }
static bool word_start(uint8_t c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '$'; }
static bool word_char(uint8_t c) { return is_word(c) || c == '$'; }
/* a source line in color, in the window of an error */
static void paint_line(DynBuf *r, const char *t, size_t n)
{
    size_t i = 0; bool fresh = false;
    while (i < n) {
        size_t s = i, e; bool now = fresh; uint8_t c = t[i]; fresh = false;
        if (c == '/' && i + 1 < n && t[i + 1] == '/') { dye(r, 2, t + i, n - i); i = n; continue; }
        if (c == '/' && i + 1 < n && t[i + 1] == '*') { e = i + 2; while (e < n && !(t[e] == '*' && e + 1 < n && t[e + 1] == '/')) e++; e = e < n ? e + 2 : n; dye(r, 2, t + s, e - s); i = e; continue; }
        if (c == '"' || c == '\'') { e = i + 1; while (e < n && t[e] != c) { if (t[e] == '\\' && e + 1 < n) e++; e++; } if (e < n) e++; else e = n; dye(r, 32, t + s, e - s); i = e; continue; }
        if (c == '`') {   /* a template: the text in green, with ${...} painted inside */
            size_t from = i, k = i + 1;
            for (; k < n && t[k] != '`'; k++) {
                if (t[k] == '\\') k++;
                else if (t[k] == '$' && k + 1 < n && t[k + 1] == '{') {
                    size_t a = k + 2, j = a; int deep = 1;
                    for (; j < n && deep; j++) { if (t[j] == '{') deep++; else if (t[j] == '}') deep--; }
                    if (k > from) dye(r, 32, t + from, k - from);
                    put(r, "${"); paint_line(r, t + a, (deep ? j : j - 1) - a);
                    if (deep) from = j; else { dbuf_putc(r, '}'); from = j; }
                    k = j - 1;
                }
            }
            k = k + 1 < n ? k + 1 : n; if (k > from) dye(r, 32, t + from, k - from); i = k; continue;
        }
        if (c == '.' && i + 1 < n && word_start(t[i + 1])) {
            e = i + 2; while (e < n && word_char(t[e])) e++;
            if (e < n && t[e] == '(') { put(r, "\x1b[0m\x1b[3m\x1b[1m"); puts_n(r, t + s, e - s); put(r, "\x1b[0m"); i = e; continue; }
        }
        if (s > 0 && (t[s - 1] == '.' || t[s - 1] == '#') && word_char(c)) { e = i; while (e < n && word_char(t[e])) e++; puts_n(r, t + s, e - s); i = e; continue; }
        if (c >= '0' && c <= '9' && !(s > 0 && word_char(t[s - 1]))) { e = i + 1; while (e < n && (is_word(t[e]) || t[e] == '.')) e++; dye(r, 33, t + s, e - s); i = e; continue; }
        if (word_start(c)) {
            int col; e = i + 1; while (e < n && word_char(t[e])) e++;
            col = word_color(t + s, e - s); fresh = same(t + s, e - s, "new");
            if (col) dye(r, col, t + s, e - s); else if (now && e < n && t[e] == '(') dye(r, 1, t + s, e - s); else puts_n(r, t + s, e - s);
            i = e; continue;
        }
        if (c == ';') { dye(r, 2, ";", 1); i++; continue; }
        e = i + 1; if (c >= 0x80) while (e < n && ((uint8_t)t[e] & 0xc0) == 0x80) e++;
        puts_n(r, t + s, e - s); if (now && c == ' ') fresh = true; i = e;
    }
}
/* file:line:col at the end of a frame */
static bool split_loc(const char *f, size_t n, size_t *file_end, long *ln, long *col)
{
    size_t i = n, a, b;
    if (i && f[i - 1] == ')') i--;
    b = i; while (i > 0 && f[i - 1] >= '0' && f[i - 1] <= '9') i--;
    if (i == b || !i || f[i - 1] != ':') return false;
    *col = strtol(f + i, NULL, 10); i--;
    a = i; while (i > 0 && f[i - 1] >= '0' && f[i - 1] <= '9') i--;
    if (i == a || !i || f[i - 1] != ':') return false;
    *ln = strtol(f + i, NULL, 10); *file_end = i - 1;
    return true;
}
static bool native_error_at(const char *s, size_t n)   /* /^(?:Error|(?:Type|Range|Syntax|Reference|Eval|URI|Aggregate)Error)\b/ */
{
    static const char *const names[] = { "Error", "TypeError", "RangeError", "SyntaxError", "ReferenceError", "EvalError", "URIError", "AggregateError", NULL };
    for (int i = 0; names[i]; i++) { size_t k = strlen(names[i]); if (n >= k && !memcmp(s, names[i], k) && (n == k || !is_word(s[k]))) return true; }
    return false;
}
/* `new X()`: on screen Bun points at the new; in error.stack, at X. The language's errors go without the new */
static void place(JSContext *ctx, const char *f, size_t n, DynBuf *out)
{
    size_t fe, k, fs; long ln, col; Lines *l; Str t; int64_t to = -1; size_t cb;
    if (!split_loc(f, n, &fe, &ln, &col)) goto as_is;
    fs = 0; for (k = 0; k + 1 < fe; k++) if (f[k] == ' ' && f[k + 1] == '(') fs = k + 1;
    if (fs < fe && f[fs] == '(') fs++;
    if (!(l = lines_of(ctx, f + fs, fe - fs)) || ln < 1 || (uint32_t)ln > l->count) goto as_is;
    t = line_at(l, ln - 1);
    if (col < 1) goto as_is;
    cb = u16_to_byte(t.s, t.n, col - 1);
    {   /* /\bnew\s+(?:[\w$]+\.)*$/ before the column */
        for (size_t i = 0; i + 3 <= cb && to < 0; i++) {
            size_t j;
            if (memcmp(t.s + i, "new", 3) || (i > 0 && is_word(t.s[i - 1]))) continue;   /* \bnew */
            j = i + 3; if (j >= cb || !isspace((uint8_t)t.s[j])) continue;
            while (j < cb && isspace((uint8_t)t.s[j])) j++;
            for (;;) { size_t w = j; while (w < cb && word_char(t.s[w])) w++; if (w == j || w >= cb || t.s[w] != '.') break; j = w + 1; }
            if (j == cb) to = u16len(t.s, i);
        }
    }
    if (to < 0) {
        size_t j = cb;
        if (!(t.n - cb >= 3 && !memcmp(t.s + cb, "new", 3) && cb + 3 < t.n && isspace((uint8_t)t.s[cb + 3]))) goto as_is;
        j = cb + 3; while (j < t.n && isspace((uint8_t)t.s[j])) j++;
        if (!native_error_at(t.s + j, t.n - j)) goto as_is;
        to = u16len(t.s, j);
    } else if (native_error_at(t.s + cb, t.n - cb)) goto as_is;
    puts_n(out, f, fe); dbuf_printf(out, ":%ld:%" PRId64, ln, to + 1); if (f[n - 1] == ')') dbuf_putc(out, ')');
    return;
as_is:
    puts_n(out, f, n);
}
static void paint_frame(const char *f, size_t n, DynBuf *b)
{
    size_t fe = SIZE_MAX, k, ls, le, fl; long ln = 0, col = 0; bool loc; const char *home = host->cwd; size_t hn = home ? strlen(home) : 0, at = 0;
    for (k = 0; k + 1 < n; k++) if (f[k] == ' ' && f[k + 1] == '(') fe = k;
    ls = fe == SIZE_MAX ? 0 : fe + 2; le = n;
    loc = split_loc(f + ls, le - ls, &fl, &ln, &col);
    if (loc) le = ls + fl; else if (le > ls && f[le - 1] == ')') le--;
    if (hn && le - ls > hn && !memcmp(f + ls, home, hn) && (f[ls + hn] == '/' || f[ls + hn] == '\\')) at = hn + 1;
    put(b, "\x1b[0m      \x1b[2mat \x1b[0m");
    if (fe != SIZE_MAX) { put(b, "\x1b[0m\x1b["); put(b, same(f, fe, "<anonymous>") ? "2m" : "1m\x1b[3m"); puts_n(b, f, fe); put(b, "\x1b[0m\x1b[2m (\x1b[0m"); }
    put(b, "\x1b[0m\x1b[36m\x1b[2m"); puts_n(b, f + ls, at); put(b, "\x1b[0m\x1b[36m"); puts_n(b, f + ls + at, le - ls - at); put(b, "\x1b[0m");
    if (loc) dbuf_printf(b, "\x1b[2m:\x1b[0m\x1b[33m%ld\x1b[0m\x1b[2m:\x1b[33m%ld\x1b[0m", ln, col);
    if (fe != SIZE_MAX) put(b, "\x1b[2m)\x1b[0m");
}
/* the source lines Bun shows before the error: its own line and up to five above, cut at 1024 bytes */
static void snippet(JSContext *ctx, const char *frame, size_t n, bool ink, DynBuf *b)
{
    size_t fe, fs = 0, k; long ln, col; Lines *l; int wide; bool long_ = false;
    if (!split_loc(frame, n, &fe, &ln, &col)) return;
    for (k = 0; k + 1 < fe; k++) if (frame[k] == ' ' && frame[k + 1] == '(') { fs = k + 2; break; }
    if (!(l = lines_of(ctx, frame + fs, fe - fs)) || ln < 1 || (uint32_t)ln > l->count) return;
    wide = snprintf(NULL, 0, "%ld", ln);
    for (long m = ln - 5 > 1 ? ln - 5 : 1; m <= ln; m++) {
        Str t = line_at(l, m - 1); size_t tn = trim_end(t.s, t.n), c = cut(t.s, tn);
        long_ = c != tn;
        if (ink) { dbuf_printf(b, "\x1b[0m\x1b[1m%*ld |\x1b[0m ", wide, m); paint_line(b, t.s, c); dbuf_putc(b, '\n'); }
        else { dbuf_printf(b, "%*ld | ", wide, m); puts_n(b, t.s, c); dbuf_putc(b, '\n'); }
    }
    if (!long_) { spaces(b, wide + 2 + col); put(b, ink ? "\x1b[31m\x1b[1m^\x1b[0m" : "^"); }
    dbuf_putc(b, '\n');
}

static JSValue get_quiet(JSContext *ctx, JSValueConst o, JSAtom k)
{
    JSValue v = JS_GetProperty(ctx, o, k);
    if (JS_IsException(v)) { JS_FreeValue(ctx, JS_GetException(ctx)); return JS_UNDEFINED; }
    return v;
}
static int fmt_error(Fmt *f, JSValueConst e)
{
    JSContext *ctx = f->ctx; JSValue name = get_quiet(ctx, e, host->keys[K_NAME]), msg = get_quiet(ctx, e, host->keys[K_MESSAGE]), stack = get_quiet(ctx, e, host->keys[K_STACK]), cause = JS_UNDEFINED, code = JS_UNDEFINED, errs = JS_UNDEFINED;
    DynBuf nb, mb, head; Strs at = { 0 }; JSPropertyEnum *tab = NULL; uint32_t tlen = 0, i; bool chain = false, left, ink = f->colors, hot = ink && f->hot, has_code, has_errors = false; int r = -1, depth = f->depth;
    dbuf_init(&nb); dbuf_init(&mb); dbuf_init(&head);
    if (JS_IsUndefined(name) || JS_IsNull(name)) put(&nb, "Error"); else if (text_of(ctx, &nb, name)) goto done;
    if (!JS_IsUndefined(msg) && !JS_IsNull(msg) && text_of(ctx, &mb, msg)) goto done;
    if (JS_IsString(stack)) { size_t n; const char *s = cstr(ctx, stack, &n); if (!s) goto done; Strs raw = { 0 }; frames_of(s, n, &raw); JS_FreeCString(ctx, s);
        for (int k = 0; k < raw.n; k++) { DynBuf p; dbuf_init(&p); place(ctx, raw.v[k].s, raw.v[k].n, &p); strs_add(&at, (char *)p.buf, p.size); dbuf_free(&p); } strs_free(&raw); }
    if (JS_GetOwnPropertyNames(ctx, &tab, &tlen, e, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK)) { tab = NULL; goto done; }
    {   /* only the enumerable ones */
        uint32_t k = 0;
        for (i = 0; i < tlen; i++) { JSPropertyDescriptor d; int g = own_desc(ctx, e, tab[i].atom, &d); if (g > 0) { bool en = d.flags & JS_PROP_ENUMERABLE; free_desc(ctx, &d); if (en) { JSAtom t = tab[k].atom; tab[k].atom = tab[i].atom; tab[i].atom = t; k++; } } else if (g < 0) JS_FreeValue(ctx, JS_GetException(ctx)); }
        for (i = k; i < tlen; i++) { JS_FreeAtom(ctx, tab[i].atom); tab[i].atom = JS_ATOM_NULL; }
        tlen = k;
    }
    if (same((char *)nb.buf, nb.size, "ResolveMessage") || same((char *)nb.buf, nb.size, "BuildMessage")) {
        adds(f, "error"); if (mb.size) { adds(f, ": "); add(f, (char *)mb.buf, mb.size, u16len((char *)mb.buf, mb.size)); } r = 0; goto done;
    }
    cause = get_quiet(ctx, e, host->keys[K_CAUSE]);
    if (JS_IsObject(cause) && JS_IsError(cause) && !seen(f, cause)) { char k[48]; class_of(ctx, cause, k); chain = !strcmp(k, "Error"); }
    left = chain && f->depth > 1;
    if (at.n) snippet(ctx, at.v[0].s, at.v[0].n, ink, &f->out);
    code = get_quiet(ctx, e, host->keys[K_CODE]);
    if (same((char *)nb.buf, nb.size, "Error") && mb.size) {
        bool skip = false;
        if (JS_IsString(code)) { size_t n; const char *s = cstr(ctx, code, &n); if (!s) goto done; skip = mb.size >= n + 2 && !memcmp(mb.buf, s, n) && mb.buf[n] == ':' && mb.buf[n + 1] == ' '; JS_FreeCString(ctx, s); }
        if (!skip) put(&head, "error");
    } else puts_n(&head, (char *)nb.buf, nb.size);
    if (ink) {
        put(&f->out, "\x1b[0m"); if (hot) put(&f->out, "\x1b[31m"); puts_n(&f->out, (char *)head.buf, head.size);
        if (head.size) put(&f->out, "\x1b[0m\x1b[2m:\x1b[0m ");
        if (mb.size) { put(&f->out, "\x1b[1m"); puts_n(&f->out, (char *)mb.buf, mb.size); put(&f->out, "\x1b[0m"); }
    } else {
        DynBuf t; dbuf_init(&t); if (head.size) { puts_n(&t, (char *)head.buf, head.size); put(&t, ": "); } puts_n(&t, (char *)mb.buf, mb.size);
        add(f, (char *)t.buf, t.size, u16len((char *)t.buf, t.size)); dbuf_free(&t);
    }
    has_code = JS_IsString(code);
    {
        int64_t wide = has_code ? 4 : INT64_MIN; int nprops = 0; Strs texts = { 0 };
        for (i = 0; i < tlen; i++) {
            DynBuf s; bool symbol; JSAtom k = tab[i].atom; dbuf_init(&s);
            if (key_text(ctx, &s, k, &symbol)) { dbuf_free(&s); strs_free(&texts); goto done; }
            if (symbol) { memmove(s.buf, s.buf + 7, s.size - 8); s.size -= 8; }   /* Symbol(x) → x */
            strs_add(&texts, (char *)s.buf, s.size);
            if (u16len((char *)s.buf, s.size) > wide) wide = u16len((char *)s.buf, s.size);
            if (k == host->keys[K_ERRORS]) has_errors = true;
            dbuf_free(&s);
        }
        for (i = 0; i < tlen; i++) {
            JSAtom k = tab[i].atom;
            if (k == host->keys[K_NAME] || k == host->keys[K_MESSAGE] || k == host->keys[K_STACK] || k == host->keys[K_LINE] || k == host->keys[K_COLUMN] || (k == host->keys[K_CODE] && has_code) || (k == host->keys[K_CAUSE] && chain)) { tab[i].is_enumerable = false; continue; }
            tab[i].is_enumerable = true; nprops++;
        }
        if (nprops || has_code) {
            const char *colon = ink ? "\x1b[0m\x1b[2m:\x1b[0m " : ": ";
            for (i = 0; i < tlen; i++) {
                if (!tab[i].is_enumerable) continue;
                dbuf_putc(&f->out, '\n'); spaces(&f->out, wide - u16len(texts.v[i].s, texts.v[i].n) + 1); puts_n(&f->out, texts.v[i].s, texts.v[i].n); put(&f->out, colon);
                f->depth = f->max; if (fmt_prop(f, e, tab[i].atom, JS_UNDEFINED)) { strs_free(&texts); goto done; } f->depth = depth; comma(f);
            }
            if (has_code) {
                dbuf_putc(&f->out, '\n'); spaces(&f->out, wide - 4 + 1); put(&f->out, "code"); put(&f->out, colon);
                if (ink) { DynBuf q; dbuf_init(&q); if (quote_text(ctx, &q, code)) { dbuf_free(&q); strs_free(&texts); goto done; } mark(f, 32, (char *)q.buf, q.size, u16len((char *)q.buf, q.size)); dbuf_free(&q); }
                else if (fmt_value(f, code, true)) { strs_free(&texts); goto done; }
            }
            dbuf_putc(&f->out, '\n');
        }
        strs_free(&texts);
    }
    for (int k = 0; k < at.n; k++) { dbuf_putc(&f->out, '\n'); if (ink) paint_frame(at.v[k].s, at.v[k].n, &f->out); else { put(&f->out, "      at "); puts_n(&f->out, at.v[k].s, at.v[k].n); } }
    if (at.n) dbuf_putc(&f->out, '\n');
    {
        JSValue more = JS_NewArray(ctx); int64_t nm = 0, k;
        if (chain) JS_SetPropertyUint32(ctx, more, nm++, JS_DupValue(ctx, cause));
        if (!has_errors) {
            errs = get_quiet(ctx, e, host->keys[K_ERRORS]);
            if (JS_IsArray(errs)) { JSValue again = get_quiet(ctx, e, host->keys[K_ERRORS]); int64_t n; if (JS_IsArray(again) && !JS_GetLength(ctx, again, &n)) for (k = 0; k < n; k++) JS_SetPropertyUint32(ctx, more, nm++, JS_GetPropertyInt64(ctx, again, k)); JS_FreeValue(ctx, again); }
            if (JS_HasException(ctx)) JS_FreeValue(ctx, JS_GetException(ctx));
        }
        for (k = 0; k < nm; k++) {
            JSValue c = JS_GetPropertyInt64(ctx, more, k);
            put(&f->out, at.n ? "\n" : "\n\n");
            if (left) put(&f->out, "[Error ...]");
            else { f->depth++; if (fmt_value(f, c, true)) { JS_FreeValue(ctx, c); JS_FreeValue(ctx, more); goto done; } f->depth--; }
            JS_FreeValue(ctx, c);
        }
        JS_FreeValue(ctx, more);
    }
    r = 0;
done:
    if (tab) JS_FreePropertyEnum(ctx, tab, tlen);
    strs_free(&at); dbuf_free(&nb); dbuf_free(&mb); dbuf_free(&head);
    JS_FreeValue(ctx, name); JS_FreeValue(ctx, msg); JS_FreeValue(ctx, stack); JS_FreeValue(ctx, cause); JS_FreeValue(ctx, code); JS_FreeValue(ctx, errs);
    return r;
}

static JSValue host_inspector(JSContext *ctx);
static JSValue stylize(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return JS_ToString(ctx, argc ? a[0] : JS_UNDEFINED); }
static int fmt_custom(Fmt *f, JSValueConst o, JSValueConst fn)   /* [nodejs.util.inspect.custom] */
{
    JSContext *ctx = f->ctx; JSValue ins = host_inspector(ctx), inspect, defaults, opts, a[3], r; double d; int ret = -1;
    if (JS_IsException(ins)) return -1;
    inspect = JS_GetPropertyStr(ctx, ins, "inspect");
    defaults = JS_GetPropertyStr(ctx, inspect, "defaultOptions");
    opts = JS_NewObject(ctx);
    {   /* { ...inspect.defaultOptions, depth: 2, colors or stylize } */
        JSPropertyEnum *tab; uint32_t len;
        if (JS_IsObject(defaults) && !JS_GetOwnPropertyNames(ctx, &tab, &len, defaults, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY)) {
            for (uint32_t i = 0; i < len; i++) JS_SetProperty(ctx, opts, tab[i].atom, JS_GetProperty(ctx, defaults, tab[i].atom));
            JS_FreePropertyEnum(ctx, tab, len);
        }
        JS_SetPropertyStr(ctx, opts, "depth", JS_NewInt32(ctx, 2));
        if (f->colors) JS_SetPropertyStr(ctx, opts, "colors", JS_TRUE);
        else JS_SetPropertyStr(ctx, opts, "stylize", JS_NewCFunction(ctx, stylize, "stylize", 1));
    }
    d = (f->max < 8 ? f->max : 2) - f->depth; if (d < 0) d = 0;
    a[0] = JS_NewFloat64(ctx, d); a[1] = opts; a[2] = inspect;
    r = JS_Call(ctx, fn, o, 3, (JSValueConst *)a);
    if (JS_IsException(r)) goto done;
    if (JS_IsString(r)) { size_t n; const char *s = cstr(ctx, r, &n); if (s) { add(f, s, n, u16len(s, n)); JS_FreeCString(ctx, s); ret = 0; } }
    else if (same_obj(r, o)) { char k[48]; class_of(ctx, o, k); ret = fmt_plain(f, o, k); }
    else ret = fmt_value(f, r, true);
    JS_FreeValue(ctx, r);
done:
    JS_FreeValue(ctx, opts); JS_FreeValue(ctx, inspect); JS_FreeValue(ctx, defaults); JS_FreeValue(ctx, ins);
    return ret;
}
static int timer_label(JSValueConst o, DynBuf *b);

static int fmt_object(Fmt *f, JSValueConst o0)
{
    JSContext *ctx = f->ctx; JSValue o = JS_DupValue(ctx, o0), t; char kind[48]; int r = -1; bool map, set, list;
    class_of(ctx, o, kind);
    while (!strcmp(kind, "Proxy")) {
        t = proxy_target(ctx, o, false); JS_FreeValue(ctx, o); o = t;
        if (JS_IsNull(o)) { adds(f, "<Revoked Proxy>"); return 0; }
        if (!JS_IsObject(o) || JS_IsFunction(ctx, o)) { r = fmt_value(f, o, true); JS_FreeValue(ctx, o); return r; }
        class_of(ctx, o, kind);
    }
    if (!strcmp(kind, "Date")) {
        JSValue tv = call0(ctx, host->date_time, o), s; double d;
        if (JS_IsException(tv) || JS_ToFloat64(ctx, &d, tv)) { JS_FreeValue(ctx, tv); goto done; }
        JS_FreeValue(ctx, tv);
        if (d != d) inks(f, 35, "Invalid Date"), f->est += 2;
        else { size_t n; const char *c; s = call0(ctx, host->date_iso, o); if (JS_IsException(s)) goto done; c = cstr(ctx, s, &n); JS_FreeValue(ctx, s); if (!c) goto done; ink(f, 35, c, n, u16len(c, n) + 2); JS_FreeCString(ctx, c); }
        r = 0; goto done;
    }
    if (!strcmp(kind, "RegExp")) { size_t n; const char *c; JSValue s = call0(ctx, host->re_text, o); if (JS_IsException(s)) goto done; c = cstr(ctx, s, &n); JS_FreeValue(ctx, s); if (!c) goto done; ink(f, 31, c, n, u16len(c, n)); JS_FreeCString(ctx, c); r = 0; goto done; }
    if (seen(f, o)) { inks(f, 36, "[Circular]"); r = 0; goto done; }
    if (same_obj(o, host->global) && f->nseen) { adds(f, "[Global Object]"); r = 0; goto done; }
    {
        JSValue custom = JS_GetProperty(ctx, o, host->keys[K_CUSTOM]);
        if (JS_IsException(custom)) goto done;
        if (JS_IsFunction(ctx, custom)) { r = fmt_custom(f, o, custom); JS_FreeValue(ctx, custom); goto done; }
        JS_FreeValue(ctx, custom);
    }
    if (!strcmp(kind, "Error")) {
        JSValue p = JS_GetPrototype(ctx, o); bool dom;
        if (JS_IsException(p)) goto done;
        dom = same_obj(p, host->dom_proto); JS_FreeValue(ctx, p);
        if (!dom) { if (push_seen(f, o)) goto done; r = fmt_error(f, o); f->nseen--; goto done; }
    }
    if (!strcmp(kind, "Promise")) {
        static const char *const st[] = { "<pending>", "<resolved>", "<rejected>" }; int s = JS_PromiseState(ctx, o);
        add(f, "Promise { ", 10, 0); ink(f, 36, st[s < 0 || s > 2 ? 0 : s], strlen(st[s < 0 || s > 2 ? 0 : s]), 0); add(f, " }", 2, 0); r = 0; goto done;
    }
    if (!strcmp(kind, "Number")) {
        DynBuf b; double d; JSValue n; dbuf_init(&b); put(&b, "[Number: ");
        if (JS_ToFloat64(ctx, &d, o)) { dbuf_free(&b); goto done; }
        n = JS_NewFloat64(ctx, d); digits(ctx, &b, n); dbuf_putc(&b, ']');
        ink(f, 33, (char *)b.buf, b.size, b.size); dbuf_free(&b); r = 0; goto done;
    }
    if (!strcmp(kind, "Boolean")) { JSValue v = call0(ctx, host->bool_value, o); if (JS_IsException(v)) goto done; inks(f, 33, JS_ToBool(ctx, v) ? "[Boolean: true]" : "[Boolean: false]"); r = 0; goto done; }
    if (!strcmp(kind, "String")) { JSValue v = call0(ctx, host->str_value, o); if (JS_IsException(v)) goto done; r = fmt_value(f, v, f->depth > 0); JS_FreeValue(ctx, v); goto done; }
    if (!strcmp(kind, "WeakMap") || !strcmp(kind, "WeakSet")) { DynBuf b; dbuf_init(&b); put(&b, kind); put(&b, " {}"); add(f, (char *)b.buf, b.size, 0); dbuf_free(&b); r = 0; goto done; }
    map = !strcmp(kind, "Map"); set = !strcmp(kind, "Set");
    list = JS_IsArray(o) || !strcmp(kind, "Arguments") || !strcmp(kind, "MappedArguments");
    if (f->depth > f->max) {
        bool empty = false;
        if (list) { JSValue lv = JS_GetProperty(ctx, o, host->keys[K_LENGTH]); if (JS_IsException(lv)) goto done; empty = !JS_ToBool(ctx, lv); JS_FreeValue(ctx, lv); }
        if (!(list && empty) && !is_typed(kind) && strcmp(kind, "ArrayBuffer")) {
            char t2[64]; const char *n = map || set ? kind : list ? "Array" : is_rest(kind) ? (!strcmp(kind, "Map Iterator") ? "MapIterator" : "SetIterator") : "Object";
            snprintf(t2, sizeof t2, "[%s ...]", n); inks(f, 36, t2); r = 0; goto done;
        }
    }
    {
        DynBuf b; dbuf_init(&b);
        if (timer_label(o, &b)) { add(f, (char *)b.buf, b.size, 0); dbuf_free(&b); r = 0; goto done; }
        dbuf_free(&b);
    }
    if (push_seen(f, o)) goto done;
    f->depth++;
    if (list) r = fmt_array(f, o);
    else if (map || set) r = fmt_collection(f, o, map);
    else if (is_rest(kind)) r = fmt_rest(f, kind, o);
    else if (is_typed(kind)) r = fmt_bytes(f, kind, o);
    else if (!strcmp(kind, "ArrayBuffer") || !strcmp(kind, "SharedArrayBuffer") || !strcmp(kind, "DataView")) {
        JSValue u = JS_UNDEFINED, ctor = JS_GetPropertyStr(ctx, host->global, "Uint8Array");
        if (!strcmp(kind, "DataView")) {   /* a detached DataView, or one out of bounds after a resize, counts as empty */
            JSValue buf = JS_GetPropertyStr(ctx, o, "buffer"), args[3]; double at = 0, n = 0; JSValue x;
            x = JS_GetPropertyStr(ctx, buf, "detached");
            if (!JS_ToBool(ctx, x)) {
                JSValue bl = JS_GetPropertyStr(ctx, o, "byteLength"), bo;
                if (JS_IsException(bl)) { JS_FreeValue(ctx, JS_GetException(ctx)); n = 0; }
                else { bo = JS_GetPropertyStr(ctx, o, "byteOffset"); if (JS_IsException(bo)) { JS_FreeValue(ctx, JS_GetException(ctx)); n = 0; } else { JS_ToFloat64(ctx, &n, bl); JS_ToFloat64(ctx, &at, bo); } JS_FreeValue(ctx, bo); }
                JS_FreeValue(ctx, bl);
            }
            JS_FreeValue(ctx, x);
            if (n) { args[0] = buf; args[1] = JS_NewFloat64(ctx, at); args[2] = JS_NewFloat64(ctx, n); u = JS_CallConstructor(ctx, ctor, 3, (JSValueConst *)args); }
            else u = JS_CallConstructor(ctx, ctor, 0, NULL);
            JS_FreeValue(ctx, buf);
        } else u = JS_CallConstructor(ctx, ctor, 1, (JSValueConst *)&o);
        JS_FreeValue(ctx, ctor);
        r = JS_IsException(u) ? -1 : fmt_bytes(f, kind, u); JS_FreeValue(ctx, u);
    } else r = fmt_plain(f, o, kind);
    f->depth--; f->nseen--;
done:
    JS_FreeValue(ctx, o); return r;
}

static int fmt_value(Fmt *f, JSValueConst v, bool quote)
{
    JSContext *ctx = f->ctx; size_t n; const char *s;
    switch (JS_VALUE_GET_NORM_TAG(v)) {
    case JS_TAG_STRING:
        if (!(s = cstr(ctx, v, &n))) return -1;
        if (quote) { DynBuf q; dbuf_init(&q); if (quote_text(ctx, &q, v)) { dbuf_free(&q); JS_FreeCString(ctx, s); return -1; } ink(f, 32, (char *)q.buf, q.size, above_latin1(s, n) ? (int64_t)n : u16len(s, n)); dbuf_free(&q); }
        else add(f, s, n, n);
        JS_FreeCString(ctx, s); return 0;
    case JS_TAG_INT: case JS_TAG_FLOAT64: { DynBuf b; dbuf_init(&b); digits(ctx, &b, v); ink(f, 33, (char *)b.buf, b.size, b.size); dbuf_free(&b); return 0; }
    case JS_TAG_BIG_INT: case JS_TAG_SHORT_BIG_INT: { DynBuf b; dbuf_init(&b); if (digits(ctx, &b, v)) { dbuf_free(&b); return -1; } ink(f, 33, (char *)b.buf, b.size, b.size - 1); dbuf_free(&b); return 0; }
    case JS_TAG_SYMBOL: { DynBuf b; dbuf_init(&b); if (sym_text(ctx, &b, v)) { dbuf_free(&b); return -1; } ink(f, 34, (char *)b.buf, b.size, u16len((char *)b.buf, b.size)); dbuf_free(&b); return 0; }
    case JS_TAG_OBJECT:
        if (JS_IsFunction(ctx, v)) return fmt_fn(f, v);
        return fmt_object(f, v);
    case JS_TAG_NULL: inks(f, 33, "null"); return 0;
    case JS_TAG_UNDEFINED: inks(f, 2, "undefined"); return 0;
    case JS_TAG_BOOL: inks(f, 33, JS_ToBool(ctx, v) ? "true" : "false"); return 0;
    default: { if (!(s = cstr(ctx, v, &n))) return -1; ink(f, 33, s, n, n); JS_FreeCString(ctx, s); return 0; }
    }
}

/* ---------- output ---------- */

/* the console prints in color on a terminal; FORCE_COLOR and NO_COLOR take precedence, as the program found them at its start, as in Bun */
static bool painted(int fd)
{
    if (fd < 1 || fd > 2) fd = 1;
    if (host->paints[fd] < 0) {
        if (host->have_force) host->paints[fd] = strcmp(host->env_force, "0") && strcmp(host->env_force, "false");
        else host->paints[fd] = !(host->have_no && *host->env_no) && !(host->have_term && !strcmp(host->env_term, "dumb")) && isatty(fd);
    }
    return host->paints[fd];
}
/* a lone surrogate becomes U+FFFD, as in Bun */
static void well_formed(char *s, size_t n)
{
    for (size_t i = 0; i + 2 < n; i++)
        if ((uint8_t)s[i] == 0xed && (uint8_t)s[i + 1] >= 0xa0) { s[i] = (char)0xef; s[i + 1] = (char)0xbf; s[i + 2] = (char)0xbd; i += 2; }
}
static void host_write(int fd, const char *s, size_t n)
{
    FILE *f = fd == 2 ? stderr : stdout;
    if (f == stderr) fflush(stdout);
#ifdef _WIN32
    HANDLE h = (HANDLE)_get_osfhandle(fd); DWORD mode, k; size_t i = 0;
    if (GetFileType(h) == FILE_TYPE_CHAR && GetConsoleMode(h, &mode)) {
        fflush(f);
        for (; i < n; i += k) if (!WriteConsoleA(h, s + i, n - i > 1 << 14 ? 1 << 14 : (DWORD)(n - i), &k, NULL) || !k) break;
    } else
#endif
    fwrite(s, 1, n, f);
    fflush(f);
}
static void emit(int fd, DynBuf *b) { well_formed((char *)b->buf, b->size); host_write(fd, (char *)b->buf, b->size); }

/* console.log and the others: printf-like with %s %d %i %f %o %O %j %c; hot: console.error, in red */
static int format(JSContext *ctx, DynBuf *out, int argc, JSValueConst *argv, int fd, bool hot)
{
    Fmt f; bool red, wrap; int i = 0;
    fmt_init(&f, ctx, false);
    f.colors = painted(fd); red = hot && f.colors; f.hot = red;
    spaces(&f.out, 2 * host->group); f.est = host->group * 2;
    wrap = red && (argc > 1 || (argc && JS_IsString(argv[0])));
    if (wrap) put(&f.out, "\x1b[0m\x1b[31m");
    while (i < argc) {
        JSValueConst v; size_t n, p = 0; const char *s;
        if (i) dbuf_putc(&f.out, ' ');
        v = argv[i++];
        if (!JS_IsString(v) || i >= argc) { if (fmt_value(&f, v, false)) goto fail; continue; }
        if (!(s = cstr(ctx, v, &n))) goto fail;
        if (!memchr(s, '%', n)) { add(&f, s, n, n); JS_FreeCString(ctx, s); continue; }   /* as fmt_value: the count in UTF-8 bytes */
        for (;;) {
            const char *q; char c; JSValueConst a;
            if (i >= argc) { add(&f, s + p, n - p, u16len(s + p, n - p)); break; }   /* with no more arguments, the rest prints as is: %% too */
            q = memchr(s + p, '%', n - p);
            if (!q || q == s + n - 1) { add(&f, s + p, n - p, u16len(s + p, n - p)); break; }
            c = q[1];
            if (c == '%') { add(&f, s + p, q - s - p, u16len(s + p, q - s - p)); add(&f, "%", 1, 1); p = q - s + 2; continue; }
            if (!strchr("sdifoOjc", c) || !c) { add(&f, s + p, q - s + 2 - p, u16len(s + p, q - s + 2 - p)); p = q - s + 2; continue; }
            add(&f, s + p, q - s - p, u16len(s + p, q - s - p)); p = q - s + 2;
            a = argv[i++];
            switch (c) {
            case 's':
                if (JS_IsSymbol(a)) { JS_ThrowTypeError(ctx, "Cannot convert a symbol to a string"); JS_FreeCString(ctx, s); goto fail; }
                if (JS_IsObject(a)) {
                    char k[48]; JSValue pr = JS_GetPrototype(ctx, a); bool boxed, plain;
                    if (JS_IsException(pr)) { JS_FreeCString(ctx, s); goto fail; }
                    class_of(ctx, a, k); boxed = !strcmp(k, "String") || !strcmp(k, "Number") || !strcmp(k, "Boolean");
                    plain = JS_IsFunction(ctx, a) || (!JS_IsNull(pr) && !boxed); JS_FreeValue(ctx, pr);
                    if (plain) { DynBuf t; dbuf_init(&t); if (text_of(ctx, &t, a)) { dbuf_free(&t); JS_FreeCString(ctx, s); goto fail; } add(&f, (char *)t.buf, t.size, u16len((char *)t.buf, t.size)); dbuf_free(&t); }
                    else if (fmt_value(&f, a, true)) { JS_FreeCString(ctx, s); goto fail; }
                } else if (fmt_value(&f, a, false)) { JS_FreeCString(ctx, s); goto fail; }
                break;
            case 'd': case 'i': case 'f': {
                double d; JSValue nv; DynBuf t;
                if (JS_IsBigInt(a)) { JS_ThrowTypeError(ctx, "Conversion from 'BigInt' to 'number' is not allowed."); JS_FreeCString(ctx, s); goto fail; }
                if (JS_IsSymbol(a)) d = NAN; else if (JS_ToFloat64(ctx, &d, a)) { JS_FreeCString(ctx, s); goto fail; }
                if (c != 'f') d = trunc(d);
                nv = JS_NewFloat64(ctx, d); dbuf_init(&t); digits(ctx, &t, nv); add(&f, (char *)t.buf, t.size, t.size); dbuf_free(&t);
                break;
            }
            case 'j': {
                JSValue j = JS_JSONStringify(ctx, a, JS_UNDEFINED, JS_UNDEFINED); size_t jn; const char *js;
                if (JS_IsException(j)) { JS_FreeCString(ctx, s); goto fail; }
                if (!JS_IsUndefined(j)) { if (!(js = cstr(ctx, j, &jn))) { JS_FreeValue(ctx, j); JS_FreeCString(ctx, s); goto fail; } add(&f, js, jn, u16len(js, jn)); JS_FreeCString(ctx, js); }
                JS_FreeValue(ctx, j); break;
            }
            case 'c': break;
            default: if (fmt_value(&f, a, false)) { JS_FreeCString(ctx, s); goto fail; }
            }
        }
        JS_FreeCString(ctx, s);
    }
    puts_n(out, (char *)f.out.buf, f.out.size); put(out, wrap ? "\x1b[0m\n" : "\n");
    fmt_free(&f); return 0;
fail:
    fmt_free(&f); return -1;
}
static JSValue print_to(JSContext *ctx, int argc, JSValueConst *argv, int fd, bool hot)
{
    DynBuf b; dbuf_init(&b);
    if (format(ctx, &b, argc, argv, fd, hot)) { dbuf_free(&b); return JS_EXCEPTION; }
    emit(fd, &b); dbuf_free(&b); return JS_UNDEFINED;
}
/* one value, as Bun.inspect without the depth limit would not: the depth of the console */
static int inspect_one(JSContext *ctx, DynBuf *b, JSValueConst v, bool single, bool colors, bool quote)
{
    Fmt f; int r;
    fmt_init(&f, ctx, single); f.indent = 0; f.colors = colors;
    r = fmt_value(&f, v, quote);
    if (!r) puts_n(b, (char *)f.out.buf, f.out.size);
    fmt_free(&f); return r;
}

/* ---------- the display width of a cell of console.table ---------- */

static int wide_char(uint32_t c)   /* East Asian wide and fullwidth: 2; combining marks: 0 */
{
    static const uint32_t zero[][2] = { { 0x300, 0x36f }, { 0x483, 0x489 }, { 0x591, 0x5bd }, { 0x610, 0x61a }, { 0x64b, 0x65f }, { 0x200b, 0x200f }, { 0x20d0, 0x20ff }, { 0xfe00, 0xfe0f }, { 0xfe20, 0xfe2f }, { 0xe0100, 0xe01ef } };
    static const uint32_t two[][2] = { { 0x1100, 0x115f }, { 0x231a, 0x231b }, { 0x2329, 0x232a }, { 0x23e9, 0x23ec }, { 0x23f0, 0x23f0 }, { 0x23f3, 0x23f3 }, { 0x25fd, 0x25fe }, { 0x2614, 0x2615 }, { 0x2648, 0x2653 }, { 0x267f, 0x267f }, { 0x2693, 0x2693 }, { 0x26a1, 0x26a1 }, { 0x26aa, 0x26ab }, { 0x26bd, 0x26be }, { 0x26c4, 0x26c5 }, { 0x26ce, 0x26ce }, { 0x26d4, 0x26d4 }, { 0x26ea, 0x26ea }, { 0x26f2, 0x26f3 }, { 0x26f5, 0x26f5 }, { 0x26fa, 0x26fa }, { 0x26fd, 0x26fd }, { 0x2705, 0x2705 }, { 0x270a, 0x270b }, { 0x2728, 0x2728 }, { 0x274c, 0x274c }, { 0x274e, 0x274e }, { 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 }, { 0x27b0, 0x27b0 }, { 0x27bf, 0x27bf }, { 0x2b1b, 0x2b1c }, { 0x2b50, 0x2b50 }, { 0x2b55, 0x2b55 }, { 0x2e80, 0x303e }, { 0x3041, 0x33ff }, { 0x3400, 0x4dbf }, { 0x4e00, 0x9fff }, { 0xa000, 0xa4cf }, { 0xa960, 0xa97f }, { 0xac00, 0xd7a3 }, { 0xf900, 0xfaff }, { 0xfe10, 0xfe19 }, { 0xfe30, 0xfe6f }, { 0xff00, 0xff60 }, { 0xffe0, 0xffe6 }, { 0x16fe0, 0x16fe4 }, { 0x17000, 0x18cff }, { 0x1b000, 0x1b2ff }, { 0x1f004, 0x1f004 }, { 0x1f0cf, 0x1f0cf }, { 0x1f18e, 0x1f18e }, { 0x1f191, 0x1f19a }, { 0x1f200, 0x1f251 }, { 0x1f300, 0x1f64f }, { 0x1f680, 0x1f6ff }, { 0x1f7e0, 0x1f7eb }, { 0x1f90c, 0x1f9ff }, { 0x1fa70, 0x1faff }, { 0x20000, 0x3fffd } };
    for (size_t i = 0; i < countof(zero); i++) if (c >= zero[i][0] && c <= zero[i][1]) return 0;
    for (size_t i = 0; i < countof(two); i++) if (c >= two[i][0] && c <= two[i][1]) return 2;
    return 1;
}
/* the columns a text takes on a terminal, without its escape codes */
static int64_t text_width(const char *s, size_t n)
{
    int64_t w = 0; size_t i = 0; bool ascii = true;
    for (size_t k = 0; k < n; k++) if ((uint8_t)s[k] < 0x20 || (uint8_t)s[k] > 0x7e) { ascii = false; break; }
    if (ascii) return n;
    while (i < n) {
        uint8_t c = s[i];
        if (c == 0x1b && i + 1 < n && s[i + 1] == '[') { i += 2; while (i < n && !((uint8_t)s[i] >= 0x40 && (uint8_t)s[i] <= 0x7e)) i++; i++; continue; }
        if (c < 0x80) { w += c >= 0x20 && c != 0x7f; i++; continue; }
        { const uint8_t *e; uint32_t u = utf8_decode((const uint8_t *)s + i, &e); w += wide_char(u); i = e - (const uint8_t *)s; }
    }
    return w;
}

/* ---------- console.table ---------- */

typedef struct { Str index, key, value; bool has_value; Strs keys, cells; } Row;
typedef struct { Row *v; int n, c; } Rows;
static int cell(JSContext *ctx, JSValueConst v, bool colors, DynBuf *b) { return inspect_one(ctx, b, v, true, colors, false); }
static Str str_dup(const char *s, size_t n) { Str r = { malloc(n + 1), n }; memcpy(r.s, s, n); r.s[n] = 0; return r; }
static int strs_find(Strs *a, const char *s, size_t n) { for (int i = 0; i < a->n; i++) if (a->v[i].n == n && !memcmp(a->v[i].s, s, n)) return i; return -1; }
typedef struct { JSContext *ctx; Rows *rows; Strs *cols; Strs *only; bool colors, map, *has_value; } TableState;
static int table_row(TableState *t, JSValueConst index, JSValueConst v, Str *key)
{
    JSContext *ctx = t->ctx; Row r; DynBuf b; memset(&r, 0, sizeof r); dbuf_init(&b);
    if (text_of(ctx, &b, index)) { dbuf_free(&b); return -1; }
    r.index = str_dup((char *)b.buf, b.size); b.size = 0;
    if (key) r.key = *key;
    if (JS_IsObject(v) && !t->map) {
        Strs names = { 0 };
        if (t->only) for (int i = 0; i < t->only->n; i++) strs_add(&names, t->only->v[i].s, t->only->v[i].n);
        else {
            JSPropertyEnum *tab; uint32_t len;
            if (JS_GetOwnPropertyNames(ctx, &tab, &len, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)) goto fail;
            for (uint32_t i = 0; i < len; i++) { size_t n; const char *s = JS_AtomToCStringLen(ctx, &n, tab[i].atom); if (s) { strs_add(&names, s, n); JS_FreeCString(ctx, s); } }
            JS_FreePropertyEnum(ctx, tab, len);
        }
        for (int i = 0; i < names.n; i++) {
            JSAtom a; int h;
            if (strs_find(t->cols, names.v[i].s, names.v[i].n) < 0) strs_add(t->cols, names.v[i].s, names.v[i].n);
            a = JS_NewAtomLen(ctx, names.v[i].s, names.v[i].n);
            h = JS_HasProperty(ctx, v, a);
            if (h > 0) { JSValue x = JS_GetProperty(ctx, v, a); b.size = 0; if (JS_IsException(x) || cell(ctx, x, t->colors, &b)) { JS_FreeValue(ctx, x); JS_FreeAtom(ctx, a); strs_free(&names); goto fail; } JS_FreeValue(ctx, x); strs_add(&r.keys, names.v[i].s, names.v[i].n); strs_add(&r.cells, (char *)b.buf, b.size); }
            JS_FreeAtom(ctx, a);
            if (h < 0) { strs_free(&names); goto fail; }
        }
        strs_free(&names);
    } else if (t->map || !t->only) {
        *t->has_value = true; b.size = 0;
        if (cell(ctx, v, t->colors, &b)) goto fail;
        r.value = str_dup((char *)b.buf, b.size); r.has_value = true;
    }
    if (t->rows->n == t->rows->c) { t->rows->c = t->rows->c ? 2 * t->rows->c : 8; t->rows->v = realloc(t->rows->v, t->rows->c * sizeof *t->rows->v); }
    t->rows->v[t->rows->n++] = r; dbuf_free(&b); return 0;
fail:
    free(r.index.s); free(r.key.s); free(r.value.s); strs_free(&r.keys); strs_free(&r.cells); dbuf_free(&b); return -1;
}
/* the iterator protocol, as for-of */
static int each_of(JSContext *ctx, JSValueConst iterable, int (*fn)(void *, JSValueConst), void *opaque)
{
    JSValue m = JS_GetProperty(ctx, iterable, host->keys[K_ITERATOR]), it, next; int r = -1;
    if (JS_IsException(m)) return -1;
    it = JS_Call(ctx, m, iterable, 0, NULL); JS_FreeValue(ctx, m);
    if (JS_IsException(it)) return -1;
    if (!JS_IsObject(it)) { JS_FreeValue(ctx, it); JS_ThrowTypeError(ctx, "Result of the Symbol.iterator method is not an object"); return -1; }
    next = JS_GetProperty(ctx, it, host->keys[K_NEXT]);
    if (JS_IsException(next)) goto done;
    for (;;) {
        JSValue res = JS_Call(ctx, next, it, 0, NULL), v; int done;
        if (JS_IsException(res)) goto done;
        if (!JS_IsObject(res)) { JS_FreeValue(ctx, res); JS_ThrowTypeError(ctx, "iterator result is not an object"); goto done; }
        done = JS_ToBool(ctx, JS_GetProperty(ctx, res, host->keys[K_DONE]));
        if (done) { JS_FreeValue(ctx, res); break; }
        v = JS_GetProperty(ctx, res, host->keys[K_VALUE]); JS_FreeValue(ctx, res);
        if (JS_IsException(v)) goto done;
        if (fn(opaque, v)) {   /* close the iterator, keeping the first error */
            JSValue e = JS_GetException(ctx), ret = JS_GetProperty(ctx, it, host->keys[K_RETURN]);
            if (JS_IsFunction(ctx, ret)) JS_FreeValue(ctx, JS_Call(ctx, ret, it, 0, NULL));
            JS_FreeValue(ctx, ret); if (JS_HasException(ctx)) JS_FreeValue(ctx, JS_GetException(ctx));
            JS_Throw(ctx, e); JS_FreeValue(ctx, v); goto done;
        }
        JS_FreeValue(ctx, v);
    }
    r = 0;
done:
    JS_FreeValue(ctx, next); JS_FreeValue(ctx, it); return r;
}
typedef struct { TableState *t; int64_t i; } Walk;
static int walk_map(void *o, JSValueConst entry)
{
    Walk *w = o; JSContext *ctx = w->t->ctx; JSValue k = JS_GetPropertyUint32(ctx, entry, 0), v, idx; DynBuf b; Str key; int r;
    if (JS_IsException(k)) return -1;
    v = JS_GetPropertyUint32(ctx, entry, 1);
    if (JS_IsException(v)) { JS_FreeValue(ctx, k); return -1; }
    dbuf_init(&b); if (cell(ctx, k, w->t->colors, &b)) { dbuf_free(&b); JS_FreeValue(ctx, k); JS_FreeValue(ctx, v); return -1; }
    key = str_dup((char *)b.buf, b.size); dbuf_free(&b);
    idx = JS_NewInt64(ctx, w->i++); r = table_row(w->t, idx, v, &key);
    if (r) free(key.s);
    JS_FreeValue(ctx, k); JS_FreeValue(ctx, v); return r;
}
static int walk_list(void *o, JSValueConst v) { Walk *w = o; return table_row(w->t, JS_NewInt64(w->t->ctx, w->i++), v, NULL); }
static void bar(DynBuf *b, const char *a, const char *m, const char *c, int64_t *w, int n)
{
    put(b, a); for (int i = 0; i < n; i++) { if (i) put(b, m); for (int64_t k = 0; k < w[i]; k++) put(b, "─"); } put(b, c); dbuf_putc(b, '\n');
}
static void table_line(DynBuf *b, Str *cells, int64_t *w, int n)
{
    put(b, "│");
    for (int i = 0; i < n; i++) {
        int64_t pad = w[i] - text_width(cells[i].s, cells[i].n) - 2;
        if (i) put(b, "│");
        dbuf_putc(b, ' ');
        if (i) { puts_n(b, cells[i].s, cells[i].n); spaces(b, pad); } else { spaces(b, pad); puts_n(b, cells[i].s, cells[i].n); }
        dbuf_putc(b, ' ');
    }
    put(b, "│\n");
}
static int table_text(JSContext *ctx, DynBuf *out, JSValueConst data, JSValueConst columns, bool colors)
{
    Rows rows = { 0 }; Strs cols = { 0 }, only = { 0 }; bool has_only = !JS_IsUndefined(columns), has_value = false, map; char kind[48]; int r = -1, nc, i, j;
    TableState t; Walk w; Str **grid = NULL; int64_t *wd = NULL; Str *head = NULL;
    if (has_only) {
        int64_t n; if (JS_GetLength(ctx, columns, &n)) return -1;
        for (int64_t k = 0; k < n; k++) { JSValue v = JS_GetPropertyInt64(ctx, columns, k); DynBuf b; dbuf_init(&b); if (JS_IsException(v) || text_of(ctx, &b, v)) { JS_FreeValue(ctx, v); dbuf_free(&b); goto done; } JS_FreeValue(ctx, v); strs_add(&only, (char *)b.buf, b.size); dbuf_free(&b); }
        for (int k = 0; k < only.n; k++) if (strs_find(&cols, only.v[k].s, only.v[k].n) < 0) strs_add(&cols, only.v[k].s, only.v[k].n);
    }
    class_of(ctx, data, kind); map = !strcmp(kind, "Map");
    t.ctx = ctx; t.rows = &rows; t.cols = &cols; t.only = has_only ? &only : NULL; t.colors = colors; t.map = map; t.has_value = &has_value;
    w.t = &t; w.i = 0;
    if (map) { if (each_of(ctx, data, walk_map, &w)) goto done; }
    else {
        JSValue it = JS_GetProperty(ctx, data, host->keys[K_ITERATOR]);
        if (JS_IsException(it)) goto done;
        if (!JS_IsUndefined(it) && !JS_IsNull(it)) {
            JS_FreeValue(ctx, it);
            if (is_rest(kind)) {
                JSValue items = JS_PreviewMapIterator(ctx, data, false); int64_t n;
                if (JS_IsException(items) || JS_GetLength(ctx, items, &n)) { JS_FreeValue(ctx, items); goto done; }
                for (int64_t k = 0; k < n; k++) { JSValue v = JS_GetPropertyInt64(ctx, items, k); int e = walk_list(&w, v); JS_FreeValue(ctx, v); if (e) { JS_FreeValue(ctx, items); goto done; } }
                JS_FreeValue(ctx, items);
            } else if (each_of(ctx, data, walk_list, &w)) goto done;
        } else {
            JSPropertyEnum *tab; uint32_t len;
            if (JS_GetOwnPropertyNames(ctx, &tab, &len, data, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)) goto done;
            for (uint32_t k = 0; k < len; k++) {
                JSValue key = JS_AtomToValue(ctx, tab[k].atom), v = JS_GetProperty(ctx, data, tab[k].atom); int e = JS_IsException(v) ? -1 : table_row(&t, key, v, NULL);
                JS_FreeValue(ctx, key); JS_FreeValue(ctx, v);
                if (e) { JS_FreePropertyEnum(ctx, tab, len); goto done; }
            }
            JS_FreePropertyEnum(ctx, tab, len);
        }
    }
    nc = 1 + map + cols.n + has_value;
    head = calloc(nc, sizeof *head); wd = calloc(nc, sizeof *wd); grid = calloc(rows.n ? rows.n : 1, sizeof *grid);
    j = 0; head[j++] = (Str){ "", 0 }; if (map) head[j++] = (Str){ "Key", 3 };
    for (i = 0; i < cols.n; i++) head[j++] = cols.v[i];
    if (has_value) head[j++] = (Str){ "Values", 6 };
    for (i = 0; i < rows.n; i++) {
        Row *row = &rows.v[i]; grid[i] = calloc(nc, sizeof **grid); j = 0;
        grid[i][j++] = row->index; if (map) grid[i][j++] = row->key.s ? row->key : (Str){ "", 0 };
        for (int c = 0; c < cols.n; c++) { int at = strs_find(&row->keys, cols.v[c].s, cols.v[c].n); grid[i][j++] = at < 0 ? (Str){ "", 0 } : row->cells.v[at]; }
        if (has_value) grid[i][j++] = row->has_value ? row->value : (Str){ "", 0 };
    }
    for (j = 0; j < nc; j++) { int64_t m = text_width(head[j].s, head[j].n); for (i = 0; i < rows.n; i++) { int64_t x = text_width(grid[i][j].s, grid[i][j].n); if (x > m) m = x; } wd[j] = (m > 1 ? m : 1) + 2; }
    bar(out, "┌", "┬", "┐", wd, nc);
    if (colors) {
        DynBuf hb[64], *hp = nc <= 64 ? hb : malloc(nc * sizeof *hp); Str *hs = calloc(nc, sizeof *hs);
        for (j = 0; j < nc; j++) { dbuf_init(&hp[j]); put(&hp[j], "\x1b[0m\x1b[1m"); if (head[j].n) puts_n(&hp[j], head[j].s, head[j].n); else dbuf_putc(&hp[j], ' '); put(&hp[j], "\x1b[0m"); hs[j] = (Str){ (char *)hp[j].buf, hp[j].size }; }
        table_line(out, hs, wd, nc);
        for (j = 0; j < nc; j++) dbuf_free(&hp[j]);
        free(hs); if (hp != hb) free(hp);
    } else table_line(out, head, wd, nc);
    bar(out, "├", "┼", "┤", wd, nc);
    for (i = 0; i < rows.n; i++) table_line(out, grid[i], wd, nc);
    bar(out, "└", "┴", "┘", wd, nc);
    r = 0;
done:
    for (i = 0; i < rows.n; i++) { free(rows.v[i].index.s); free(rows.v[i].key.s); free(rows.v[i].value.s); strs_free(&rows.v[i].keys); strs_free(&rows.v[i].cells); if (grid) free(grid[i]); }
    free(rows.v); free(grid); free(head); free(wd); strs_free(&cols); strs_free(&only);
    return r;
}

/* ---------- errors with a code, as Node makes them ---------- */

static JSValue error_toString(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    DynBuf b; JSValue r; dbuf_init(&b);
    JSValue n = JS_GetPropertyStr(ctx, this_, "name"), c = JS_GetPropertyStr(ctx, this_, "code"), m = JS_GetPropertyStr(ctx, this_, "message");
    if (text_of(ctx, &b, n) || (put(&b, " ["), text_of(ctx, &b, c)) || (put(&b, "]: "), text_of(ctx, &b, m))) r = JS_EXCEPTION;
    else r = JS_NewStringLen(ctx, (char *)b.buf, b.size);
    JS_FreeValue(ctx, n); JS_FreeValue(ctx, c); JS_FreeValue(ctx, m); dbuf_free(&b); return r;
}
/* new Type(message), whose prototype adds name, code and toString, one per code and type */
static JSValue error_make(JSContext *ctx, JSValueConst type, const char *code, const char *msg, size_t mn)
{
    JSValue name = JS_GetPropertyStr(ctx, type, "name"), m, e, p, tp; DynBuf k; size_t n; const char *s;
    if (JS_IsException(name)) return JS_EXCEPTION;
    dbuf_init(&k); put(&k, code); if (text_of(ctx, &k, name)) { dbuf_free(&k); JS_FreeValue(ctx, name); return JS_EXCEPTION; }
    if (JS_IsUndefined(host->error_protos)) host->error_protos = JS_NewObjectProto(ctx, JS_NULL);
    { JSAtom a = JS_NewAtomLen(ctx, (char *)k.buf, k.size); p = JS_GetProperty(ctx, host->error_protos, a);
      if (JS_IsUndefined(p)) {
          tp = JS_GetProperty(ctx, type, host->keys[K_PROTOTYPE]);
          p = JS_NewObjectProto(ctx, tp); JS_FreeValue(ctx, tp);
          JS_SetPropertyStr(ctx, p, "name", JS_DupValue(ctx, name)); JS_SetPropertyStr(ctx, p, "code", JS_NewString(ctx, code));
          JS_SetPropertyStr(ctx, p, "toString", JS_NewCFunction(ctx, error_toString, "toString", 0));
          JS_SetProperty(ctx, host->error_protos, a, JS_DupValue(ctx, p));
      }
      JS_FreeAtom(ctx, a); }
    dbuf_free(&k); JS_FreeValue(ctx, name); (void)s; (void)n;
    m = JS_NewStringLen(ctx, msg, mn);
    e = JS_CallConstructor(ctx, type, 1, (JSValueConst *)&m); JS_FreeValue(ctx, m);
    if (!JS_IsException(e)) JS_SetPrototype(ctx, e, p);
    JS_FreeValue(ctx, p); return e;
}
static JSValue type_error(JSContext *ctx, const char *code, const char *msg)
{
    JSValue t = JS_GetPropertyStr(ctx, host->global, "TypeError"), e = error_make(ctx, t, code, msg, strlen(msg));
    JS_FreeValue(ctx, t); return e;
}
static JSValue throw_bad(JSContext *ctx, const char *msg) { JSValue e = type_error(ctx, "ERR_INVALID_ARG_TYPE", msg); return JS_IsException(e) ? e : JS_Throw(ctx, e); }

/* 'text', cut at 28 units, for the "Received" of an error */
static void short_quote(JSContext *ctx, DynBuf *b, const char *s, size_t n)
{
    DynBuf t; dbuf_init(&t);
    if (u16len(s, n) > 28) { puts_n(&t, s, u16_to_byte(s, n, 25)); put(&t, "..."); } else puts_n(&t, s, n);
    if (memchr(t.buf, '\'', t.size)) { JSValue v = JS_NewStringLen(ctx, (char *)t.buf, t.size); quote_text(ctx, b, v); JS_FreeValue(ctx, v); }
    else { dbuf_putc(b, '\''); puts_n(b, (char *)t.buf, t.size); dbuf_putc(b, '\''); }
    dbuf_free(&t);
}
static int received(JSContext *ctx, DynBuf *b, JSValueConst v)
{
    if (JS_IsUndefined(v) || JS_IsNull(v)) { put(b, JS_IsNull(v) ? "null" : "undefined"); return 0; }
    if (JS_IsFunction(ctx, v)) { JSValue n = JS_GetPropertyStr(ctx, v, "name"); int r; put(b, "function "); r = text_of(ctx, b, n); JS_FreeValue(ctx, n); return r; }
    if (JS_IsObject(v)) {
        JSValue c = JS_GetPropertyStr(ctx, v, "constructor"), n = JS_UNDEFINED; int r;
        if (JS_IsException(c)) return -1;
        if (JS_IsFunction(ctx, c)) n = JS_GetPropertyStr(ctx, c, "name");
        if (JS_ToBool(ctx, n)) { put(b, "an instance of "); r = text_of(ctx, b, n); }
        else r = inspect_one(ctx, b, v, true, false, true);
        JS_FreeValue(ctx, c); JS_FreeValue(ctx, n); return r;
    }
    put(b, "type "); {
        JSValue t = JS_UNDEFINED; const char *ty = JS_IsString(v) ? "string" : JS_IsNumber(v) ? "number" : JS_IsBool(v) ? "boolean" : JS_IsBigInt(v) ? "bigint" : JS_IsSymbol(v) ? "symbol" : "undefined";
        put(b, ty); put(b, " (");
        if (JS_IsString(v)) { size_t n; const char *s = cstr(ctx, v, &n); if (!s) return -1; short_quote(ctx, b, s, n); JS_FreeCString(ctx, s); }
        else if (JS_IsSymbol(v)) { if (sym_text(ctx, b, v)) return -1; }
        else if (digits(ctx, b, v)) return -1;
        dbuf_putc(b, ')'); (void)t;
    }
    return 0;
}
static JSValue e_make(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    size_t cn, mn; const char *c, *m; JSValue r;
    if (!(c = cstr(ctx, argc > 1 ? a[1] : JS_UNDEFINED, &cn))) return JS_EXCEPTION;
    if (!(m = cstr(ctx, argc > 2 ? a[2] : JS_UNDEFINED, &mn))) { JS_FreeCString(ctx, c); return JS_EXCEPTION; }
    r = error_make(ctx, argc ? a[0] : JS_UNDEFINED, c, m, mn); JS_FreeCString(ctx, c); JS_FreeCString(ctx, m); return r;
}
/* E.typed and E.arg: The "name" argument must be expected. Received ... */
static JSValue e_arg(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int typed)
{
    DynBuf b; size_t n, xn; const char *name, *exp; JSValue r;
    if (!(name = cstr(ctx, argc ? a[0] : JS_UNDEFINED, &n))) return JS_EXCEPTION;
    if (!(exp = cstr(ctx, argc > 1 ? a[1] : JS_UNDEFINED, &xn))) { JS_FreeCString(ctx, name); return JS_EXCEPTION; }
    dbuf_init(&b); put(&b, "The \""); puts_n(&b, name, n); put(&b, typed && memchr(name, '.', n) ? "\" property must be " : "\" argument must be "); puts_n(&b, exp, xn); put(&b, ". Received ");
    JS_FreeCString(ctx, name); JS_FreeCString(ctx, exp);
    if (received(ctx, &b, argc > 2 ? a[2] : JS_UNDEFINED)) { dbuf_free(&b); return JS_EXCEPTION; }
    { JSValue t = JS_GetPropertyStr(ctx, host->global, "TypeError"); r = error_make(ctx, t, "ERR_INVALID_ARG_TYPE", (char *)b.buf, b.size); JS_FreeValue(ctx, t); }
    dbuf_free(&b); return r;
}
/* 'text' with the escapes of Node's ERR_INVALID_ARG_VALUE */
static void node_quote(DynBuf *b, const char *s, size_t n)
{
    char q = memchr(s, '\'', n) ? '"' : '\'';
    dbuf_putc(b, q);
    for (size_t i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c == '"') { if (q == '"') put(b, "\\\""); else dbuf_putc(b, c); }
        else if (c == '\\') put(b, "\\\\");
        else if (c == '\b') put(b, "\\b"); else if (c == '\t') put(b, "\\t"); else if (c == '\n') put(b, "\\n"); else if (c == '\f') put(b, "\\f"); else if (c == '\r') put(b, "\\r");
        else if (c < 0x20 || c == 0x7f) dbuf_printf(b, "\\x%02x", c);
        else if (c == 0xc2 && i + 1 < n && (uint8_t)s[i + 1] >= 0x80 && (uint8_t)s[i + 1] <= 0x9f) { dbuf_printf(b, "\\x%02x", (uint8_t)s[i + 1]); i++; }
        else dbuf_putc(b, c);
    }
    dbuf_putc(b, q);
}
static JSValue e_value(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int property)
{
    DynBuf b; size_t n, rn; const char *name, *why = NULL; JSValue r, v = argc > 1 ? a[1] : JS_UNDEFINED;
    if (!(name = cstr(ctx, argc ? a[0] : JS_UNDEFINED, &n))) return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(a[2]) && !(why = cstr(ctx, a[2], &rn))) { JS_FreeCString(ctx, name); return JS_EXCEPTION; }
    dbuf_init(&b); put(&b, property ? "The property '" : "The argument '"); puts_n(&b, name, n); put(&b, "' ");
    if (why) puts_n(&b, why, rn); else put(&b, "is invalid");
    put(&b, ". Received ");
    JS_FreeCString(ctx, name); if (why) JS_FreeCString(ctx, why);
    if (JS_IsString(v)) { size_t sn; const char *s = cstr(ctx, v, &sn); if (!s) { dbuf_free(&b); return JS_EXCEPTION; } node_quote(&b, s, sn); JS_FreeCString(ctx, s); }
    else if (inspect_one(ctx, &b, v, true, false, true)) { dbuf_free(&b); return JS_EXCEPTION; }
    { JSValue t = JS_GetPropertyStr(ctx, host->global, "TypeError"); r = error_make(ctx, t, "ERR_INVALID_ARG_VALUE", (char *)b.buf, b.size); JS_FreeValue(ctx, t); }
    dbuf_free(&b); return r;
}
static JSValue e_range(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    DynBuf b, s; size_t n, tn; const char *name, *text; JSValue r, v = argc > 2 ? a[2] : JS_UNDEFINED; bool big = JS_IsBigInt(v), group = false;
    if (!(name = cstr(ctx, argc ? a[0] : JS_UNDEFINED, &n))) return JS_EXCEPTION;
    if (!(text = cstr(ctx, argc > 1 ? a[1] : JS_UNDEFINED, &tn))) { JS_FreeCString(ctx, name); return JS_EXCEPTION; }
    dbuf_init(&s); if (digits(ctx, &s, v)) { dbuf_free(&s); JS_FreeCString(ctx, name); JS_FreeCString(ctx, text); return JS_EXCEPTION; }
    if (big) s.size--;
    if (big) { bool neg = s.buf[0] == '-'; size_t d = s.size - neg; group = d > 10 || (d == 10 && memcmp(s.buf + neg, "4294967296", 10) > 0); }
    else if (JS_IsNumber(v)) { double d; JS_ToFloat64(ctx, &d, v); group = d == trunc(d) && isfinite(d) && fabs(d) > 4294967296.0; }
    dbuf_init(&b); put(&b, "The value of \""); puts_n(&b, name, n); put(&b, "\" is out of range. It must be "); puts_n(&b, text, tn); put(&b, ". Received ");
    if (group && !memchr(s.buf, 'e', s.size)) {
        size_t low = s.buf[0] == '-', len = s.size, first = (len - low) % 3; if (!first) first = 3;
        puts_n(&b, (char *)s.buf, low + first);
        for (size_t i = low + first; i < len; i += 3) { dbuf_putc(&b, '_'); puts_n(&b, (char *)s.buf + i, 3); }
    } else puts_n(&b, (char *)s.buf, s.size);
    if (big) dbuf_putc(&b, 'n');
    JS_FreeCString(ctx, name); JS_FreeCString(ctx, text); dbuf_free(&s);
    { JSValue t = JS_GetPropertyStr(ctx, host->global, "RangeError"); r = error_make(ctx, t, "ERR_OUT_OF_RANGE", (char *)b.buf, b.size); JS_FreeValue(ctx, t); }
    dbuf_free(&b); return r;
}
static JSValue e_integer(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    JSValue v = argc ? a[0] : JS_UNDEFINED, x[3], e; double d;
    x[0] = argc > 1 ? a[1] : JS_UNDEFINED;
    if (!JS_IsNumber(v)) { x[1] = JS_NewString(ctx, "of type number"); x[2] = v; e = e_arg(ctx, this_, 3, x, 0); JS_FreeValue(ctx, x[1]); return JS_IsException(e) ? e : JS_Throw(ctx, e); }
    JS_ToFloat64(ctx, &d, v);
    if (!(isfinite(d) && d == trunc(d))) { x[1] = JS_NewString(ctx, "an integer"); x[2] = v; e = e_range(ctx, this_, 3, x); JS_FreeValue(ctx, x[1]); return JS_IsException(e) ? e : JS_Throw(ctx, e); }
    return JS_DupValue(ctx, v);
}
static const JSCFunctionListEntry e_funcs[] = {
    JS_CFUNC_MAGIC_DEF("typed", 3, e_arg, 1), JS_CFUNC_DEF("make", 3, e_make), JS_CFUNC_MAGIC_DEF("arg", 3, e_arg, 0),
    JS_CFUNC_MAGIC_DEF("value", 3, e_value, 0), JS_CFUNC_MAGIC_DEF("property", 3, e_value, 1), JS_CFUNC_DEF("range", 3, e_range), JS_CFUNC_DEF("integer", 2, e_integer),
};

/* ---------- timers ---------- */

/* the context that follows the program (node:async_hooks) goes with each callback */
typedef struct Timer {
    JSValue fn, args, kept, stop;
    int id, gen; int64_t native; double ms;
    bool repeat, ref, dead, cleared, immediate, done;
} Timer;

static void timer_finalizer(JSRuntime *rt, JSValue v)
{
    JSClassID c; Timer *t = JS_GetAnyOpaque(v, &c);
    if (!t) return;
    JS_FreeValueRT(rt, t->fn); JS_FreeValueRT(rt, t->args); JS_FreeValueRT(rt, t->kept); JS_FreeValueRT(rt, t->stop); js_free_rt(rt, t);
}
static void timer_mark(JSRuntime *rt, JSValueConst v, JS_MarkFunc *mark_func)
{
    JSClassID c; Timer *t = JS_GetAnyOpaque(v, &c);
    if (!t) return;
    JS_MarkValue(rt, t->fn, mark_func); JS_MarkValue(rt, t->args, mark_func); JS_MarkValue(rt, t->kept, mark_func); JS_MarkValue(rt, t->stop, mark_func);
}
static Timer *timer_of(JSValueConst v, bool immediate) { return JS_GetOpaque(v, immediate ? immediate_class : timeout_class); }
static int timer_label(JSValueConst o, DynBuf *b)
{
    Timer *t;
    if ((t = timer_of(o, false))) { dbuf_printf(b, "Timeout (#%d%s)", t->id, t->repeat ? ", repeats" : ""); return 1; }
    if ((t = timer_of(o, true))) { dbuf_printf(b, "Immediate (#%d)", t->id); return 1; }
    return 0;
}
static void live_set(JSContext *ctx, int id, JSValueConst obj)
{
    for (int i = 0; i < host->nlive; i++) if (host->live[i].id == id) return;
    if (host->nlive == host->clive) { host->clive = host->clive ? 2 * host->clive : 16; host->live = realloc(host->live, host->clive * sizeof *host->live); }
    host->live[host->nlive].id = id; host->live[host->nlive].obj = JS_DupValue(ctx, obj); host->nlive++;
}
static void live_delete(JSContext *ctx, int id)
{
    for (int i = 0; i < host->nlive; i++) if (host->live[i].id == id) { JSValue o = host->live[i].obj; host->live[i] = host->live[--host->nlive]; JS_FreeValue(ctx, o); return; }
}
static JSValue live_get(JSContext *ctx, int id) { for (int i = 0; i < host->nlive; i++) if (host->live[i].id == id) return JS_DupValue(ctx, host->live[i].obj); return JS_UNDEFINED; }
static void native_stop(JSContext *ctx, int64_t id) { JSThreadState *ts = js_get_thread_state(JS_GetRuntime(ctx)); JSOSTimer *th = find_timer_by_id(ts, id); if (th) free_timer(JS_GetRuntime(ctx), th); }
static void native_ref(JSContext *ctx, int64_t id, bool on) { JSOSTimer *th = find_timer_by_id(js_get_thread_state(JS_GetRuntime(ctx)), id); if (th) th->unref = !on; }
static int64_t native_start(JSContext *ctx, JSValueConst fn, double ms, bool repeat, bool immediate)
{
    JSThreadState *ts = js_get_thread_state(JS_GetRuntime(ctx)); JSValue a[2], r; int64_t id;
    ts->can_js_os_poll = true;
    a[0] = (JSValue)fn; a[1] = JS_NewFloat64(ctx, ms);
    r = js_os_setTimeout(ctx, JS_UNDEFINED, 2, (JSValueConst *)a, repeat);
    if (JS_IsException(r)) return -1;
    JS_ToInt64(ctx, &id, r);
    if (immediate) list_entry(ts->os_timers.prev, JSOSTimer, link)->immediate = 1;
    return id;
}
/* calls fn with this and args, in the context kept when the timer was made */
static JSValue call_kept(JSContext *ctx, Timer *t, JSValueConst fn, JSValueConst self)
{
    JSValue old = JS_UNDEFINED, r, *argv = NULL; int64_t n = 0;
    if (!JS_IsUndefined(t->args)) { JS_GetLength(ctx, t->args, &n); argv = js_malloc(ctx, (n ? n : 1) * sizeof *argv); for (int64_t i = 0; i < n; i++) argv[i] = JS_GetPropertyInt64(ctx, t->args, i); }
    if (!JS_IsUndefined(t->kept)) { old = JS_GetAsyncContext(ctx); JS_SetAsyncContext(ctx, t->kept); }
    r = JS_Call(ctx, fn, self, n, (JSValueConst *)argv);
    if (!JS_IsUndefined(t->kept)) { JS_SetAsyncContext(ctx, old); JS_FreeValue(ctx, old); }
    for (int64_t i = 0; i < n; i++) JS_FreeValue(ctx, argv[i]);
    js_free(ctx, argv); return r;
}
static JSValue timeout_run(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv, int magic, JSValueConst *data)
{
    JSValue self = JS_DupValue(ctx, data[0]), r; Timer *t = timer_of(self, false); int gen;
    if (!t) { JS_FreeValue(ctx, self); return JS_UNDEFINED; }
    JS_ToInt32(ctx, &gen, data[1]);
    if (!t->repeat) live_delete(ctx, t->id);
    r = call_kept(ctx, t, t->fn, self);
    if (!t->repeat && t->gen == gen) t->dead = true;
    JS_FreeValue(ctx, self); return r;
}
/* named for JS_SetOwnErrorStack, so that error.stack leaves its frame out */
static JSValue host_function(JSContext *ctx, JSCFunctionData *fn, int n, JSValue *data)
{
    JSValue f = JS_NewCFunctionData(ctx, fn, 0, 0, n, (JSValueConst *)data);
    if (!JS_IsException(f)) JS_DefinePropertyValue(ctx, f, host->keys[K_NAME], JS_NewString(ctx, "wirch:timer"), JS_PROP_CONFIGURABLE);
    return f;
}
static int timeout_start(JSContext *ctx, JSValueConst self, Timer *t)
{
    JSValue data[2], fn;
    t->dead = false; t->gen++;
    data[0] = (JSValue)self; data[1] = JS_NewInt32(ctx, t->gen);
    fn = host_function(ctx, timeout_run, 2, data);
    if (JS_IsException(fn)) return -1;
    t->native = native_start(ctx, fn, t->ms, t->repeat, false); JS_FreeValue(ctx, fn);
    if (t->native < 0) return -1;
    if (!t->ref) native_ref(ctx, t->native, false);
    live_set(ctx, t->id, self);
    return 0;
}
static JSValue new_timer(JSContext *ctx, bool immediate, JSValueConst fn, int argc, JSValueConst *args)
{
    JSValue o = JS_NewObjectClass(ctx, immediate ? immediate_class : timeout_class); Timer *t;
    if (JS_IsException(o)) return o;
    if (!(t = js_mallocz(ctx, sizeof *t))) { JS_FreeValue(ctx, o); return JS_EXCEPTION; }
    t->fn = JS_DupValue(ctx, fn); t->args = JS_UNDEFINED; t->stop = JS_UNDEFINED; t->ref = true; t->id = ++host->ids; t->immediate = immediate;
    t->kept = JS_GetAsyncContext(ctx);
    if (argc > 0) { t->args = JS_NewArray(ctx); for (int i = 0; i < argc; i++) JS_SetPropertyUint32(ctx, t->args, i, JS_DupValue(ctx, args[i])); }
    JS_SetOpaque(o, t);
    return o;
}
static JSValue set_timer(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv, int repeat)
{
    const char *name = repeat ? "setInterval" : "setTimeout"; char m[64]; double ms = NAN; JSValue o; Timer *t;
    if (!argc) { snprintf(m, sizeof m, "%s requires 1 argument (a function)", name); return throw_bad(ctx, m); }
    if (!JS_IsFunction(ctx, argv[0])) { snprintf(m, sizeof m, "%s expects a function", name); return throw_bad(ctx, m); }
    if (argc > 1 && JS_ToFloat64(ctx, &ms, argv[1])) return JS_EXCEPTION;
    ms = trunc(ms); if (!(ms >= 1 && ms <= 2147483647)) ms = 1;
    o = new_timer(ctx, false, argv[0], argc - 2, argv + 2);
    if (JS_IsException(o)) return o;
    t = timer_of(o, false); t->ms = ms; t->repeat = repeat;
    if (timeout_start(ctx, o, t)) { JS_FreeValue(ctx, o); return JS_EXCEPTION; }
    return o;
}
static void timeout_close(JSContext *ctx, Timer *t) { native_stop(ctx, t->native); live_delete(ctx, t->id); t->dead = t->cleared = true; }
static JSValue clear_timer(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv)
{
    JSValueConst v = argc ? argv[0] : JS_UNDEFINED; Timer *t;
    if ((t = timer_of(v, false))) timeout_close(ctx, t);
    else if (JS_IsNumber(v) || JS_IsString(v)) {
        double d; JSValue o;
        if (JS_ToFloat64(ctx, &d, v)) return JS_EXCEPTION;
        if (d == (int)d && (o = live_get(ctx, (int)d), !JS_IsUndefined(o))) { if ((t = timer_of(o, false))) timeout_close(ctx, t); JS_FreeValue(ctx, o); }
    }
    return JS_UNDEFINED;
}
static JSValue timeout_method(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv, int magic)
{
    Timer *t = timer_of(this_, false);
    if (!t) return JS_ThrowTypeError(ctx, "Receiver must be an instance of class Timeout");
    switch (magic) {
    case 0: timeout_close(ctx, t); break;   /* close */
    case 1: if (t->cleared) break; native_stop(ctx, t->native); live_delete(ctx, t->id); if (timeout_start(ctx, this_, t)) return JS_EXCEPTION; break;   /* refresh */
    case 2: t->ref = true; native_ref(ctx, t->native, true); break;
    case 3: t->ref = false; native_ref(ctx, t->native, false); break;
    case 4: return JS_NewBool(ctx, t->ref && !t->dead);   /* hasRef */
    case 5: return JS_NewBool(ctx, t->dead);   /* _destroyed */
    case 6: return JS_NewInt32(ctx, t->id);   /* Symbol.toPrimitive */
    case 7: { DynBuf b; JSValue r; dbuf_init(&b); timer_label(this_, &b); r = JS_NewStringLen(ctx, (char *)b.buf, b.size); dbuf_free(&b); return r; }
    case 8: timeout_close(ctx, t); return JS_UNDEFINED;   /* Symbol.dispose */
    }
    return JS_DupValue(ctx, this_);
}
static JSValue immediate_run(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv, int magic, JSValueConst *data)
{
    JSValue self = JS_DupValue(ctx, data[0]), r = JS_UNDEFINED; Timer *t = timer_of(self, true);
    if (t && !JS_IsUndefined(t->fn)) {
        JSValue fn = t->fn; t->fn = JS_UNDEFINED;
        r = call_kept(ctx, t, fn, self);
        JS_FreeValue(ctx, fn); t->done = true;
    }
    JS_FreeValue(ctx, self); return r;
}
static void immediate_clear(JSContext *ctx, Timer *t)
{
    if (JS_IsUndefined(t->fn)) return;
    JS_FreeValue(ctx, t->fn); t->fn = JS_UNDEFINED; t->done = true; native_stop(ctx, t->native);
}
static JSValue set_immediate(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv)
{
    JSValue o, fn; Timer *t;
    if (!argc) return throw_bad(ctx, "setImmediate requires 1 argument (a function)");
    if (!JS_IsFunction(ctx, argv[0])) return throw_bad(ctx, "setImmediate expects a function");
    o = new_timer(ctx, true, argv[0], argc - 1, argv + 1);
    if (JS_IsException(o)) return o;
    t = timer_of(o, true);
    fn = host_function(ctx, immediate_run, 1, &o);
    t->native = JS_IsException(fn) ? -1 : native_start(ctx, fn, 1, false, true); JS_FreeValue(ctx, fn);
    if (t->native < 0) { JS_FreeValue(ctx, o); return JS_EXCEPTION; }
    return o;
}
static JSValue clear_immediate(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv)
{
    JSValueConst v = argc ? argv[0] : JS_UNDEFINED; Timer *t;
    if ((t = timer_of(v, true))) immediate_clear(ctx, t);
    else if (!JS_IsObject(v)) return clear_timer(ctx, this_, argc, argv);
    return JS_UNDEFINED;
}
static JSValue immediate_method(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv, int magic)
{
    Timer *t = timer_of(this_, true);
    if (!t) return JS_ThrowTypeError(ctx, "Receiver must be an instance of class Immediate");
    switch (magic) {
    case 2: t->ref = true; native_ref(ctx, t->native, true); break;
    case 3: t->ref = false; native_ref(ctx, t->native, false); break;
    case 4: return JS_NewBool(ctx, t->ref && !JS_IsUndefined(t->fn));
    case 5: return JS_NewBool(ctx, t->done);
    case 6: return JS_NewInt32(ctx, t->id);
    case 7: { DynBuf b; JSValue r; dbuf_init(&b); timer_label(this_, &b); r = JS_NewStringLen(ctx, (char *)b.buf, b.size); dbuf_free(&b); return r; }
    case 8: immediate_clear(ctx, t); return JS_UNDEFINED;
    }
    return JS_DupValue(ctx, this_);
}
static JSValue timeout_get(JSContext *ctx, JSValueConst this_, int magic) { return timeout_method(ctx, this_, 0, NULL, magic); }
static JSValue immediate_get(JSContext *ctx, JSValueConst this_, int magic) { return immediate_method(ctx, this_, 0, NULL, magic); }
static JSValue illegal(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv) { return JS_ThrowTypeError(ctx, "Illegal constructor"); }
static const JSCFunctionListEntry timeout_funcs[] = {
    JS_CFUNC_MAGIC_DEF("close", 0, timeout_method, 0), JS_CFUNC_MAGIC_DEF("refresh", 0, timeout_method, 1),
    JS_CGETSET_MAGIC_DEF("_destroyed", timeout_get, NULL, 5),
    JS_CFUNC_MAGIC_DEF("ref", 0, timeout_method, 2), JS_CFUNC_MAGIC_DEF("unref", 0, timeout_method, 3), JS_CFUNC_MAGIC_DEF("hasRef", 0, timeout_method, 4),
    JS_CFUNC_MAGIC_DEF("[Symbol.toPrimitive]", 0, timeout_method, 6), JS_CFUNC_MAGIC_DEF("label", 0, timeout_method, 7),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "Timeout", JS_PROP_CONFIGURABLE),
};
static const JSCFunctionListEntry immediate_funcs[] = {
    JS_CGETSET_MAGIC_DEF("_destroyed", immediate_get, NULL, 5),
    JS_CFUNC_MAGIC_DEF("hasRef", 0, immediate_method, 4), JS_CFUNC_MAGIC_DEF("ref", 0, immediate_method, 2), JS_CFUNC_MAGIC_DEF("unref", 0, immediate_method, 3),
    JS_CFUNC_MAGIC_DEF("[Symbol.toPrimitive]", 0, immediate_method, 6), JS_CFUNC_MAGIC_DEF("label", 0, immediate_method, 7),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "Immediate", JS_PROP_CONFIGURABLE),
};
static int timer_classes(JSContext *ctx)
{
    JSRuntime *rt = JS_GetRuntime(ctx); static const char *const names[2] = { "Timeout", "Immediate" };
    for (int k = 0; k < 2; k++) {
        JSClassID *id = k ? &immediate_class : &timeout_class; JSClassDef def = { names[k], .finalizer = timer_finalizer, .gc_mark = timer_mark }; JSValue proto, ctor;
        *id = 0; JS_NewClassID(rt, id);
        if (JS_NewClass(rt, *id, &def)) return -1;
        proto = JS_NewObject(ctx);
        JS_SetPropertyFunctionList(ctx, proto, k ? immediate_funcs : timeout_funcs, k ? countof(immediate_funcs) : countof(timeout_funcs));
        JS_DefinePropertyValue(ctx, proto, host->keys[K_DISPOSE], JS_NewCFunctionMagic(ctx, k ? immediate_method : timeout_method, "", 0, JS_CFUNC_generic_magic, 8), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);   /* named "", as in Bun */
        ctor = JS_NewCFunction2(ctx, illegal, names[k], 0, JS_CFUNC_constructor, 0);
        JS_SetConstructor(ctx, ctor, proto); JS_FreeValue(ctx, ctor);
        JS_SetClassProto(ctx, *id, proto);
    }
    return 0;
}

/* ---------- console ---------- */

static double now_ms(void) { return js__hrtime_ns() / 1e6; }
static JSValue con_log(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv, int magic) { return print_to(ctx, argc, argv, magic ? 2 : 1, magic == 2); }   /* 0: stdout; 1: warn; 2: error */
static JSValue con_clear(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv) { if (isatty(1)) host_write(1, "\x1b[2J\x1b[3J\x1b[H", 11); return JS_UNDEFINED; }
static JSValue con_dir(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv)
{
    JSValueConst o = argc > 1 ? argv[1] : JS_UNDEFINED; double depth = 2; int was; DynBuf b; int r;
    if (!argc) return JS_UNDEFINED;
    was = host->paints[1]; painted(1); was = host->paints[1];
    if (!JS_IsUndefined(o) && !JS_IsNull(o)) {
        JSValue d = JS_GetPropertyStr(ctx, o, "depth"), c;
        if (JS_IsException(d)) return d;
        if (JS_IsNull(d)) depth = INFINITY;
        else if (JS_IsNumber(d)) { JS_ToFloat64(ctx, &depth, d); depth = trunc(depth); if (depth != depth) depth = 0; if (depth < 0) depth = 0; }
        JS_FreeValue(ctx, d);
        c = JS_GetPropertyStr(ctx, o, "colors");
        if (JS_IsException(c)) return c;
        if (!JS_IsUndefined(c)) host->paints[1] = JS_ToBool(ctx, c);
        JS_FreeValue(ctx, c);
    }
    host->next_depth = depth; dbuf_init(&b);
    r = format(ctx, &b, 1, argv, 1, false);
    host->next_depth = 2; host->paints[1] = was;
    if (r) { dbuf_free(&b); return JS_EXCEPTION; }
    emit(1, &b); dbuf_free(&b); return JS_UNDEFINED;
}
static JSValue con_dirxml(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv) { return argc ? print_to(ctx, argc, argv, 1, false) : JS_UNDEFINED; }
static JSValue con_table(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv)
{
    JSValueConst data = argc ? argv[0] : JS_UNDEFINED, cols = argc > 1 ? argv[1] : JS_UNDEFINED; DynBuf b;
    if (!JS_IsUndefined(cols) && !JS_IsArray(cols)) return JS_ThrowTypeError(ctx, "The \"properties\" argument must be an instance of Array.");
    if (!JS_IsObject(data)) return print_to(ctx, 1, &data, 1, false);
    dbuf_init(&b);
    if (table_text(ctx, &b, data, cols, painted(1))) { dbuf_free(&b); return JS_EXCEPTION; }
    emit(1, &b); dbuf_free(&b); return JS_UNDEFINED;
}
/* the frames above the caller, as console.trace shows them */
static int pile(JSContext *ctx, DynBuf *b)
{
    JSValue e = JS_NewObject(ctx), err = JS_GetPropertyStr(ctx, host->global, "Error"), cap = JS_GetPropertyStr(ctx, err, "captureStackTrace"), r, st; Strs fr = { 0 }; int ret = -1;
    r = JS_Call(ctx, cap, err, 1, (JSValueConst *)&e);
    if (JS_IsException(r)) goto done;
    JS_FreeValue(ctx, r);
    st = JS_GetProperty(ctx, e, host->keys[K_STACK]);
    if (JS_IsString(st)) { size_t n; const char *s = cstr(ctx, st, &n); if (s) { frames_of(s, n, &fr); JS_FreeCString(ctx, s); } }
    JS_FreeValue(ctx, st);
    for (int i = 0; i < fr.n; i++) { if (painted(1)) paint_frame(fr.v[i].s, fr.v[i].n, b); else { put(b, "      at "); puts_n(b, fr.v[i].s, fr.v[i].n); } dbuf_putc(b, '\n'); }
    ret = 0;
done:
    strs_free(&fr); JS_FreeValue(ctx, e); JS_FreeValue(ctx, err); JS_FreeValue(ctx, cap); return ret;
}
static JSValue con_trace(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv)
{
    DynBuf b; dbuf_init(&b);
    if ((argc && format(ctx, &b, argc, argv, 1, false)) || pile(ctx, &b)) { dbuf_free(&b); return JS_EXCEPTION; }
    emit(1, &b); dbuf_free(&b); return JS_UNDEFINED;
}
static JSValue con_assert(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv)
{
    if (argc && JS_ToBool(ctx, argv[0])) return JS_UNDEFINED;
    if (argc > 1) return print_to(ctx, argc - 1, argv + 1, 2, true);
    { JSValue m = JS_NewString(ctx, "Assertion failed"), r = print_to(ctx, 1, (JSValueConst *)&m, 2, true); JS_FreeValue(ctx, m); return r; }
}
/* the label of count and time: "default" when there is none */
static char *label_of(JSContext *ctx, int argc, JSValueConst *argv, size_t *n)
{
    JSValueConst l = argc ? argv[0] : JS_UNDEFINED; const char *s; char *r;
    if (JS_IsUndefined(l)) { *n = 7; return strdup("default"); }
    if (JS_IsSymbol(l)) { JS_ThrowTypeError(ctx, "Cannot convert a symbol to a string"); return NULL; }
    if (!(s = cstr(ctx, l, n))) return NULL;
    r = malloc(*n + 1); memcpy(r, s, *n); r[*n] = 0; JS_FreeCString(ctx, s); return r;
}
static Label **label_find(Label **list, const char *s, size_t n) { for (; *list; list = &(*list)->next) if ((*list)->len == n && !memcmp((*list)->text, s, n)) return list; return list; }
static void label_drop(Label **at) { Label *l = *at; if (!l) return; *at = l->next; free(l->text); free(l); }
static Label *label_add(Label **list, char *s, size_t n, double v) { Label *l = calloc(1, sizeof *l); l->text = s; l->len = n; l->value = v; l->next = *list; *list = l; return l; }
static JSValue con_count(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv, int magic)   /* 0: count; 1: countReset; 2: profile and profileEnd */
{
    size_t n; char *l = label_of(ctx, argc, argv, &n); Label **at; DynBuf b;
    if (!l) return JS_EXCEPTION;
    if (magic == 2) { free(l); return JS_UNDEFINED; }
    at = label_find(&host->counts, l, n);
    if (magic == 1) { label_drop(at); free(l); return JS_UNDEFINED; }
    if (*at) { (*at)->value++; free(l); } else { label_add(&host->counts, l, n, 1); at = &host->counts; }
    dbuf_init(&b);
    if (painted(1)) { put(&b, "\x1b[0m"); puts_n(&b, (*at)->text, (*at)->len); dbuf_printf(&b, "\x1b[2m: \x1b[0m\x1b[33m%.0f\x1b[0m\n", (*at)->value); }
    else { puts_n(&b, (*at)->text, (*at)->len); dbuf_printf(&b, ": %.0f\n", (*at)->value); }
    emit(1, &b); dbuf_free(&b); return JS_UNDEFINED;
}
static void spent(DynBuf *b, double start)
{
    double d = now_ms() - start; char t[64];
    if (d < 1000) snprintf(t, sizeof t, "%.2fms", d); else snprintf(t, sizeof t, "%.2fs", d / 1000);
    if (painted(2)) dbuf_printf(b, "\x1b[0m\x1b[2m[\x1b[1m%s\x1b[0m\x1b[2m]\x1b[0m", t); else dbuf_printf(b, "[%s]", t);
}
static JSValue con_time(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv, int magic)   /* 0: time; 1: timeEnd; 2: timeLog */
{
    size_t n; char *l = label_of(ctx, argc, argv, &n); Label **at; DynBuf b;
    if (!l) return JS_EXCEPTION;
    at = label_find(&host->times, l, n);
    if (magic == 0) { if (!*at) label_add(&host->times, l, n, now_ms()); else free(l); return JS_UNDEFINED; }
    if (!*at) { free(l); return JS_UNDEFINED; }
    dbuf_init(&b); spent(&b, (*at)->value); dbuf_putc(&b, ' '); puts_n(&b, l, n);
    if (magic == 2 && argc > 1) {
        DynBuf m; size_t i = 0, w; dbuf_init(&m);
        if (format(ctx, &m, argc - 1, argv + 1, 2, false)) { dbuf_free(&m); dbuf_free(&b); free(l); return JS_EXCEPTION; }
        while (i < m.size && white_at((char *)m.buf, m.size, i, &w)) i += w;
        dbuf_putc(&b, ' '); puts_n(&b, (char *)m.buf + i, m.size - i); dbuf_free(&m);
    } else dbuf_putc(&b, '\n');
    if (magic == 1) label_drop(at);
    emit(2, &b); dbuf_free(&b); free(l); return JS_UNDEFINED;
}
/* the bytes of a view; a detached DataView, or one out of bounds after a resize, counts as empty */
static JSValue raw_view(JSContext *ctx, JSValueConst v)
{
    JSValue buf = JS_GetPropertyStr(ctx, v, "buffer"), det, ctor = JS_GetPropertyStr(ctx, host->global, "Uint8Array"), r, a[3]; double at = 0, n = 0;
    if (JS_IsException(buf)) { JS_FreeValue(ctx, ctor); return buf; }
    det = JS_GetPropertyStr(ctx, buf, "detached");
    if (JS_ToBool(ctx, det)) { JS_FreeValue(ctx, det); JS_FreeValue(ctx, buf); r = JS_CallConstructor(ctx, ctor, 0, NULL); JS_FreeValue(ctx, ctor); return r; }
    JS_FreeValue(ctx, det);
    {
        JSValue bl = JS_GetPropertyStr(ctx, v, "byteLength"), bo;
        if (JS_IsException(bl)) { JS_FreeValue(ctx, JS_GetException(ctx)); JS_FreeValue(ctx, buf); r = JS_CallConstructor(ctx, ctor, 0, NULL); JS_FreeValue(ctx, ctor); return r; }
        bo = JS_GetPropertyStr(ctx, v, "byteOffset");
        if (JS_IsException(bo)) { JS_FreeValue(ctx, JS_GetException(ctx)); JS_FreeValue(ctx, bl); JS_FreeValue(ctx, buf); r = JS_CallConstructor(ctx, ctor, 0, NULL); JS_FreeValue(ctx, ctor); return r; }
        JS_ToFloat64(ctx, &n, bl); JS_ToFloat64(ctx, &at, bo); JS_FreeValue(ctx, bl); JS_FreeValue(ctx, bo);
    }
    a[0] = buf; a[1] = JS_NewFloat64(ctx, at); a[2] = JS_NewFloat64(ctx, n);
    r = JS_CallConstructor(ctx, ctor, 3, (JSValueConst *)a);
    JS_FreeValue(ctx, buf); JS_FreeValue(ctx, ctor); return r;
}
static JSValue con_write(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv)
{
    int64_t total = 0;
    for (int i = 0; i < argc; i++) {
        JSValueConst v = argv[i]; char k[48]; class_of(ctx, v, k);
        if (JS_IsObject(v) && (is_typed(k) || !strcmp(k, "DataView") || !strcmp(k, "ArrayBuffer"))) {
            JSValue u; size_t n; uint8_t *p;
            if (!strcmp(k, "ArrayBuffer")) { JSValue ctor = JS_GetPropertyStr(ctx, host->global, "Uint8Array"); u = JS_CallConstructor(ctx, ctor, 1, &v); JS_FreeValue(ctx, ctor); }
            else u = raw_view(ctx, v);
            if (JS_IsException(u)) return u;
            p = JS_GetUint8Array(ctx, &n, u);
            if (p && n) { fflush(stdout); fwrite(p, 1, n, stdout); fflush(stdout); }
            total += n; JS_FreeValue(ctx, u);
        } else {
            DynBuf b; dbuf_init(&b);
            if (text_of(ctx, &b, v)) { dbuf_free(&b); return JS_EXCEPTION; }
            total += b.size; emit(1, &b); dbuf_free(&b);
        }
    }
    return JS_NewInt64(ctx, total);
}
static JSValue con_group(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv, int magic)
{
    if (magic) { if (host->group) host->group--; return JS_UNDEFINED; }
    if (argc && JS_IsException(print_to(ctx, argc, argv, 1, false))) return JS_EXCEPTION;
    host->group++; return JS_UNDEFINED;
}
static JSValue con_nothing(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv) { return JS_UNDEFINED; }

/* for await (const line of console): the lines of the standard input */
typedef struct { DynBuf pending; bool eof, any, finished; } Input;
static void input_finalizer(JSRuntime *rt, JSValue v) { JSClassID c; Input *in = JS_GetAnyOpaque(v, &c); if (in) { dbuf_free(&in->pending); free(in); } }
static JSValue input_next(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv, int magic)   /* 1: return */
{
    Input *in = JS_GetOpaque2(ctx, this_, input_class); JSValue res, fns[2], promise, r; uint8_t *nl;
    if (!in) return JS_EXCEPTION;
    res = JS_NewObject(ctx);
    for (;;) {
        if (in->finished || magic) { in->finished = true; JS_SetPropertyStr(ctx, res, "value", JS_UNDEFINED); JS_SetPropertyStr(ctx, res, "done", JS_TRUE); break; }
        if (in->pending.size && (nl = memchr(in->pending.buf, '\n', in->pending.size))) {
            size_t k = nl - in->pending.buf, e = k > 0 && in->pending.buf[k - 1] == '\r' ? k - 1 : k;
            JS_SetPropertyStr(ctx, res, "value", JS_NewStringLen(ctx, (char *)in->pending.buf, e)); JS_SetPropertyStr(ctx, res, "done", JS_FALSE);
            memmove(in->pending.buf, nl + 1, in->pending.size - k - 1); in->pending.size -= k + 1; break;
        }
        if (in->eof) {
            if (in->any) { JS_SetPropertyStr(ctx, res, "value", JS_NewStringLen(ctx, (char *)in->pending.buf, in->pending.size)); JS_SetPropertyStr(ctx, res, "done", JS_FALSE); in->finished = true; break; }
            in->finished = true; continue;
        }
        { char chunk[4096]; size_t n = fread(chunk, 1, sizeof chunk, stdin); if (n) { in->any = true; dbuf_put(&in->pending, (uint8_t *)chunk, n); } else in->eof = true; }
    }
    promise = JS_NewPromiseCapability(ctx, fns);
    r = JS_Call(ctx, fns[0], JS_UNDEFINED, 1, (JSValueConst *)&res);
    JS_FreeValue(ctx, r); JS_FreeValue(ctx, res); JS_FreeValue(ctx, fns[0]); JS_FreeValue(ctx, fns[1]);
    return promise;
}
static JSValue input_self(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv) { return JS_DupValue(ctx, this_); }
static const JSCFunctionListEntry input_funcs[] = {
    JS_CFUNC_MAGIC_DEF("next", 0, input_next, 0), JS_CFUNC_MAGIC_DEF("return", 0, input_next, 1), JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, input_self),
};
static JSValue con_lines(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *argv)
{
    JSRuntime *rt = JS_GetRuntime(ctx); JSValue it; Input *in;
    if (!input_class) {
        JS_NewClassID(rt, &input_class);
        JSClassDef def = { "Console Lines", .finalizer = input_finalizer }; JSValue proto;
        if (JS_NewClass(rt, input_class, &def)) return JS_EXCEPTION;
        proto = JS_NewObject(ctx); JS_SetPropertyFunctionList(ctx, proto, input_funcs, countof(input_funcs)); JS_SetClassProto(ctx, input_class, proto);
    }
    it = JS_NewObjectClass(ctx, input_class);
    if (JS_IsException(it)) return it;
    in = calloc(1, sizeof *in); dbuf_init(&in->pending); JS_SetOpaque(it, in);
    return it;
}

#define CON_FUNC(name, length, fn) { name, JS_PROP_C_W_E, JS_DEF_CFUNC, 0, { .func = { length, JS_CFUNC_generic, { .generic = fn } } } }
#define CON_MAGIC(name, length, fn, magic) { name, JS_PROP_C_W_E, JS_DEF_CFUNC, magic, { .func = { length, JS_CFUNC_generic_magic, { .generic_magic = fn } } } }
static const JSCFunctionListEntry con_funcs[] = {
    CON_MAGIC("debug", 0, con_log, 0), CON_MAGIC("error", 0, con_log, 2), CON_MAGIC("log", 0, con_log, 0), CON_MAGIC("info", 0, con_log, 0), CON_MAGIC("warn", 0, con_log, 1),
    CON_FUNC("clear", 0, con_clear), CON_FUNC("dir", 2, con_dir), CON_FUNC("dirxml", 0, con_dirxml), CON_FUNC("table", 2, con_table), CON_FUNC("trace", 0, con_trace),
    CON_FUNC("assert", 1, con_assert), CON_MAGIC("count", 0, con_count, 0), CON_MAGIC("countReset", 0, con_count, 1), CON_MAGIC("profile", 1, con_count, 2), CON_MAGIC("profileEnd", 1, con_count, 2),
    CON_MAGIC("time", 0, con_time, 0), CON_MAGIC("timeEnd", 0, con_time, 1), CON_MAGIC("timeLog", 0, con_time, 2), CON_FUNC("write", 0, con_write),
    CON_FUNC("[Symbol.asyncIterator]", 0, con_lines), CON_FUNC("timeStamp", 0, con_nothing), CON_FUNC("takeHeapSnapshot", 0, con_nothing),
    CON_MAGIC("group", 0, con_group, 0), CON_MAGIC("groupEnd", 0, con_group, 1), CON_MAGIC("groupCollapsed", 0, con_group, 0),
    CON_FUNC("record", 0, con_nothing), CON_FUNC("recordEnd", 0, con_nothing), CON_FUNC("screenshot", 0, con_nothing),
};
#define G_FUNC(name, fn) { name, JS_PROP_C_W_E, JS_DEF_CFUNC, 0, { .func = { 1, JS_CFUNC_generic, { .generic = fn } } } }
#define G_MAGIC(name, fn, magic) { name, JS_PROP_C_W_E, JS_DEF_CFUNC, magic, { .func = { 1, JS_CFUNC_generic_magic, { .generic_magic = fn } } } }
static const JSCFunctionListEntry global_funcs[] = {
    G_MAGIC("setTimeout", set_timer, 0), G_MAGIC("setInterval", set_timer, 1), G_FUNC("clearTimeout", clear_timer), G_FUNC("clearInterval", clear_timer),
    G_FUNC("clearImmediate", clear_immediate), G_FUNC("setImmediate", set_immediate),
};

/* ---------- what console.js and inspect.js take from the host ---------- */

static JSValue n_write(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    int fd = 1; DynBuf b;
    if (JS_ToInt32(ctx, &fd, argc ? a[0] : JS_UNDEFINED)) return JS_EXCEPTION;
    dbuf_init(&b); if (text_of(ctx, &b, argc > 1 ? a[1] : JS_UNDEFINED)) { dbuf_free(&b); return JS_EXCEPTION; }
    emit(fd == 2 ? 2 : 1, &b); dbuf_free(&b); return JS_UNDEFINED;
}
static JSValue n_now(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return JS_NewFloat64(ctx, now_ms()); }
static JSValue n_class(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { char k[48]; class_of(ctx, argc ? a[0] : JS_UNDEFINED, k); return JS_NewString(ctx, k); }
static JSValue n_target(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return proxy_target(ctx, a[0], argc > 1 && JS_ToBool(ctx, a[1])); }   /* null: revoked */
static JSValue n_iterator_rest(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return argc > 1 ? JS_NewBool(ctx, JS_IsPairIterator(a[0])) : JS_PreviewMapIterator(ctx, a[0], false); }
static JSValue n_promise(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return JS_NewInt32(ctx, JS_PromiseState(ctx, a[0])); }
static JSValue n_promise_result(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return JS_PromiseResult(ctx, a[0]); }
static JSValue n_width(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    size_t n; const char *s = cstr(ctx, argc ? a[0] : JS_UNDEFINED, &n); int64_t w;
    if (!s) return JS_EXCEPTION;
    w = text_width(s, n); JS_FreeCString(ctx, s); return JS_NewInt64(ctx, w);
}
static JSValue n_inspector(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return host_inspector(ctx); }
static JSValue n_raw(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return raw_view(ctx, a[0]); }
static JSValue n_error_stack(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    int dom = JS_IsInstanceOf(ctx, a[0], host->dom_ctor);
    if (dom < 0) return JS_EXCEPTION;
    return dom ? JS_Call(ctx, host->err_text, a[0], 0, NULL) : JS_DupValue(ctx, argc > 1 ? a[1] : JS_UNDEFINED);
}
static const JSCFunctionListEntry natives[] = {
    JS_CFUNC_DEF("write", 2, n_write), JS_CFUNC_DEF("now", 0, n_now), JS_CFUNC_DEF("classOf", 1, n_class), JS_CFUNC_DEF("proxyTarget", 1, n_target),
    JS_CFUNC_DEF("iteratorRest", 1, n_iterator_rest), JS_CFUNC_DEF("takeIterator", 1, n_iterator_rest), JS_CFUNC_DEF("promiseState", 1, n_promise), JS_CFUNC_DEF("promiseResult", 1, n_promise_result),
    JS_CFUNC_DEF("textWidth", 1, n_width), JS_CFUNC_DEF("inspector", 0, n_inspector), JS_CFUNC_DEF("raw", 1, n_raw), JS_CFUNC_DEF("errorStack", 2, n_error_stack),
    JS_OBJECT_DEF("E", e_funcs, countof(e_funcs), JS_PROP_C_W_E),
};
static JSValue load_embedded(JSContext *ctx, bool console);
static JSValue host_natives(JSContext *ctx)
{
    if (JS_IsUndefined(host->natives)) {
        host->natives = JS_NewObject(ctx);
        JS_SetPropertyFunctionList(ctx, host->natives, natives, countof(natives));
    }
    return JS_DupValue(ctx, host->natives);
}
static JSValue host_inspector(JSContext *ctx)   /* util.inspect: inspect.js, at its first use */
{
    if (JS_IsUndefined(host->inspector)) {
        JSValue f = load_embedded(ctx, false), a[2], r;
        if (JS_IsException(f)) return f;
        a[0] = host_natives(ctx); a[1] = JS_DupValue(ctx, host->global);
        r = JS_Call(ctx, f, JS_UNDEFINED, 2, (JSValueConst *)a);
        JS_FreeValue(ctx, a[0]); JS_FreeValue(ctx, a[1]); JS_FreeValue(ctx, f);
        if (JS_IsException(r)) return r;
        host->inspector = r;
    }
    return JS_DupValue(ctx, host->inspector);
}
static JSValue console_ctor(JSContext *ctx)   /* console.Console: console.js, at its first use */
{
    JSValue f = load_embedded(ctx, true), a[3], r;
    if (JS_IsException(f)) return f;
    a[0] = host_natives(ctx); a[1] = JS_DupValue(ctx, host->global); a[2] = JS_DupValue(ctx, host->con);
    r = JS_Call(ctx, f, JS_UNDEFINED, 3, (JSValueConst *)a);
    for (int i = 0; i < 3; i++) JS_FreeValue(ctx, a[i]);
    JS_FreeValue(ctx, f); return r;
}

/* ---------- start and end ---------- */

static JSValue get_path(JSContext *ctx, JSValueConst o, const char *a, const char *b)
{
    JSValue x = JS_GetPropertyStr(ctx, o, a), y;
    if (!b || !JS_IsObject(x)) return x;
    y = JS_GetPropertyStr(ctx, x, b); JS_FreeValue(ctx, x); return y;
}
int qjs_base(JSContext *ctx)
{
    JSValue g = JS_GetGlobalObject(ctx), v, sym, fp; JSPropertyDescriptor d; int i;
    Host *h = calloc(1, sizeof *h);
    if (!h) return -1;
    host = h; h->ctx = ctx; h->next_depth = 2; h->paints[0] = h->paints[1] = h->paints[2] = -1; h->global = g;
    for (i = 0; i < K_NAME + 15; i++) h->keys[i] = JS_NewAtom(ctx, key_names[i]);
    sym = JS_GetPropertyStr(ctx, g, "Symbol");
    { static const char *const wk[] = { "toStringTag", NULL, "dispose", "toPrimitive", "iterator", "asyncIterator" };
      for (i = 0; i < 6; i++) { v = i == 1 ? JS_NewSymbol(ctx, "nodejs.util.inspect.custom", true) : JS_GetPropertyStr(ctx, sym, wk[i]); h->keys[K_TAG + i] = JS_ValueToAtom(ctx, v); JS_FreeValue(ctx, v); } }
    h->keys[K_NEXT] = JS_NewAtom(ctx, "next"); h->keys[K_DONE] = JS_NewAtom(ctx, "done"); h->keys[K_VALUE] = JS_NewAtom(ctx, "value"); h->keys[K_RETURN] = JS_NewAtom(ctx, "return");
    fp = JS_GetFunctionProto(ctx); h->fn_text = JS_GetPropertyStr(ctx, fp, "toString"); JS_FreeValue(ctx, fp);
#define KEEP(field, cls, name) do { JSValue c = JS_GetPropertyStr(ctx, g, cls); h->field = get_path(ctx, c, "prototype", name); JS_FreeValue(ctx, c); } while (0)
    KEEP(err_text, "Error", "toString"); KEEP(date_iso, "Date", "toISOString"); KEEP(date_time, "Date", "getTime"); KEEP(re_text, "RegExp", "toString");
    KEEP(bool_value, "Boolean", "valueOf"); KEEP(str_value, "String", "valueOf"); KEEP(map_each, "Map", "forEach"); KEEP(set_each, "Set", "forEach");
    KEEP(iter_proto, "Iterator", NULL); KEEP(dom_proto, "DOMException", NULL);
#undef KEEP
    h->obj_proto = get_path(ctx, g, "Object", "prototype"); h->dom_ctor = JS_GetPropertyStr(ctx, g, "DOMException"); h->promise_ctor = JS_GetPropertyStr(ctx, g, "Promise");
    { JSValue sp = JS_GetPropertyStr(ctx, sym, "prototype"); JSAtom da = JS_NewAtom(ctx, "description"); int got = own_desc(ctx, sp, da, &d); JS_FreeAtom(ctx, da); if (got > 0) { h->sym_describe = JS_DupValue(ctx, d.getter); free_desc(ctx, &d); } else h->sym_describe = JS_UNDEFINED; JS_FreeValue(ctx, sp); }
    JS_FreeValue(ctx, sym);
    h->natives = h->inspector = h->temporals = h->error_protos = JS_UNDEFINED; h->json = JS_UNDEFINED; h->trace = JS_UNDEFINED;
    { const char *e; if ((e = getenv("FORCE_COLOR"))) { h->have_force = true; h->env_force = strdup(e); } if ((e = getenv("NO_COLOR"))) { h->have_no = true; h->env_no = strdup(e); } if ((e = getenv("TERM"))) { h->have_term = true; h->env_term = strdup(e); } }
    { char cwd[4096]; if (getcwd(cwd, sizeof cwd)) h->cwd = strdup(cwd); }
    { JSValue ep = get_path(ctx, g, "Error", "prototype"); JSAtom st = JS_NewAtom(ctx, "stack"); JS_DeleteProperty(ctx, ep, st, 0); JS_FreeAtom(ctx, st); JS_FreeValue(ctx, ep); }   /* it is a property of each error, as in Bun */
    JS_SetOwnErrorStack(JS_GetRuntime(ctx), "wirch:");   /* error.stack as in Bun; --test262 does not come through here */
    if (timer_classes(ctx)) return -1;
    h->con = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, h->con, con_funcs, countof(con_funcs));
    JS_DefinePropertyLazy(ctx, h->con, "Console", console_ctor, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, g, "console", JS_DupValue(ctx, h->con), JS_PROP_C_W_E);
    JS_SetPropertyFunctionList(ctx, g, global_funcs, countof(global_funcs));
    return 0;
}
/* before the context goes: what the host holds */
void qjs_base_free(JSContext *ctx)
{
    Host *h = host; int i;
    if (!h || h->ctx != ctx) return;
    for (i = 0; i < K_COUNT; i++) JS_FreeAtom(ctx, h->keys[i]);
    JSValue *vals[] = { &h->fn_text, &h->err_text, &h->date_iso, &h->date_time, &h->re_text, &h->sym_describe, &h->bool_value, &h->str_value, &h->map_each, &h->set_each,
                        &h->obj_proto, &h->dom_ctor, &h->dom_proto, &h->iter_proto, &h->promise_ctor, &h->json, &h->global, &h->con, &h->trace, &h->natives, &h->inspector, &h->temporals, &h->error_protos };
    for (i = 0; i < (int)countof(vals); i++) JS_FreeValue(ctx, *vals[i]);
    for (i = 0; i < h->nlive; i++) JS_FreeValue(ctx, h->live[i].obj);
    free(h->live);
    while (h->counts) label_drop(&h->counts);
    while (h->times) label_drop(&h->times);
    for (i = 0; i < h->ntexts; i++) { free(h->texts[i].file); free(h->texts[i].text); free(h->texts[i].starts); }
    free(h->env_force); free(h->env_no); free(h->env_term); free(h->cwd); free(h);
    host = NULL;
}

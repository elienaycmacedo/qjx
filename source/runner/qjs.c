/* The Wirch command line (wirch): the qjs.c of quickjs-ng with TypeScript, JSX, Intl, Temporal, --test262 and its own -c and -i. */
/*
 * QuickJS stand alone interpreter
 *
 * Copyright (c) 2017-2021 Fabrice Bellard
 * Copyright (c) 2017-2021 Charlie Gordon
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <inttypes.h>
#include <string.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>

#include <sys/stat.h>

#include "cutils.h"
#include "wirch.h"
#include "quickjs-libc.h"
#include "host.h"
#include "paths.h"
#include "tsconfig.h"

#ifdef QJS_USE_MIMALLOC
#include <mimalloc.h>
#endif

void help(int exit_status);
int qjs_lang;                /* --ts and --jsx */
void *qjs_test;              /* the $262 object, only with --test262 */
bool qjs_pure;               /* a context with only the language */
_Thread_local JSContext *qjs_ctx;
JSValue qjs_await(JSContext *ctx, JSValue promise);

static const uint8_t repl_code[] = {
#embed "repl.qbc"
};

#if defined(EMSCRIPTEN) || defined(__wasi__)
#define emscripten_or_wasi 1
#else
#define emscripten_or_wasi 0
#endif

static int qjs__argc;
static char **qjs__argv;

/* On Windows a path may come with '\'; the engine resolves relative imports by '/'. */
static char *slashes(char *path)
{
#ifdef _WIN32
    for (char *p = path; *p; p++)
        if (*p == '\\')
            *p = '/';
#endif
    return path;
}

/* How much of the main thread's stack JS may use. */
#ifdef _WIN32
#include <windows.h>
#include <io.h>
static int64_t stack_room(void)
{
    ULONG_PTR low, high;
    GetCurrentThreadStackLimits(&low, &high);
    return (int64_t)(high - low) * 3 / 4;
}
/* Text goes out and comes in as UTF-8, and interactive mode changes the console; restores it as it was. */
static DWORD console_mode[2];
static UINT console_cp[2];
static void restore_console(void)
{
    if (console_cp[0]) {
        SetConsoleCP(console_cp[0]);
        SetConsoleOutputCP(console_cp[1]);
    }
    for (int i = 0; i < 2; i++)
        if (console_mode[i])
            SetConsoleMode(GetStdHandle(i ? STD_OUTPUT_HANDLE : STD_INPUT_HANDLE), console_mode[i]);
}
static void save_console(void)
{
    for (int i = 0; i < 2; i++)
        if (!GetConsoleMode(GetStdHandle(i ? STD_OUTPUT_HANDLE : STD_INPUT_HANDLE), &console_mode[i]))
            console_mode[i] = 0;
    if (console_mode[0] || console_mode[1]) {
        console_cp[0] = GetConsoleCP();
        console_cp[1] = GetConsoleOutputCP();
        SetConsoleCP(CP_UTF8);
        SetConsoleOutputCP(CP_UTF8);
    }
    atexit(restore_console);
}
#else
#include <sys/resource.h>
#include <sys/stat.h>
static int64_t stack_room(void)
{
    struct rlimit r;
    if (getrlimit(RLIMIT_STACK, &r) || r.rlim_cur == RLIM_INFINITY || r.rlim_cur > 64 << 20)
        return 6 << 20;
    return r.rlim_cur > 2 << 20 ? (int64_t)r.rlim_cur * 3 / 4 : -1;
}
#endif

static int realm_intrinsics(JSContext *realm, void *opaque)
{
    return core_intrinsics(realm) ? -1 : 0;
}

// --- Modules stored inside the executable (-c) ---
// At the end of the file: the modules, their size (u32) and the magic. The last one is the main one.
// Each one: type (0 bytecode; 1 json, 2 text, 3 bytes: the file as is), name length, data length, name with \0, data.
enum { CODE, RAW_JSON, RAW_TEXT, RAW_BYTES };
typedef struct { int raw; const char *name; const uint8_t *data; uint32_t size; } Packed;
static Packed *packed;
static int packed_count;
static DynBuf *packing;      /* only during -c */
static int pack_type;        /* that of the file the loader is reading */
static bool linking;         /* has moved on from the main source to its imports */
/* the name in usage and error messages */
#if defined(WIRCH_PROG_NAME)
#define PROG_NAME WIRCH_PROG_NAME
#else
#define PROG_NAME "wirch"
#endif

static const char bundle_magic[] = "wirchbd1";
#define BUNDLE_TRAILER 12

static uint32_t get_u32le(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}
static void pack(int raw, const char *name, const uint8_t *data, size_t size)
{
    uint32_t n = strlen(name) + 1;
    uint8_t h[9] = { raw, n, n >> 8, n >> 16, n >> 24, size, size >> 8, size >> 16, size >> 24 };
    dbuf_put(packing, h, sizeof h);
    dbuf_put(packing, (const uint8_t *)name, n);
    dbuf_put(packing, data, size);
}
/* 1 if 'exe' carries a program, 0 if not, -1 if it is corrupt */
static int load_bundle(const char *exe)
{
    uint8_t t[BUNDLE_TRAILER], *buf;
    uint32_t size, pos = 0;
    FILE *f = fopen(exe, "rb");

    if (!f)
        return 0;
    if (fseek(f, -BUNDLE_TRAILER, SEEK_END) || fread(t, 1, sizeof t, f) != sizeof t || memcmp(t + 4, bundle_magic, 8)) {
        fclose(f);
        return 0;
    }
    size = get_u32le(t);
    buf = size && size < INT32_MAX - BUNDLE_TRAILER ? malloc(size) : NULL;
    if (!buf || fseek(f, -(long)(size + BUNDLE_TRAILER), SEEK_END) || fread(buf, 1, size, f) != size) {
        fclose(f);
        return -1;
    }
    fclose(f);
    while (pos < size) {
        uint32_t n, m;
        Packed *p;
        if (size - pos < 9)
            return -1;
        n = get_u32le(buf + pos + 1);
        m = get_u32le(buf + pos + 5);
        if (!n || n > size - pos - 9 || m > size - pos - 9 - n || buf[pos + 9 + n - 1])
            return -1;
        if (!(p = realloc(packed, (packed_count + 1) * sizeof *p)))
            return -1;
        packed = p;
        packed[packed_count++] = (Packed){ buf[pos], (char *)buf + pos + 9, buf + pos + 9 + n, m };
        pos += 9 + n + m;
    }
    return 1;
}
static const Packed *find_packed(const char *name)
{
    for (int i = 0; i < packed_count; i++)
        if (!strcmp(packed[i].name, name))
            return &packed[i];
    return NULL;
}
static uint8_t *load_packed(JSContext *ctx, size_t *size, const char *name)
{
    const Packed *p = find_packed(name);
    uint8_t *b = js_malloc(ctx, p->size + 1);
    if (b) {
        memcpy(b, p->data, p->size);
        b[*size = p->size] = 0;
    }
    return b;
}
static uint8_t *load_and_pack(JSContext *ctx, size_t *size, const char *name)
{
    uint8_t *b = js_load_file(ctx, size, name);
    if (b)
        pack(pack_type, name, b, *size);
    return b;
}

/* import ... with { x: "y" }: only "type" exists, and any other name is a SyntaxError, as the specification requires. */
int qjs_check_attributes(JSContext *ctx, void *opaque, JSValueConst attributes)
{
    JSValue e, m;
    const char *s;

    if (!js_module_check_attributes(ctx, opaque, attributes))
        return 0;
    linking = true;
    e = JS_GetException(ctx);
    m = JS_GetPropertyStr(ctx, e, "message");
    s = JS_ToCString(ctx, m);
    JS_ThrowSyntaxError(ctx, "%s", s ? s : "unsupported import attribute");
    JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, m);
    JS_FreeValue(ctx, e);
    return -1;
}

// JSX without React at hand: plain elements, { type, key, props }, built the way React does: the key comes out of the props,
// and one that came in a spread takes precedence. createElement is for a key written after a spread.
static const char jsx_runtime[] =
    "export const Fragment = Symbol.for('react.fragment');\n"
    "function element(type, config, key) {\n"
    "  const props = {};\n"
    "  if (config !== null && config !== undefined) for (const k of Object.keys(config)) if (k !== 'key') props[k] = config[k]; else if (config.key !== undefined) key = config.key;\n"
    "  return { type, key: key === undefined ? null : '' + key, props };\n"
    "}\n"
    "export const jsx = (type, props, key) => 'key' in props ? element(type, props, key) : { type, key: key === undefined ? null : '' + key, props };\n"
    "export { jsx as jsxs, jsx as jsxDEV };\n"
    "export function createElement(type, config, ...children) {\n"
    "  const e = element(type, config);\n"
    "  if (children.length) e.props.children = children.length === 1 ? children[0] : children;\n"
    "  return e;\n"
    "}\n"
    "export default { createElement, Fragment };\n";

int qjs_tsconfig(const char *name)
{
    return packed_count && find_packed(name) ? 0 : tsc_file_flags(name);
}

static bool file_exists(const char *name)
{
    FILE *f = fopen(name, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}
/* A regular file, not a folder, or a module of the program that runs, made with -c */
static bool is_file(const char *name)
{
    struct stat st;
    return (packed_count && find_packed(name)) || (stat(name, &st) == 0 && (st.st_mode & S_IFMT) == S_IFREG);
}

static const char *const qjs_exts[] = { ".tsx", ".jsx", ".mts", ".ts", ".mjs", ".js", ".cts", ".cjs", ".json" };

/* The file that the path `n` names, as Bun finds it, or `n` itself; NULL when out of memory. Takes `n`. */
static char *qjs_probe(JSContext *ctx, char *n)
{
    static const char *const from_js[] = { ".ts", ".tsx", ".mts", NULL }, *const from_jsx[] = { ".tsx", ".ts", NULL },
        *const from_mjs[] = { ".mts", NULL }, *const from_cjs[] = { ".cts", NULL };
    const char *const *map = NULL;
    char *found;
    size_t len, cap;

    if (!n || is_file(n))
        return n;
    len = strlen(n);
    cap = len + 16;
    if (!(found = js_malloc(ctx, cap))) {
        js_free(ctx, n);
        return NULL;
    }
    if (js__has_suffix(n, ".js")) map = from_js;
    else if (js__has_suffix(n, ".jsx")) map = from_jsx;
    else if (js__has_suffix(n, ".mjs")) map = from_mjs;
    else if (js__has_suffix(n, ".cjs")) map = from_cjs;
    for (; map && *map; map++) {
        size_t stem = len - strlen(strrchr(n, '.'));
        snprintf(found, cap, "%.*s%s", (int)stem, n, *map);
        if (is_file(found))
            goto use;
    }
    for (int i = 0; i < countof(qjs_exts); i++) {
        snprintf(found, cap, "%s%s", n, qjs_exts[i]);
        if (is_file(found))
            goto use;
    }
    for (int i = 0; i < countof(qjs_exts); i++) {
        snprintf(found, cap, "%s%sindex%s", n, len && n[len - 1] == '/' ? "" : "/", qjs_exts[i]);
        if (is_file(found))
            goto use;
    }
    js_free(ctx, found);
    return n;
 use:
    js_free(ctx, n);
    return found;
}

static _Thread_local bool qjs_requiring;   /* the name comes from require(): the "require" condition */

/* What an entry of "exports" gives: a path with `star` in place of `*`, or NULL */
static char *qjs_export_target(JSContext *ctx, JSValueConst t, const char *star, int depth)
{
    char *r = NULL;

    if (depth > 16)
        return NULL;
    if (JS_IsString(t)) {
        const char *s = JS_ToCString(ctx, t), *p;
        size_t n;
        if (!s)
            return NULL;
        p = strchr(s, '*');
        n = strlen(s) + (p && star ? strlen(star) : 0) + 1;
        if ((r = js_malloc(ctx, n))) {
            if (p && star)
                snprintf(r, n, "%.*s%s%s", (int)(p - s), s, star, p + 1);
            else
                snprintf(r, n, "%s", s);
        }
        JS_FreeCString(ctx, s);
    } else if (JS_IsArray(t)) {
        int64_t i, len = 0;
        JS_GetLength(ctx, t, &len);
        for (i = 0; i < len && !r; i++) {
            JSValue e = JS_GetPropertyInt64(ctx, t, i);
            r = qjs_export_target(ctx, e, star, depth + 1);
            JS_FreeValue(ctx, e);
        }
    } else if (JS_IsObject(t)) {
        /* the first condition of Bun's that the package names, in the package's order */
        JSPropertyEnum *props;
        uint32_t i, count;
        if (JS_GetOwnPropertyNames(ctx, &props, &count, t, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY))
            return NULL;
        for (i = 0; i < count; i++) {
            const char *k = JS_AtomToCString(ctx, props[i].atom);
            bool match = k && (!strcmp(k, "bun") || !strcmp(k, "node") || !strcmp(k, "default") ||
                               !strcmp(k, qjs_requiring ? "require" : "import"));
            JS_FreeCString(ctx, k);
            if (match) {
                JSValue e = JS_GetProperty(ctx, t, props[i].atom);
                r = qjs_export_target(ctx, e, star, depth + 1);
                JS_FreeValue(ctx, e);
                break;   /* null or a miss there ends the search, as in Node */
            }
        }
        JS_FreePropertyEnum(ctx, props, count);
    }
    return r;
}

/* "exports" of a package for the subpath "." or "./x", or "imports" for "#x": the target, or NULL */
static char *qjs_exports(JSContext *ctx, JSValueConst exports, const char *sub)
{
    char lead = sub[0];
    JSPropertyEnum *props;
    uint32_t i, count;
    bool paths = false;
    char *r = NULL, *best = NULL;
    size_t best_len = 0;

    if (!JS_IsObject(exports) || JS_IsArray(exports))
        return !strcmp(sub, ".") ? qjs_export_target(ctx, exports, NULL, 0) : NULL;
    if (JS_GetOwnPropertyNames(ctx, &props, &count, exports, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY))
        return NULL;
    for (i = 0; i < count && !paths; i++) {
        const char *k = JS_AtomToCString(ctx, props[i].atom);
        paths = k && k[0] == lead;
        JS_FreeCString(ctx, k);
    }
    if (!paths) {
        JS_FreePropertyEnum(ctx, props, count);
        return !strcmp(sub, ".") ? qjs_export_target(ctx, exports, NULL, 0) : NULL;
    }
    for (i = 0; i < count && !r; i++) {
        const char *k = JS_AtomToCString(ctx, props[i].atom), *star;
        if (!k)
            continue;
        star = strchr(k, '*');
        if (!strcmp(k, sub)) {
            JSValue e = JS_GetProperty(ctx, exports, props[i].atom);
            r = qjs_export_target(ctx, e, NULL, 0);
            JS_FreeValue(ctx, e);
            js_free(ctx, best);
            best = NULL;
            JS_FreeCString(ctx, k);
            break;
        }
        if (star) {
            size_t pre = star - k, post = strlen(star + 1), n = strlen(sub);
            if (n >= pre + post && !strncmp(sub, k, pre) && !strcmp(sub + n - post, star + 1) && pre >= best_len) {
                char *middle = js_malloc(ctx, n - pre - post + 1);
                JSValue e = JS_GetProperty(ctx, exports, props[i].atom);
                if (middle) {
                    snprintf(middle, n - pre - post + 1, "%.*s", (int)(n - pre - post), sub + pre);
                    js_free(ctx, best);
                    best = qjs_export_target(ctx, e, middle, 0);
                    best_len = pre + 1;
                    js_free(ctx, middle);
                }
                JS_FreeValue(ctx, e);
            }
        }
        JS_FreeCString(ctx, k);
    }
    JS_FreePropertyEnum(ctx, props, count);
    return r ? r : best;
}

static char *qjs_join(JSContext *ctx, const char *dir, const char *rel)
{
    size_t n = strlen(dir) + strlen(rel) + 2;
    char *r = js_malloc(ctx, n);
    if (r) {
        if (rel[0] == '.' && (rel[1] == '/' || rel[1] == '\\'))
            rel += 2;
        snprintf(r, n, "%s/%s", dir, rel);
    }
    return r;
}

/* A file of `pkg` in its folder `dir`, for the subpath `sub` ("" or "/x"), as Bun finds it:
   "exports" when the package has them, else the file itself, "main", index, "module" */
static char *qjs_package_file(JSContext *ctx, const char *dir, const char *sub)
{
    char *pj = qjs_join(ctx, dir, "package.json"), *r = NULL, *t;
    size_t n;
    uint8_t *text = pj && is_file(pj) ? js_load_file(ctx, &n, pj) : NULL;
    JSValue v = JS_UNDEFINED, e;

    js_free(ctx, pj);
    if (text) {
        v = JS_ParseJSON(ctx, (char *)text, n, "package.json");
        js_free(ctx, text);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            v = JS_UNDEFINED;
        }
    }
    if (JS_IsObject(v)) {
        e = JS_GetPropertyStr(ctx, v, "exports");
        if (!JS_IsUndefined(e) && !JS_IsException(e)) {
            char *subpath = js_malloc(ctx, strlen(sub) + 2);
            if (subpath) {
                snprintf(subpath, strlen(sub) + 2, ".%s", sub);
                t = qjs_exports(ctx, e, subpath);
                js_free(ctx, subpath);
                if (t) {
                    r = qjs_join(ctx, dir, t);
                    js_free(ctx, t);
                    if (r && !is_file(r)) {
                        js_free(ctx, r);
                        r = NULL;
                    }
                }
            }
            JS_FreeValue(ctx, e);
            JS_FreeValue(ctx, v);
            return r;
        }
        JS_FreeValue(ctx, e);
    }
    if (*sub) {
        r = qjs_probe(ctx, qjs_join(ctx, dir, sub + 1));
        if (r && !is_file(r)) {
            js_free(ctx, r);
            r = NULL;
        }
    } else {
        static const char *const fields[] = { "main", NULL, "module" };
        for (int i = 0; i < countof(fields) && !r; i++) {
            if (!fields[i]) {
                r = qjs_probe(ctx, qjs_join(ctx, dir, "index"));
            } else if (JS_IsObject(v)) {
                e = JS_GetPropertyStr(ctx, v, fields[i]);
                if (JS_IsString(e)) {
                    const char *s = JS_ToCString(ctx, e);
                    if (s)
                        r = qjs_probe(ctx, qjs_join(ctx, dir, s));
                    JS_FreeCString(ctx, s);
                }
                JS_FreeValue(ctx, e);
            }
            if (r && !is_file(r)) {
                js_free(ctx, r);
                r = NULL;
            }
        }
    }
    JS_FreeValue(ctx, v);
    return r;
}

/* The folder of the importer `base`, or the current one */
static bool qjs_base_dir(const char *base, char *dir, size_t size)
{
    size_t n;
    if (*base == '<' || (!strchr(base, '/') && !strchr(base, '\\'))) {
#ifdef _WIN32
        return _getcwd(dir, (int)size) != NULL;
#else
        return getcwd(dir, size) != NULL;
#endif
    }
    snprintf(dir, size, "%s", base);
    n = strlen(dir);
    while (n > 0 && dir[n - 1] != '/' && dir[n - 1] != '\\')
        n--;
    dir[n > 1 ? n - 1 : n] = 0;
    if (!dir[0])
        snprintf(dir, size, ".");
    return true;
}

/* The nearest package.json above `base`, parsed, with its folder in `dir`; JS_UNDEFINED if none */
static JSValue qjs_nearest_package(JSContext *ctx, const char *base, char *dir, size_t size)
{
    char path[JS__PATH_MAX];
    size_t n;
    if (!qjs_base_dir(base, dir, size))
        return JS_UNDEFINED;
    for (;;) {
        snprintf(path, sizeof path, "%s/package.json", dir);
        if (is_file(path)) {
            uint8_t *text = js_load_file(ctx, &n, path);
            JSValue v = text ? JS_ParseJSON(ctx, (char *)text, n, "package.json") : JS_UNDEFINED;
            js_free(ctx, text);
            if (JS_IsException(v)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
                v = JS_UNDEFINED;
            }
            return v;
        }
        n = strlen(dir);
        while (n > 0 && dir[n - 1] != '/' && dir[n - 1] != '\\')
            n--;
        if (n == 0 || !strcmp(dir, ".") || !strcmp(dir, "/"))
            return JS_UNDEFINED;
        dir[n > 1 ? n - 1 : 1] = 0;
    }
}

/* "#x" from the "imports" of the nearest package.json, or a package that names itself by the
   "name" of its package.json and has "exports": NULL when not */
static char *qjs_own_package(JSContext *ctx, const char *base, const char *name)
{
    char dir[JS__PATH_MAX], *r = NULL;
    JSValue pj = qjs_nearest_package(ctx, base, dir, sizeof dir), v;

    if (!JS_IsObject(pj)) {
        JS_FreeValue(ctx, pj);
        return NULL;
    }
    if (name[0] == '#') {
        v = JS_GetPropertyStr(ctx, pj, "imports");
        if (JS_IsObject(v)) {
            char *t = qjs_exports(ctx, v, name);
            if (t) {
                r = t[0] == '.' || t[0] == '/' ? qjs_join(ctx, dir, t) : NULL;
                js_free(ctx, t);
                if (r && !is_file(r)) {
                    js_free(ctx, r);
                    r = NULL;
                }
            }
        }
        JS_FreeValue(ctx, v);
    } else {
        v = JS_GetPropertyStr(ctx, pj, "name");
        if (JS_IsString(v)) {
            const char *own = JS_ToCString(ctx, v);
            size_t n = own ? strlen(own) : 0;
            if (own && !strncmp(name, own, n) && (name[n] == 0 || name[n] == '/')) {
                JSValue e = JS_GetPropertyStr(ctx, pj, "exports");
                if (!JS_IsUndefined(e) && !JS_IsException(e))
                    r = qjs_package_file(ctx, dir, name + n);
                JS_FreeValue(ctx, e);
            }
            JS_FreeCString(ctx, own);
        }
        JS_FreeValue(ctx, v);
    }
    JS_FreeValue(ctx, pj);
    return r;
}

/* A bare specifier by the "paths" (and baseUrl) of the importer's tsconfig.json, as Bun reads them:
   the pattern that matches with the longest prefix, each of its targets in turn */
static char *qjs_ts_paths(JSContext *ctx, const char *base, const char *name)
{
    const TSCPaths *p = tsc_file_paths(*base == '<' ? "<x>" : base);
    const char *middle = NULL;
    size_t mid_len = 0, best_pre = 0;
    int best = -1, i, k;
    char t[TSC_PATH], *r;

    if (!p)
        return NULL;
    for (i = 0; i < p->count; i++) {
        const char *key = p->map[i].key, *star = strchr(key, '*');
        size_t n = strlen(name);
        if (!star) {
            if (!strcmp(key, name)) {
                best = i;
                middle = NULL;
                break;
            }
            continue;
        }
        size_t pre = star - key, post = strlen(star + 1);
        if (n >= pre + post && !strncmp(name, key, pre) && !strcmp(name + n - post, star + 1) &&
            (best < 0 || pre > best_pre)) {
            best = i;
            best_pre = pre;
            middle = name + pre;
            mid_len = n - pre - post;
        }
    }
    for (k = 0; best >= 0 && k < p->map[best].n; k++) {
        const char *target = p->map[best].targets[k], *star = strchr(target, '*');
        if (star && middle)
            snprintf(t, sizeof t, "%.*s%.*s%s", (int)(star - target), target, (int)mid_len, middle, star + 1);
        else
            snprintf(t, sizeof t, "%s", target);
        r = qjs_probe(ctx, tsc_absolute(t) ? js_strdup(ctx, t) : qjs_join(ctx, p->base, t));
        if (r && is_file(r))
            return r;
        js_free(ctx, r);
    }
    if (p->base_url) {
        r = qjs_probe(ctx, qjs_join(ctx, p->base, name));
        if (r && is_file(r))
            return r;
        js_free(ctx, r);
    }
    return NULL;
}

/* A bare specifier, "pkg", "pkg/x" or "@scope/pkg/x", in the node_modules folders from the folder of
   `base` up: NULL when none has it */
static char *qjs_node_modules(JSContext *ctx, const char *base, const char *name)
{
    const char *sub = strchr(name, '/');
    char dir[JS__PATH_MAX], pkg_dir[JS__PATH_MAX];
    size_t n;

    if (name[0] == '@' && sub)
        sub = strchr(sub + 1, '/');
    if (!sub)
        sub = name + strlen(name);
    if (*base == '<' || (!strchr(base, '/') && !strchr(base, '\\'))) {
#ifdef _WIN32
        if (!_getcwd(dir, sizeof dir))
#else
        if (!getcwd(dir, sizeof dir))
#endif
            return NULL;
    } else {
        snprintf(dir, sizeof dir, "%s", base);
        n = strlen(dir);
        while (n > 0 && dir[n - 1] != '/' && dir[n - 1] != '\\')
            n--;
        dir[n > 1 ? n - 1 : n] = 0;
        if (!dir[0])
            snprintf(dir, sizeof dir, ".");
    }
    for (;;) {
        struct stat st;
        n = strlen(dir);
        if (!(n >= 12 && !strcmp(dir + n - 12, "node_modules"))) {
            snprintf(pkg_dir, sizeof pkg_dir, "%s/node_modules/%.*s", dir, (int)(sub - name), name);
            if (stat(pkg_dir, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR)
                return qjs_package_file(ctx, pkg_dir, sub);
        }
        while (n > 0 && dir[n - 1] != '/' && dir[n - 1] != '\\')
            n--;
        if (n == 0 || !strcmp(dir, ".") || !strcmp(dir, "/"))
            return NULL;
        dir[n > 1 ? n - 1 : 1] = 0;
        if (n == 1)
            dir[1] = 0;
    }
}

/* A relative or absolute module specifier names its file as in Bun: when there is no file of that
   name, "./a.js" may be a.ts, a.tsx or a.mts (".mjs" a.mts, ".cjs" a.cts, ".jsx" a.tsx or a.ts),
   "./a" takes the first extension that exists, in Bun's order, and "./dir" dir/index with one.
   A bare one, "pkg/x", is looked for in node_modules, with the package's "exports". The name of
   the module is the file found, so that every way to name it gives one module. */
static char *qjs_normalize(JSContext *ctx, const char *base, const char *name, void *opaque)
{
    char *n;

    if (name[0] == '.' || name[0] == '/')
        return qjs_probe(ctx, JS_DefaultModuleNormalize(ctx, base, name));
    if (name[0] && !strchr(name, ':') && name[0] != '\\' && !(packed_count && find_packed(name))) {
        char *found = qjs_ts_paths(ctx, base, name);
        if (!found)
            found = qjs_own_package(ctx, base, name);
        if (!found && name[0] != '#')
            found = qjs_node_modules(ctx, base, name);
        if (found)
            return found;
    }
    n = JS_DefaultModuleNormalize(ctx, base, name);
    return n;
}

/* The runtime of a @jsxImportSource is requested without an extension: looks for one in 'path'. */
static bool find_runtime(const char *name, char *path, size_t size)
{
    static const char *const ext[] = { ".js", ".mjs", ".ts", ".mts", ".jsx", ".tsx" };
    if (!js__has_suffix(name, "/jsx-runtime") && !js__has_suffix(name, "/jsx-dev-runtime"))
        return false;
    for (int i = 0; i < countof(ext); i++) {
        snprintf(path, size, "%s%s", name, ext[i]);
        if (file_exists(path))
            return true;
    }
    return false;
}

#include "commonjs.h"

JSModuleDef *qjs_loader(JSContext *ctx, const char *name, void *opaque, JSValueConst attributes)
{
    const Packed *p = packed_count ? find_packed(name) : NULL;
    JSModuleDef *m;
    JSValue v;
    int raw;

    linking = true;
    if (strstr(name, "\xC0\x80")) {   /* null byte in the name: see JS_ToCStringPath */
        JS_ThrowReferenceError(ctx, "could not load module filename '%s'", name);
        return NULL;
    }
    if (qjs_test && !strcmp(name, TEST262_SOURCE))
        return test262_source(ctx);
    if (p && p->raw) {   /* the importer's bytecode does not keep the { type } */
        static const char *const types[] = { "", "json", "text", "bytes" };
        v = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, v, "type", JS_NewString(ctx, types[p->raw]));
        m = js_module_load(ctx, name, opaque, JS_IsObject(attributes) ? attributes : v, load_packed);
        JS_FreeValue(ctx, v);
        return m;
    }
    if (p) {
        v = JS_ReadObject(ctx, p->data, p->size, JS_READ_OBJ_BYTECODE);
        goto js;
    }
    if (!file_exists(name)) {
        char path[JS__PATH_MAX];
        if (find_runtime(name, path, sizeof path)) {
            size_t n;
            char *s = (char *)js_load_file(ctx, &n, path);
            if (!s)
                return NULL;
            v = JS_Eval(ctx, s, n, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY | qjs_flags(path));
            js_free(ctx, s);
            if (packing && !JS_IsException(v)) {
                uint8_t *b = JS_WriteObject(ctx, &n, v, JS_WRITE_OBJ_BYTECODE);
                if (b)
                    pack(CODE, name, b, n);
                js_free(ctx, b);
            }
            goto js;
        }
        if (!strcmp(name, "react") || !strcmp(name, "react/jsx-runtime") || !strcmp(name, "react/jsx-dev-runtime")) {
            v = JS_Eval(ctx, jsx_runtime, sizeof jsx_runtime - 1, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
            goto js;
        }
    }
    if (!packing && cjs_code_file(name) && file_exists(name)) {
        /* an import of code, with no type: an ES module or CommonJS */
        bool typed = false;
        if (JS_IsObject(attributes)) {
            v = JS_GetPropertyStr(ctx, attributes, "type");
            if (JS_IsException(v))
                return NULL;
            typed = !JS_IsUndefined(v);
            JS_FreeValue(ctx, v);
        }
        if (!typed)
            return cjs_load(ctx, name);
    }
    if (!packing || js__has_suffix(name, ".dll") || js__has_suffix(name, ".so"))
        return js_module_loader(ctx, name, opaque, attributes);
    raw = js__has_suffix(name, ".json") ? RAW_JSON : CODE;
    if (JS_IsObject(attributes)) {
        v = JS_GetPropertyStr(ctx, attributes, "type");
        if (JS_IsException(v))
            return NULL;
        if (JS_IsString(v)) {
            const char *s = JS_ToCString(ctx, v);
            raw = !s || !strcmp(s, "json") ? RAW_JSON : !strcmp(s, "text") ? RAW_TEXT : RAW_BYTES;
            JS_FreeCString(ctx, s);
        }
        JS_FreeValue(ctx, v);
    }
    for (size_t i = 0; i < packing->size; i += 9 + get_u32le(packing->buf + i + 1) + get_u32le(packing->buf + i + 5))
        if (!strcmp((char *)packing->buf + i + 9, name)) {
            JS_ThrowTypeError(ctx, "-c: '%s' is imported with two different types", name);
            return NULL;
        }
    pack_type = raw;
    m = js_module_load(ctx, name, opaque, attributes, raw ? load_and_pack : js_load_file);
    if (m && !raw) {
        size_t n;
        uint8_t *b = JS_WriteObject(ctx, &n, JS_MKPTR(JS_TAG_MODULE, m), JS_WRITE_OBJ_BYTECODE);
        if (!b)
            return NULL;
        pack(0, name, b, n);
        js_free(ctx, b);
    }
    return m;
js:
    if (JS_IsException(v))
        return NULL;
    if (js_module_set_import_meta(ctx, v, false, false) < 0) {
        JS_FreeValue(ctx, v);
        return NULL;
    }
    m = JS_VALUE_GET_PTR(v);
    JS_FreeValue(ctx, v);   /* the module is already in the context's list */
    return m;
}


/* Whether a plain source needs module syntax. Most sources compile as a classic script, so that
   is tried first in the context at hand; JS_DetectModule makes a whole runtime of its own, which
   costs more than starting wirch, and is left for the sources that fail as a script. */
static bool detect_module(JSContext *ctx, const char *buf, size_t len)
{
    JSValue v = JS_Eval(ctx, buf, len, "<unnamed>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    if (!JS_IsException(v)) {
        JS_FreeValue(ctx, v);
        return false;
    }
    JS_FreeValue(ctx, JS_GetException(ctx));
    return JS_DetectModule(buf, len);
}

/* TypeScript and JSX are always modules, except .cts, and --jsx also asks for one, because of the runtime import; the rest is whatever the source shows. */
static bool is_module(JSContext *ctx, const char *name, const char *buf, size_t len, int lang)
{
    if (*name != '<' && js__has_suffix(name, ".js")) {   /* with automatic JSX it must be a module, because it imports the runtime */
        JSValue v; const char *s; bool jsx = false;
        if (detect_module(ctx, buf, len)) return true;
        if (!(lang & JS_EVAL_FLAG_JSX) || !memchr(buf, '<', len)) return false;
        v = JS_Eval(ctx, buf, len, name, lang | JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(v)) {
            JSValue e = JS_GetException(ctx);
            if ((s = JS_ToCString(ctx, e))) jsx = strstr(s, "automatic JSX runtime") != NULL; else JS_FreeValue(ctx, JS_GetException(ctx));
            JS_FreeCString(ctx, s); JS_FreeValue(ctx, e);
        }
        JS_FreeValue(ctx, v);
        return jsx;
    }
    /* .cts is CommonJS by its name, but as in Bun a file with import or export is an ES
       module: it is a script only if it compiles as one */
    if (*name != '<' && js__has_suffix(name, ".cts")) {
        JSValue v = JS_Eval(ctx, buf, len, name, lang | JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        bool script = !JS_IsException(v);
        if (script)
            JS_FreeValue(ctx, v);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        return !script;
    }
    /* .ts and .tsx: as tsc reads them, a script unless they need module syntax
       (import, export); .mts is always a module */
    if (*name != '<' && (lang & JS_EVAL_FLAG_TYPESCRIPT) && !js__has_suffix(name, ".mts")) {
        JSValue v = JS_Eval(ctx, buf, len, name, lang | JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        bool script = !JS_IsException(v);
        if (script)
            JS_FreeValue(ctx, v);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        return !script;
    }
    if (*name != '<' && (lang || js__has_suffix(name, ".mjs")))
        return true;
    return (*name == '<' && lang & JS_EVAL_FLAG_JSX) || detect_module(ctx, buf, len);
}

/* The main code threw an error. As in Bun, the microtasks it left behind still run; then the error is printed. */
static void main_failed(JSContext *ctx)
{
    JSValue err = JS_GetException(ctx);
    JSContext *c;
    int r;
    while ((r = JS_ExecutePendingJob(JS_GetRuntime(ctx), &c)))
        if (r < 0)
            js_std_dump_error(c);
    JS_Throw(ctx, err);
    js_std_dump_error(ctx);
}

/* Runs an already compiled module, or the bytecode of a script. Consumes val. */
static int run_compiled(JSContext *ctx, JSValue val, bool use_realpath)
{
    if (JS_VALUE_GET_TAG(val) == JS_TAG_MODULE) {
        if (JS_ResolveModule(ctx, val) < 0 || js_module_set_import_meta(ctx, val, use_realpath, true) < 0) {
            JS_FreeValue(ctx, val);
            goto fail;
        }
    }
    val = qjs_await(ctx, JS_EvalFunction(ctx, val));
    if (JS_IsException(val))
        goto fail;
    JS_FreeValue(ctx, val);
    return 0;
fail:
    main_failed(ctx);
    return -1;
}

static int eval_buf(JSContext *ctx, const void *buf, int buf_len,
                    const char *filename, int eval_flags)
{
    JSValue val;

    if ((eval_flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_MODULE) {
        /* for the modules, we compile then run to be able to set
           import.meta */
        val = JS_Eval(ctx, buf, buf_len, filename, eval_flags | JS_EVAL_FLAG_COMPILE_ONLY);
        if (!JS_IsException(val))   /* ex. "<cmdline>" or "/dev/stdin" */
            return run_compiled(ctx, val, *filename != '<' && strncmp(filename, "/dev/", 5));
    } else {
        val = JS_Eval(ctx, buf, buf_len, filename, eval_flags);
    }
    if (JS_IsException(val)) {
        main_failed(ctx);
        return -1;
    }
    JS_FreeValue(ctx, val);
    return 0;
}

static void js_dynamic_import(JSContext *ctx, const char *basename,
                              const char *filename, JSValue token,
                              JSValueConst attributes, void *opaque)
{
    JSValue exception, promise;

    exception = JS_UNDEFINED;
    promise = JS_LoadModule(ctx, basename, filename, attributes);
    if (JS_IsException(promise))
        exception = JS_GetException(ctx);
    if (JS_FinishDynamicImport(ctx, token, promise, exception))
        js_std_dump_error(ctx);
}

static int run_bundle(JSContext *ctx)
{
    JSValue v = JS_ReadObject(ctx, packed[packed_count - 1].data, packed[packed_count - 1].size, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(v)) {
        js_std_dump_error(ctx);
        return -1;
    }
    return run_compiled(ctx, v, false);
}

/* The --exe template may be for another system: PE, ELF or Mach-O. */
static bool is_executable(FILE *f)
{
    uint8_t h[64];
    size_t n = fread(h, 1, sizeof h, f);
    uint32_t m;
    if (n < sizeof h)
        return false;
    if (h[0] == 'M' && h[1] == 'Z')
        return !fseek(f, get_u32le(h + 60), SEEK_SET) && fread(h, 1, 4, f) == 4 && !memcmp(h, "PE\0\0", 4);
    m = get_u32le(h);
    return !memcmp(h, "\x7f" "ELF", 4) || m == 0xfeedfacf || m == 0xfeedface || m == 0xbebafeca;
}

/* -c: the executable 'exe' (without any program it already carries) plus 'file' and everything it imports. */
static int compile_bundle(JSContext *ctx, const char *file, const char *exe, const char *out, int module)
{
    DynBuf b;
    size_t n;
    long left;
    uint8_t *src, *code, t[BUNDLE_TRAILER];
    int lang = qjs_flags(file), r = -1;
    JSValue v;
    FILE *f, *in;

    if (!(src = js_load_file(ctx, &n, file))) {
        perror(file);
        return -1;
    }
    if (module < 0)
        module = is_module(ctx, file, (char *)src, n, lang);
    dbuf_init(&b);
    packing = &b;
    /* here the engine already loads the imports, and the loader stores each one */
    v = JS_Eval(ctx, (char *)src, n, file, lang | JS_EVAL_FLAG_COMPILE_ONLY | (module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL));
    js_free(ctx, src);
    if (JS_IsException(v)) {
        js_std_dump_error(ctx);
        goto end;
    }
    code = JS_WriteObject(ctx, &n, v, JS_WRITE_OBJ_BYTECODE);
    if (code)
        pack(0, file, code, n);
    js_free(ctx, code);
    if (!code) {
        js_std_dump_error(ctx);
        goto end;
    }
    if (!(in = fopen(exe, "rb"))) {
        perror(exe);
        goto end;
    }
    if (!is_executable(in)) {
        fprintf(stderr, PROG_NAME ": '%s' is not an executable\n", exe);
        fclose(in);
        goto end;
    }
    fseek(in, 0, SEEK_END);
    left = ftell(in);
    if (left > BUNDLE_TRAILER && !fseek(in, -BUNDLE_TRAILER, SEEK_END) && fread(t, 1, sizeof t, in) == sizeof t
        && !memcmp(t + 4, bundle_magic, 8) && get_u32le(t) < left - BUNDLE_TRAILER)
        left -= BUNDLE_TRAILER + get_u32le(t);
    rewind(in);
    for (int i = 0; i < 4; i++)
        t[i] = b.size >> 8 * i;
    memcpy(t + 4, bundle_magic, 8);
    if (dbuf_error(&b) || b.size >= INT32_MAX - BUNDLE_TRAILER)
        fprintf(stderr, PROG_NAME ": program too big\n");
    else if (!(f = fopen(out, "wb")))
        perror(out);
    else {
        static char block[1 << 18];
        while (left > 0 && (n = fread(block, 1, left < (long)sizeof block ? left : sizeof block, in)) > 0 && fwrite(block, 1, n, f) == n)
            left -= n;
        r = !left && fwrite(b.buf, 1, b.size, f) == b.size && fwrite(t, 1, sizeof t, f) == sizeof t ? 0 : -1;
        if (fclose(f) || r) {
            r = -1;
            perror(out);
            remove(out);
        }
#ifndef _WIN32
        else
            chmod(out, 0755);
#endif
    }
    fclose(in);
end:
    packing = NULL;
    dbuf_free(&b);
    JS_FreeValue(ctx, v);
    return r;
}

/* For .load: adds the file's language to --ts and --jsx and returns the previous one; with a number, goes back to it. */
static JSValue repl_lang(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *av)
{
    int old = qjs_lang; const char *s;
    if (JS_IsNumber(av[0])) { JS_ToInt32(ctx, &qjs_lang, av[0]); return JS_UNDEFINED; }
    if (!(s = JS_ToCString(ctx, av[0]))) return JS_EXCEPTION;
    qjs_lang |= quickts_eval_flags(s) & (JS_EVAL_FLAG_TYPESCRIPT | JS_EVAL_FLAG_JSX); JS_FreeCString(ctx, s);
    return JS_NewInt32(ctx, old);
}

/* The embedded repl.js is a function; std, os and bjson are already on the global object, as in the original qjs. */
static int start_repl(JSContext *ctx)
{
    JSValue f = JS_ReadObject(ctx, repl_code, sizeof repl_code, JS_READ_OBJ_BYTECODE), r, a[2];
    if (!JS_IsException(f))
        f = JS_EvalFunction(ctx, f);
    a[0] = JS_NewString(ctx, JS_GetVersion()); a[1] = JS_NewCFunction(ctx, repl_lang, "", 1);
    r = JS_IsException(f) ? JS_EXCEPTION : JS_Call(ctx, f, JS_UNDEFINED, 2, (JSValueConst *)a);
    JS_FreeValue(ctx, a[0]); JS_FreeValue(ctx, a[1]);
    JS_FreeValue(ctx, f);
    if (JS_IsException(r)) {
        js_std_dump_error(ctx);
        return -1;
    }
    JS_FreeValue(ctx, r);
    return 0;
}


static void *slurp(JSContext *ctx, const char *filename, FILE *stream,
                   size_t *plen)
{
    size_t n, len;
    char *p, *buf, tmp[8192];

    buf = NULL;
    len = 0;
    do {
        n = fread(tmp, 1, sizeof(tmp), stream);
        if (ferror(stream)) {
            perror(filename);
            goto fail;
        }
        p = js_realloc(ctx, buf, len + n + 1);
        if (!p) {
            js_std_dump_error(ctx);
            goto fail;
        }
        memcpy(&p[len], tmp, n);
        buf = p;
        len += n;
        buf[len] = '\0';
    } while (n == sizeof(tmp));
    *plen = len;
    return buf;
fail:
    js_free(ctx, buf);
    return NULL;
}

static int eval_stream(JSContext *ctx, const char *filename, FILE *stream,
                       int module)
{
    int ret, eval_flags, lang = qjs_flags(filename);
    size_t len;
    char *buf;

    buf = slurp(ctx, filename, stream, &len);
    if (!buf)
        return -1;
    if (module < 0)
        module = is_module(ctx, filename, buf, len, lang);
    if (*filename != '<' && strncmp(filename, "/dev/", 5) && cjs_code_file(filename)) {
        /* CommonJS when it needs it, see commonjs.h; else a script stays one (a .ts without import
           or export, as tsc reads it) */
        JSValue v = module ? cjs_compile(ctx, filename, buf, len, 0)
                           : cjs_compile(ctx, filename, buf, len, JS_EVAL_FLAG_FILE_CJS);
        if (JS_IsException(v)) {
            if (module) {
                js_free(ctx, buf);
                main_failed(ctx);
                return -1;
            }
            JS_FreeValue(ctx, JS_GetException(ctx));
        } else if (JS_VALUE_GET_TAG(v) == JS_TAG_MODULE) {
            js_free(ctx, buf);
            if (cjs_set_meta_require(ctx, JS_VALUE_GET_PTR(v)) < 0) {
                JS_FreeValue(ctx, v);
                main_failed(ctx);
                return -1;
            }
            return run_compiled(ctx, v, true);
        } else {
            JSValue used = JS_GetPropertyStr(ctx, v, "used");
            if (module || JS_ToBool(ctx, used) || cjs_file_flags(filename) == JS_EVAL_FLAG_FILE_CJS) {
                JSValue r = cjs_run(ctx, v, filename, true);
                JS_FreeValue(ctx, v);
                JS_FreeValue(ctx, used);
                js_free(ctx, buf);
                if (JS_IsException(r)) {
                    main_failed(ctx);
                    return -1;
                }
                JS_FreeValue(ctx, r);
                return 0;
            }
            JS_FreeValue(ctx, used);
            JS_FreeValue(ctx, v);
        }
    }
    eval_flags = lang | (module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL);
    ret = eval_buf(ctx, buf, len, filename, eval_flags);
    js_free(ctx, buf);
    return ret;
}

static int eval_file(JSContext *ctx, const char *filename, int module)
{
    FILE *stream;
    int ret;

    stream = fopen(filename, "rb");
    if (!stream) {
        perror(filename);
        exit(1);
    }
    ret = eval_stream(ctx, filename, stream, module);
    fclose(stream);
    return ret;
}

static int64_t parse_limit(const char *arg) {
    char *p;
    unsigned long unit = 1024; /* default to traditional KB */
    double d = strtod(arg, &p);

    if (p == arg) {
        fprintf(stderr, "Invalid limit: %s\n", arg);
        return -1;
    }

    if (*p) {
        switch (*p++) {
        case 'b': case 'B': unit = 1UL <<  0; break;
        case 'k': case 'K': unit = 1UL << 10; break; /* IEC kibibytes */
        case 'm': case 'M': unit = 1UL << 20; break; /* IEC mebibytes */
        case 'g': case 'G': unit = 1UL << 30; break; /* IEC gigibytes */
        default:
            fprintf(stderr, "Invalid limit: %s, unrecognized suffix, only k,m,g are allowed\n", arg);
            return -1;
        }
        if (*p) {
            fprintf(stderr, "Invalid limit: %s, only one suffix allowed\n", arg);
            return -1;
        }
    }

    return (int64_t)(d * unit);
}

static JSValue js_gc(JSContext *ctx, JSValueConst this_val,
                     int argc, JSValueConst *argv)
{
    JS_RunGC(JS_GetRuntime(ctx));
    return JS_UNDEFINED;
}

static JSValue js_navigator_get_userAgent(JSContext *ctx, JSValueConst this_val)
{
    char version[32];
    snprintf(version, sizeof(version), "Wirch/%s", JS_GetVersion());
    return JS_NewString(ctx, version);
}

static const JSCFunctionListEntry navigator_proto_funcs[] = {
    JS_CGETSET_DEF2("userAgent", js_navigator_get_userAgent, NULL, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "Navigator", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry global_obj[] = {
    JS_CFUNC_DEF("gc", 0, js_gc),
};

/* also used to initialize the worker context */
static JSContext *JS_NewCustomContext(JSRuntime *rt)
{
    JSContext *ctx;
    ctx = JS_NewContext(rt);
    if (!ctx)
        return NULL;
    qjs_ctx = ctx;
    if (core_intrinsics(ctx)) {
        JS_FreeContext(ctx);
        return NULL;
    }
    JS_SetDynamicImportFunc(rt, js_dynamic_import, NULL);
    JS_SetShadowRealmFunc(rt, realm_intrinsics, NULL);
    if (qjs_pure)
        return ctx;
    /* system modules */
    js_init_module_std(ctx, "qjs:std");
    js_init_module_os(ctx, "qjs:os");
    js_init_module_bjson(ctx, "qjs:bjson");

    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyFunctionList(ctx, global, global_obj, countof(global_obj));
    JSValue args = JS_NewArray(ctx);
    int i;
    for(i = 0; i < qjs__argc; i++) {
        JS_SetPropertyUint32(ctx, args, i, JS_NewString(ctx, qjs__argv[i]));
    }
    JS_SetPropertyStr(ctx, global, "execArgv", args);
    JS_SetPropertyStr(ctx, global, "argv0", JS_NewString(ctx, qjs__argv[0]));
    JSValue navigator_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, navigator_proto, navigator_proto_funcs, countof(navigator_proto_funcs));
    JSValue navigator = JS_NewObjectProto(ctx, navigator_proto);
    JS_DefinePropertyValueStr(ctx, global, "navigator", navigator, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeValue(ctx, global);
    JS_FreeValue(ctx, navigator_proto);
    if (qjs_base(ctx)) {
        JS_FreeContext(ctx);
        return NULL;
    }
    return ctx;
}

/* --test262: one case per process, with only the language and $262. The error is printed on one line: "@@erro phase Name: message". */
static int test_error(JSContext *ctx, const char *phase)
{
    JSValue err = JS_GetException(ctx);
    JSValue c = JS_IsObject(err) ? JS_GetPropertyStr(ctx, err, "constructor") : JS_UNDEFINED;
    JSValue n = JS_IsObject(c) ? JS_GetPropertyStr(ctx, c, "name") : JS_UNDEFINED;
    JSValue m = JS_IsObject(err) ? JS_GetPropertyStr(ctx, err, "message") : JS_DupValue(ctx, err);
    const char *s = JS_ToCString(ctx, n), *t = JS_ToCString(ctx, m);
    fprintf(stderr, "@@erro %s %s: %s\n", phase, s ? s : "?", t ? t : "?");
    JS_FreeCString(ctx, s);
    JS_FreeCString(ctx, t);
    JS_FreeValue(ctx, c);
    JS_FreeValue(ctx, n);
    JS_FreeValue(ctx, m);
    JS_FreeValue(ctx, err);
    JS_FreeValue(ctx, JS_GetException(ctx));
    return 1;
}
static JSValue test_eval(JSContext *ctx, char *file, int strict, int flags)
{
    static const char use[] = "\"use strict\";";
    size_t n, k = strict ? sizeof use - 1 : 0;
    uint8_t *b = js_load_file(ctx, &n, slashes(file));
    char *s;
    JSValue v;

    if (!b)
        return JS_ThrowReferenceError(ctx, "cannot read %s", file);
    s = js_malloc(ctx, n + k + 1);
    memcpy(s, use, k);
    memcpy(s + k, b, n + 1);
    js_free(ctx, b);
    v = JS_Eval(ctx, s, n + k, file, flags);
    js_free(ctx, s);
    return v;
}
static int run_test262(int argc, char **argv, int64_t stack_size)
{
    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx;
    JSValue v;
    int module = 0, strict = 0, block = 1, r = 0;

    for (; argc && !strncmp(*argv, "--", 2); argc--, argv++) {
        if (!strcmp(*argv, "--module"))
            module = 1;
        else if (!strcmp(*argv, "--strict"))
            strict = 1;
        else if (!strcmp(*argv, "--no-block"))
            block = 0;
        else
            help(1);
    }
    if (!argc)
        help(1);
    if (stack_size > 0)
        JS_SetMaxStackSize(rt, stack_size);
    qjs_pure = true;
    js_std_init_handlers(rt);
    js_std_set_json_default_only(rt, true);
    if (!(ctx = JS_NewCustomContext(rt)))
        return 2;
    JS_SetModuleLoaderFunc2(rt, qjs_normalize, qjs_loader, qjs_check_attributes, NULL);
    JS_SetCanBlock(rt, block);
    qjs_test = test262_new(ctx);
    for (int i = 1; i < argc && !r; i++) {
        v = test_eval(ctx, argv[i], 0, 0);
        if (JS_IsException(v))
            r = test_error(ctx, "harness");
        JS_FreeValue(ctx, v);
    }
    if (r)
        goto end;
    linking = false;
    v = test_eval(ctx, argv[0], strict, JS_EVAL_FLAG_COMPILE_ONLY | (module ? JS_EVAL_TYPE_MODULE : 0));
    if (JS_IsException(v)) {
        r = test_error(ctx, linking ? "resolution" : "parse");
        goto end;
    }
    if (module && (JS_ResolveModule(ctx, v) || JS_LinkModule(ctx, v) || js_module_set_import_meta(ctx, v, false, true))) {
        JS_FreeValue(ctx, v);
        r = test_error(ctx, "resolution");
        goto end;
    }
    v = JS_EvalFunction(ctx, v);
    if (JS_IsException(v) || js_std_loop(ctx))
        r = test_error(ctx, "runtime");
    else if (module && JS_PromiseState(ctx, v) == JS_PROMISE_REJECTED) {
        JS_Throw(ctx, JS_PromiseResult(ctx, v));
        r = test_error(ctx, "runtime");
    }
    JS_FreeValue(ctx, v);
end:
    test262_free(ctx, qjs_test);
    cjs_free(ctx);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return r;
}


struct trace_malloc_data {
    uint8_t *base;
};

static inline unsigned long long js_trace_malloc_ptr_offset(uint8_t *ptr,
                                                struct trace_malloc_data *dp)
{
    return ptr - dp->base;
}

static void JS_PRINTF_FORMAT_ATTR(2, 3) js_trace_malloc_printf(void *opaque, JS_PRINTF_FORMAT const char *fmt, ...)
{
    va_list ap;
    int c;

    va_start(ap, fmt);
    while ((c = *fmt++) != '\0') {
        if (c == '%') {
            /* only handle %p and %zd */
            if (*fmt == 'p') {
                uint8_t *ptr = va_arg(ap, void *);
                if (ptr == NULL) {
                    printf("NULL");
                } else {
                    printf("H%+06lld.%zd",
                           js_trace_malloc_ptr_offset(ptr, opaque),
                           js__malloc_usable_size(ptr));
                }
                fmt++;
                continue;
            }
            if (fmt[0] == 'z' && fmt[1] == 'd') {
                size_t sz = va_arg(ap, size_t);
                printf("%zd", sz);
                fmt += 2;
                continue;
            }
        }
        putc(c, stdout);
    }
    va_end(ap);
}

static void js_trace_malloc_init(struct trace_malloc_data *s)
{
    free(s->base = malloc(8));
}

static void *js_trace_calloc(void *opaque, size_t count, size_t size)
{
    void *ptr;
    ptr = calloc(count, size);
    js_trace_malloc_printf(opaque, "C %zd %zd -> %p\n", count, size, ptr);
    return ptr;
}

static void *js_trace_malloc(void *opaque, size_t size)
{
    void *ptr;
    ptr = malloc(size);
    js_trace_malloc_printf(opaque, "A %zd -> %p\n", size, ptr);
    return ptr;
}

static void js_trace_free(void *opaque, void *ptr)
{
    if (!ptr)
        return;
    js_trace_malloc_printf(opaque, "F %p\n", ptr);
    free(ptr);
}

static void *js_trace_realloc(void *opaque, void *ptr, size_t size)
{
    js_trace_malloc_printf(opaque, "R %zd %p", size, ptr);
    ptr = realloc(ptr, size);
    js_trace_malloc_printf(opaque, " -> %p\n", ptr);
    return ptr;
}

static const JSMallocFunctions trace_mf = {
    js_trace_calloc,
    js_trace_malloc,
    js_trace_free,
    js_trace_realloc,
    js__malloc_usable_size
};

#ifdef QJS_USE_MIMALLOC
static void *js_mi_calloc(void *opaque, size_t count, size_t size)
{
    return mi_calloc(count, size);
}

static void *js_mi_malloc(void *opaque, size_t size)
{
    return mi_malloc(size);
}

static void js_mi_free(void *opaque, void *ptr)
{
    if (!ptr)
        return;
    mi_free(ptr);
}

static void *js_mi_realloc(void *opaque, void *ptr, size_t size)
{
    return mi_realloc(ptr, size);
}

static const JSMallocFunctions mi_mf = {
    js_mi_calloc,
    js_mi_malloc,
    js_mi_free,
    js_mi_realloc,
    mi_usable_size
};
#endif


void help(int exit_status)
{
    printf("Wirch version %s\n"
           "usage: " PROG_NAME " [options] [file | - [args]]\n"
           "-h  --help         list options\n"
           "-v  --version      print version string and then exit\n"
           "-e  --eval EXPR    evaluate EXPR\n"
           "-i  --interactive  go to interactive mode\n"
           "-C  --script       load as JS classic script (default=autodetect)\n"
           "-m  --module       load as ES module (default=autodetect)\n"
           "-I  --include file include an additional file\n"
           "    --std          make 'std', 'os' and 'bjson' available to script\n"
           "-T  --trace        trace memory allocation\n"
           "-d  --dump         dump the memory usage stats\n"
           "-D  --dump-flags   flags for dumping debug data (see DUMP_* defines)\n"
           "    --ts           read -e, - and the interactive mode as TypeScript\n"
           "    --jsx          the same for JSX; files go by their extension\n",
           JS_GetVersion());
    if (!emscripten_or_wasi)
        printf("-c  --compile FILE compile the given JS file as a standalone executable\n"
               "-o  --out FILE     output file for standalone executables\n"
               "                   (with the files it imports; TypeScript, JSX and JSON too)\n"
               "    --exe          select the executable to use as the base, defaults to the current one\n");
    printf("    --memory-limit n       limit the memory usage to 'n' Kbytes\n"
           "    --stack-size n         limit the stack size to 'n' Kbytes\n"
           "-q  --quit         just instantiate the interpreter and quit\n"
           "    --test262 [--module] [--strict] [--no-block] file [harness files]\n"
           "                   run one test262 test, with $262\n");
    exit(exit_status);
}

#ifdef _WIN32
static void invalid_parameter(const wchar_t *expr, const wchar_t *func, const wchar_t *file, unsigned int line, uintptr_t reserved)
{
}
#endif

/* each Worker gets the same --memory-limit, counted separately; this also applies to a Worker created by a Worker */
static size_t worker_limit;
static JSRuntime *new_worker_runtime(void)
{
    JSRuntime *rt = JS_NewRuntime();
    if (rt && worker_limit)
        JS_SetMemoryLimit(rt, worker_limit);
    return rt;
}

int main(int argc, char **argv)
{
    JSRuntime *rt;
    JSContext *ctx;
    struct trace_malloc_data trace_data = { NULL };
    int r = 0;
    int optind = 1;
    char exebuf[JS__PATH_MAX];
    size_t exebuf_size = sizeof(exebuf);
    char *compile_file = NULL;
    char *exe = NULL;
    char *out = NULL;
    int standalone = 0;
    char *expr = NULL;
    char *dump_flags_str = NULL;
    int interactive = 0;
    int dump_memory = 0;
    int dump_flags = 0;
    int trace_memory = 0;
    int empty_run = 0;
    int module = -1;
    int load_std = 0;
    char *include_list[32];
    int i, include_count = 0;
    int64_t memory_limit = -1;
    int64_t stack_size = stack_room();

#ifdef _WIN32
    /* an invalid descriptor gives an error (EBADF), as on other systems, instead of closing the program */
    _set_invalid_parameter_handler(invalid_parameter);
    save_console();
#endif
    if (argc > 1 && !strcmp(argv[1], "--test262"))
        return run_test262(argc - 2, argv + 2, stack_size);

    /* save for later */
    qjs__argc = argc;
    qjs__argv = argv;

    /* check if this is a standalone executable */
    if (!emscripten_or_wasi && !js_exepath(exebuf, &exebuf_size)) {
        if ((standalone = load_bundle(exebuf)) < 0) {
            fprintf(stderr, PROG_NAME ": damaged standalone executable\n");
            return 1;
        }
        if (standalone) {
            optind = 0;   /* scriptArgs[0] is the program, as when running the script */
            goto start;
        }
    }

    dump_flags_str = getenv("QJS_DUMP_FLAGS");
    dump_flags = dump_flags_str ? strtol(dump_flags_str, NULL, 16) : 0;

    /* cannot use getopt because we want to pass the command line to
       the script */
    while (optind < argc && *argv[optind] == '-') {
        char *arg = argv[optind] + 1;
        char *longopt = "";
        char *optarg = NULL;
        /* a single - is not an option, it also stops argument scanning */
        if (!*arg)
            break;
        optind++;
        if (*arg == '-') {
            longopt = arg + 1;
            optarg = strchr(longopt, '=');
            if (optarg)
                *optarg++ = '\0';
            arg += strlen(arg);
            /* -- stops argument scanning */
            if (!*longopt)
                break;
        }
        for (; *arg || *longopt; longopt = "") {
            char opt = *arg;
            if (opt) {
                arg++;
                if (!optarg && *arg)
                    optarg = arg;
            }
            if (opt == 'h' || opt == '?' || !strcmp(longopt, "help")) {
                help(0);
            }
            if (opt == 'v' || !strcmp(longopt, "version")) {
                printf("%s\n",JS_GetVersion());
                return 0;
            }
            if (opt == 'e' || !strcmp(longopt, "eval")) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, PROG_NAME ": missing expression for -e\n");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                expr = optarg;
                break;
            }
            if (opt == 'I' || !strcmp(longopt, "include")) {
                if (optind >= argc) {
                    fprintf(stderr, "expecting filename");
                    exit(1);
                }
                if (include_count >= countof(include_list)) {
                    fprintf(stderr, "too many included files");
                    exit(1);
                }
                include_list[include_count++] = argv[optind++];
                continue;
            }
            if (opt == 'i' || !strcmp(longopt, "interactive")) {
                interactive++;
                continue;
            }
            if (opt == 'm' || !strcmp(longopt, "module")) {
                module = 1;
                continue;
            }
            if (opt == 'C' || !strcmp(longopt, "script")) {
                module = 0;
                continue;
            }
            if (opt == 'd' || !strcmp(longopt, "dump")) {
                dump_memory++;
                continue;
            }
            if (opt == 'D' || !strcmp(longopt, "dump-flags")) {
                dump_flags = optarg ? strtol(optarg, NULL, 16) : 0;
                break;
            }
            if (opt == 'T' || !strcmp(longopt, "trace")) {
                trace_memory++;
                continue;
            }
            if (!strcmp(longopt, "ts") || !strcmp(longopt, "jsx")) {
                qjs_lang |= *longopt == 't' ? JS_EVAL_FLAG_TYPESCRIPT : JS_EVAL_FLAG_JSX;
                break;
            }
            if (!strcmp(longopt, "std")) {
                load_std = 1;
                continue;
            }
            if (opt == 'q' || !strcmp(longopt, "quit")) {
                empty_run++;
                continue;
            }
            if (!strcmp(longopt, "memory-limit")) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, "expecting memory limit");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                memory_limit = parse_limit(optarg);
                break;
            }
            if (!strcmp(longopt, "stack-size")) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, "expecting stack size");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                stack_size = parse_limit(optarg);
                break;
            }
            if (!emscripten_or_wasi &&
                    (opt == 'c' || !strcmp(longopt, "compile"))) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, PROG_NAME ": missing file for -c\n");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                compile_file = optarg;
                break;
            }
            if (!emscripten_or_wasi && (opt == 'o' || !strcmp(longopt, "out"))) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, PROG_NAME ": missing file for -o\n");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                out = optarg;
                break;
            }
            if (!emscripten_or_wasi && !strcmp(longopt, "exe")) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, PROG_NAME ": missing file for --exe\n");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                exe = optarg;
                break;
            }
            if (opt) {
                fprintf(stderr, PROG_NAME ": unknown option '-%c'\n", opt);
            } else {
                fprintf(stderr, PROG_NAME ": unknown option '--%s'\n", longopt);
            }
            help(1);
        }
    }

    if (!emscripten_or_wasi && compile_file && !out)
        help(1);

start:

    if (trace_memory) {
        js_trace_malloc_init(&trace_data);
        rt = JS_NewRuntime2(&trace_mf, &trace_data);
    } else {
#ifdef QJS_USE_MIMALLOC
        rt = JS_NewRuntime2(&mi_mf, NULL);
#else
        rt = JS_NewRuntime();
#endif
    }
    if (!rt) {
        fprintf(stderr, PROG_NAME ": cannot allocate JS runtime\n");
        exit(2);
    }
    if (memory_limit >= 0)
        JS_SetMemoryLimit(rt, worker_limit = (size_t)memory_limit);
    if (stack_size > 0)
        JS_SetMaxStackSize(rt, (size_t)stack_size);
    if (dump_flags != 0)
        JS_SetDumpFlags(rt, dump_flags);
    js_std_set_worker_new_context_func(JS_NewCustomContext);
    js_std_set_worker_new_runtime_func(new_worker_runtime);
    js_std_init_handlers(rt);
    ctx = JS_NewCustomContext(rt);
    if (!ctx) {
        fprintf(stderr, PROG_NAME ": cannot allocate JS context\n");
        exit(2);
    }

    /* loader for ES6 modules */
    JS_SetModuleLoaderFunc2(rt, qjs_normalize, qjs_loader, qjs_check_attributes, NULL);
    JS_SetCanBlock(rt, true);

    /* exit on unhandled promise rejections */
    JS_SetHostPromiseRejectionTracker(rt, js_std_promise_rejection_tracker, NULL);

    if (!empty_run) {
        js_std_add_helpers(ctx, argc - optind, argv + optind);
        js_std_set_finish_turn(rt, !interactive);   /* as in Bun */

        /* make 'std' and 'os' visible to non module code */
        if (load_std || interactive || (!standalone && !compile_file && !expr && optind >= argc)) {
            const char *str =
                "import * as bjson from 'qjs:bjson';\n"
                "import * as std from 'qjs:std';\n"
                "import * as os from 'qjs:os';\n"
                "globalThis.bjson = bjson;\n"
                "globalThis.std = std;\n"
                "globalThis.os = os;\n";
            eval_buf(ctx, str, strlen(str), "<input>", JS_EVAL_TYPE_MODULE);
        }

        for(i = 0; i < include_count; i++) {
            if (eval_file(ctx, include_list[i], 0))
                goto fail;
        }

        if (standalone) {
            if (run_bundle(ctx))
                goto fail;
        } else if (compile_file) {
            if (compile_bundle(ctx, slashes(compile_file), exe ? exe : exebuf, out, module))
                goto fail;
            goto done;
        } else if (expr) {
            extern const char *qjs_expr;
            int flags = (is_module(ctx, "<cmdline>", expr, strlen(expr), qjs_lang) ? module != 0 : module > 0) ? JS_EVAL_TYPE_MODULE : 0;
            qjs_expr = expr;
            if (eval_buf(ctx, expr, strlen(expr), "<cmdline>", flags | qjs_lang))
                goto fail;
        } else if (optind >= argc) {
            /* interactive mode */
            interactive = 1;
        } else {
            const char *filename = slashes(argv[optind]);
            if (!strcmp(filename, "-")) {
                if (eval_stream(ctx, "<stdin>", stdin, module))
                    goto fail;
            } else {
                if (eval_file(ctx, filename, module))
                    goto fail;
            }
        }
        if (interactive) {
            JS_SetHostPromiseRejectionTracker(rt, NULL, NULL);
            if (start_repl(ctx))
                goto fail;
        }
        r = js_std_loop(ctx);
        if (r) {
            if (JS_HasException(ctx))
                js_std_dump_error(ctx);
            goto fail;
        }
    }

done:
    if (dump_memory) {
        JSMemoryUsage stats;
        JS_ComputeMemoryUsage(rt, &stats);
        JS_DumpMemoryUsage(stdout, &stats, rt);
    }
    /* the process ends here: the system takes the memory back at once, where freeing the
       runtime object by object (and its last GC) was a third of the time of a short run.
       -d, -T and WIRCH_FREE_AT_EXIT keep the full teardown, which finds leaks */
    if (!dump_memory && !trace_memory && !getenv("WIRCH_FREE_AT_EXIT")) {
        fflush(stdout);
        fflush(stderr);
        return 0;
    }
    cjs_free(ctx);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);

    if (empty_run && dump_memory) {
        clock_t t[5];
        double best[5] = {0};
        int i, j;
        for (i = 0; i < 100; i++) {
            t[0] = clock();
            rt = JS_NewRuntime();
            t[1] = clock();
            ctx = JS_NewContext(rt);
            t[2] = clock();
            JS_FreeContext(ctx);
            t[3] = clock();
            JS_FreeRuntime(rt);
            t[4] = clock();
            for (j = 4; j > 0; j--) {
                double ms = 1000.0 * (t[j] - t[j - 1]) / CLOCKS_PER_SEC;
                if (i == 0 || best[j] > ms)
                    best[j] = ms;
            }
        }
        printf("\nInstantiation times (ms): %.3f = %.3f+%.3f+%.3f+%.3f\n",
               best[1] + best[2] + best[3] + best[4],
               best[1], best[2], best[3], best[4]);
    }
    return 0;
 fail:
    cjs_free(ctx);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return 1;
}

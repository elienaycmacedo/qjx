/* CommonJS in the command line, as in Bun: the source decides between an ES module and CommonJS
   (see source/syntax/ts/quickts_commonjs.h, JS_EVAL_FLAG_COMMONJS), and the two can load each other.
     - require() takes a module of either kind, and JSON. Of an ES module it gives the namespace,
       which it runs now (JS_RequireModule); one with top-level await is refused, as in Bun.
     - import of a CommonJS module runs it while the graph is being loaded, as Bun does, and gives
       module.exports as default (exports.default when exports.__esModule is set) and each of its
       keys as a named export, with their values at that moment.
     - an ES module that uses require, __filename or __dirname gets them from import.meta.
     - the main file is CommonJS when it is a .cjs or .cts, or when it is not an ES module and uses
       module, exports, require, __filename, __dirname or a top-level this; else it stays a script.
   The modules are kept in require.cache, by their file name. Included from qjs.c. */
#ifndef QJS_COMMONJS_H
#define QJS_COMMONJS_H

static const char cjs_source[] =
    "(function (N) {\n"
    "'use strict';\n"
    "const cache = { __proto__: null };\n"
    "let main;\n"
    "const slash = c => c === '/' || (N.win && c === '\\\\');\n"
    "const dirOf = f => { let i = f.length; while (i > 0 && !slash(f[i - 1])) i--; if (i === 0) return '.';\n"
    "  if (i === 1 || (N.win && i === 3 && f[1] === ':')) return f.slice(0, i); return f.slice(0, i - 1); };\n"
    "const paths = d => { const r = []; for (;;) { if (!/(?:^|[\\\\/])node_modules$/.test(d)) r.push(d + (slash(d[d.length - 1]) ? '' : N.sep) + 'node_modules');\n"
    "  const up = dirOf(d); if (up === d || up === '.') return r; d = up; } };\n"
    "class Module {\n"
    "  constructor(id, parent) { this.id = id; this.path = dirOf(id); this.exports = {}; this.filename = id; this.loaded = false;\n"
    "    this.children = []; this.paths = paths(this.path); this.parent = parent; if (parent) parent.children.push(this); }\n"
    "  require(spec) { return load(this.filename, spec, this); }\n"
    "}\n"
    "function makeRequire(from, mod) {\n"
    "  const require = function require(spec) { return load(from, spec, mod); };\n"
    "  require.resolve = spec => N.resolve(from, String(spec));\n"
    "  require.cache = cache;\n"
    "  Object.defineProperty(require, 'main', { get: () => main, enumerable: true, configurable: true });\n"
    "  return require;\n"
    "}\n"
    "function load(from, spec, parent) {\n"
    "  if (typeof spec !== 'string') throw new TypeError('The \"id\" argument must be of type string');\n"
    "  const file = N.resolve(from, spec), hit = cache[file];\n"
    "  if (hit) return hit.exports;\n"
    "  if (/\\.json$/i.test(file)) { const m = new Module(file, parent); m.exports = JSON.parse(N.read(file)); cache[file] = m; m.loaded = true; return m.exports; }\n"
    "  N.parent = parent;\n"
    "  const ns = N.requireModule(from, spec);\n"
    "  const now = cache[file];\n"
    "  return now ? now.exports : ns;\n"
    "}\n"
    "function run(fn, file, isMain) {\n"
    "  const parent = N.parent; N.parent = undefined;\n"
    "  const m = new Module(file, parent);\n"
    "  if (isMain) { main = m; m.id = '.'; }\n"
    "  cache[file] = m;\n"
    "  const require = makeRequire(file, m), args = [m.exports, require, m, file, dirOf(file)];\n"
    "  if (fn.meta || fn.imports) args.push(N.meta(file, require, isMain));\n"
    "  if (fn.imports) for (let i = 0; i < fn.imports.length; i += 2) args.push(load(file, fn.imports[i], m)[fn.imports[i + 1]]);\n"
    "  try { Reflect.apply(fn, m.exports, args); } catch (e) { delete cache[file]; throw e; }\n"
    "  m.loaded = true;\n"
    "  return m.exports;\n"
    "}\n"
    "const names = e => e === null || (typeof e !== 'object' && typeof e !== 'function') ? [] : Object.keys(e).filter(k => k !== 'default');\n"
    "return { run, makeRequire, names };\n"
    "})\n";

char *js_path_to_url(const char *path);   /* quickjs-libc.c */

static _Thread_local JSValue cjs_rt;   /* what cjs_source returns, for qjs_ctx */
static _Thread_local bool cjs_ready;

static JSValue cjs_resolve(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    const char *from = JS_ToCString(ctx, argv[0]), *spec = from ? JS_ToCString(ctx, argv[1]) : NULL;
    char *n = NULL;
    JSValue r;

    if (!spec) {
        JS_FreeCString(ctx, from);
        return JS_EXCEPTION;
    }
    qjs_requiring = true;
    n = qjs_normalize(ctx, from, spec, NULL);
    qjs_requiring = false;
    if (!n) {
        r = JS_EXCEPTION;
    } else if (is_file(n) || (strchr(n, ':') && !strchr(n, '/') && !strchr(n, '\\')) ||
               !strcmp(n, "react") || !strcmp(n, "react/jsx-runtime") || !strcmp(n, "react/jsx-dev-runtime")) {
        /* the last ones: the JSX runtime that wirch has when no package gives one */
        r = JS_NewString(ctx, n);
    } else {
        r = JS_NewError(ctx);
        if (!JS_IsException(r)) {
            char buf[1024];
            snprintf(buf, sizeof buf, "Cannot find module '%s' from '%s'", spec, from);
            JS_DefinePropertyValueStr(ctx, r, "message", JS_NewString(ctx, buf), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
            JS_DefinePropertyValueStr(ctx, r, "code", JS_NewString(ctx, "MODULE_NOT_FOUND"), JS_PROP_C_W_E);
            r = JS_Throw(ctx, r);
        }
    }
    js_free(ctx, n);
    JS_FreeCString(ctx, from);
    JS_FreeCString(ctx, spec);
    return r;
}

static JSValue cjs_read(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    const char *name = JS_ToCString(ctx, argv[0]);
    size_t n;
    uint8_t *buf;
    JSValue r;

    if (!name)
        return JS_EXCEPTION;
    buf = js_load_file(ctx, &n, name);
    if (!buf) {
        r = JS_ThrowReferenceError(ctx, "could not load '%s'", name);
    } else {
        /* a byte order mark is not part of the text */
        r = n >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF ? JS_NewStringLen(ctx, (char *)buf + 3, n - 3)
                                                                          : JS_NewStringLen(ctx, (char *)buf, n);
        js_free(ctx, buf);
    }
    JS_FreeCString(ctx, name);
    return r;
}

static JSValue cjs_require_module(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    const char *from = JS_ToCString(ctx, argv[0]), *spec = from ? JS_ToCString(ctx, argv[1]) : NULL;
    JSValue r;

    if (!spec) {
        JS_FreeCString(ctx, from);
        return JS_EXCEPTION;
    }
    qjs_requiring = true;
    r = JS_RequireModule(ctx, from, spec, JS_UNDEFINED);
    qjs_requiring = false;
    if (JS_IsUndefined(r))
        r = JS_ThrowTypeError(ctx, "require() async module \"%s\" is unsupported. use \"await import()\" instead.", spec);
    JS_FreeCString(ctx, from);
    JS_FreeCString(ctx, spec);
    return r;
}

static JSValue cjs_meta_of(JSContext *ctx, const char *file, JSValueConst require, bool is_main);

static JSValue cjs_meta(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    const char *file = JS_ToCString(ctx, argv[0]);
    JSValue r;
    if (!file)
        return JS_EXCEPTION;
    r = cjs_meta_of(ctx, file, argv[1], JS_ToBool(ctx, argv[2]));
    JS_FreeCString(ctx, file);
    return r;
}

static const JSCFunctionListEntry cjs_natives[] = {
    JS_CFUNC_DEF("resolve", 2, cjs_resolve),
    JS_CFUNC_DEF("read", 1, cjs_read),
    JS_CFUNC_DEF("requireModule", 2, cjs_require_module),
    JS_CFUNC_DEF("meta", 3, cjs_meta),
};

/* The runtime of cjs_source, made once for the main context of the thread */
static JSValue cjs_get(JSContext *ctx)
{
    JSValue f, n, r;
    if (cjs_ready && ctx == qjs_ctx)
        return JS_DupValue(ctx, cjs_rt);
    f = JS_Eval(ctx, cjs_source, sizeof cjs_source - 1, "<commonjs>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT);
    if (JS_IsException(f))
        return f;
    n = JS_NewObject(ctx);
    if (JS_IsException(n)) {
        JS_FreeValue(ctx, f);
        return n;
    }
    JS_SetPropertyFunctionList(ctx, n, cjs_natives, countof(cjs_natives));
#ifdef _WIN32
    JS_SetPropertyStr(ctx, n, "win", JS_TRUE);
    JS_SetPropertyStr(ctx, n, "sep", JS_NewString(ctx, "\\"));
#else
    JS_SetPropertyStr(ctx, n, "win", JS_FALSE);
    JS_SetPropertyStr(ctx, n, "sep", JS_NewString(ctx, "/"));
#endif
    r = JS_Call(ctx, f, JS_UNDEFINED, 1, (JSValueConst *)&n);
    JS_FreeValue(ctx, f);
    JS_FreeValue(ctx, n);
    if (!JS_IsException(r) && ctx == qjs_ctx) {
        cjs_rt = JS_DupValue(ctx, r);
        cjs_ready = true;
    }
    return r;
}

static void cjs_free(JSContext *ctx)
{
    if (cjs_ready && ctx == qjs_ctx) {
        JS_FreeValue(ctx, cjs_rt);
        cjs_ready = false;
    }
}

/* require(), for an ES module or a CommonJS one of `file` */
static JSValue cjs_make_require(JSContext *ctx, const char *file)
{
    JSValue rt = cjs_get(ctx), f, r, args[2];
    if (JS_IsException(rt))
        return rt;
    f = JS_GetPropertyStr(ctx, rt, "makeRequire");
    args[0] = JS_NewString(ctx, file);
    args[1] = JS_UNDEFINED;
    r = JS_IsException(f) ? f : JS_Call(ctx, f, rt, 2, (JSValueConst *)args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, f);
    JS_FreeValue(ctx, rt);
    return r;
}

/* import.meta.require, for an ES module that uses require, __filename or __dirname */
static int cjs_set_meta_require(JSContext *ctx, JSModuleDef *m)
{
    JSAtom a = JS_GetModuleName(ctx, m);
    const char *name = JS_AtomToCString(ctx, a);
    JSValue meta, req;
    int ret = -1;

    JS_FreeAtom(ctx, a);
    if (!name)
        return -1;
    if (*name == '<') {
        JS_FreeCString(ctx, name);
        return 0;
    }
    meta = JS_GetImportMeta(ctx, m);
    if (!JS_IsException(meta)) {
        req = cjs_make_require(ctx, name);
        if (!JS_IsException(req) &&
            JS_DefinePropertyValueStr(ctx, meta, "require", req, JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE) >= 0)
            ret = 0;
        JS_FreeValue(ctx, meta);
    }
    JS_FreeCString(ctx, name);
    return ret;
}

/* The import.meta that a CommonJS module asks for */
static JSValue cjs_meta_of(JSContext *ctx, const char *file, JSValueConst require, bool is_main)
{
    JSValue meta = JS_NewObject(ctx);
    const char *base = file, *q;
    size_t len;
    char *url;

    if (JS_IsException(meta))
        return meta;
    for (q = file; *q; q++)
        if (*q == '/' || *q == '\\')
            base = q + 1;
    len = base - file;
    if (len > 1 && file[len - 2] != ':')
        len--;
    url = js_path_to_url(file);
    JS_SetPropertyStr(ctx, meta, "url", JS_NewString(ctx, url ? url : file));
    free(url);
    JS_SetPropertyStr(ctx, meta, "main", JS_NewBool(ctx, is_main));
    JS_SetPropertyStr(ctx, meta, "path", JS_NewString(ctx, file));
    JS_SetPropertyStr(ctx, meta, "filename", JS_NewString(ctx, file));
    JS_SetPropertyStr(ctx, meta, "dir", JS_NewStringLen(ctx, file, len));
    JS_SetPropertyStr(ctx, meta, "dirname", JS_NewStringLen(ctx, file, len));
    JS_SetPropertyStr(ctx, meta, "file", JS_NewString(ctx, base));
    JS_SetPropertyStr(ctx, meta, "require", JS_DupValue(ctx, require));
    return meta;
}

/* Runs a CommonJS module: its module.exports */
static JSValue cjs_run(JSContext *ctx, JSValueConst fn, const char *file, bool is_main)
{
    JSValue rt = cjs_get(ctx), run, r, args[3];
    if (JS_IsException(rt))
        return rt;
    run = JS_GetPropertyStr(ctx, rt, "run");
    args[0] = JS_DupValue(ctx, fn);
    args[1] = JS_NewString(ctx, file);
    args[2] = JS_NewBool(ctx, is_main);
    r = JS_IsException(run) ? run : JS_Call(ctx, run, rt, 3, (JSValueConst *)args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, run);
    JS_FreeValue(ctx, rt);
    return r;
}

/* The ES module that stands for a CommonJS one: [exports, names] */
static int cjs_module_init(JSContext *ctx, JSModuleDef *m)
{
    JSValue priv = JS_GetModulePrivateValue(ctx, m), exports, names, v, esm;
    int64_t i, n = 0;
    int ret = -1;

    exports = JS_GetPropertyUint32(ctx, priv, 0);
    names = JS_GetPropertyUint32(ctx, priv, 1);
    if (JS_IsException(exports) || JS_IsException(names) || JS_GetLength(ctx, names, &n))
        goto done;
    esm = JS_IsObject(exports) ? JS_GetPropertyStr(ctx, exports, "__esModule") : JS_FALSE;
    if (JS_IsException(esm))
        goto done;
    v = JS_ToBool(ctx, esm) ? JS_GetPropertyStr(ctx, exports, "default") : JS_DupValue(ctx, exports);
    JS_FreeValue(ctx, esm);
    if (JS_IsException(v) || JS_SetModuleExport(ctx, m, "default", v) < 0)
        goto done;
    for (i = 0; i < n; i++) {
        JSValue k = JS_GetPropertyInt64(ctx, names, i);
        const char *s = JS_IsException(k) ? NULL : JS_ToCString(ctx, k);
        if (!s) {
            JS_FreeValue(ctx, k);
            goto done;
        }
        v = JS_GetPropertyStr(ctx, exports, s);
        if (JS_IsException(v)) {
            JS_FreeCString(ctx, s);
            JS_FreeValue(ctx, k);
            goto done;
        }
        ret = JS_SetModuleExport(ctx, m, s, v);
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, k);
        if (ret < 0)
            goto done;
    }
    ret = 0;
done:
    JS_FreeValue(ctx, exports);
    JS_FreeValue(ctx, names);
    JS_FreeValue(ctx, priv);
    return ret;
}

static bool cjs_code_file(const char *name)
{
    static const char *const ext[] = { ".js", ".cjs", ".mjs", ".ts", ".cts", ".mts", ".jsx", ".tsx" };
    for (size_t i = 0; i < countof(ext); i++)
        if (js__has_suffix(name, ext[i]))
            return true;
    return false;
}

static int cjs_file_flags(const char *name)
{
    if (js__has_suffix(name, ".cjs") || js__has_suffix(name, ".cts"))
        return JS_EVAL_FLAG_FILE_CJS;
    if (js__has_suffix(name, ".mjs") || js__has_suffix(name, ".mts"))
        return JS_EVAL_FLAG_FILE_ESM;
    return 0;
}

/* Compiles a file either way: a module, or the function of a CommonJS module */
static JSValue cjs_compile(JSContext *ctx, const char *name, const char *buf, size_t len, int file)
{
    return JS_Eval(ctx, buf, len, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY | JS_EVAL_FLAG_COMMONJS |
                   (file ? file : cjs_file_flags(name)) | qjs_flags(name));
}

/* The loader for a file of code: an ES module, or one made of a CommonJS module that runs now */
static JSModuleDef *cjs_load(JSContext *ctx, const char *name)
{
    size_t len;
    char *buf = (char *)js_load_file(ctx, &len, name);
    JSValue v, exports, rt, f, names, priv;
    JSModuleDef *m;

    if (!buf) {
        JS_ThrowReferenceError(ctx, "could not load module filename '%s'", name);
        return NULL;
    }
    v = cjs_compile(ctx, name, buf, len, 0);
    js_free(ctx, buf);
    if (JS_IsException(v))
        return NULL;
    if (JS_VALUE_GET_TAG(v) == JS_TAG_MODULE) {
        m = JS_VALUE_GET_PTR(v);
        if (js_module_set_import_meta(ctx, v, false, false) < 0 || cjs_set_meta_require(ctx, m) < 0) {
            JS_FreeValue(ctx, v);
            return NULL;
        }
        JS_FreeValue(ctx, v);   /* the module is already in the context's list */
        return m;
    }
    exports = cjs_run(ctx, v, name, false);
    JS_FreeValue(ctx, v);
    if (JS_IsException(exports))
        return NULL;
    rt = cjs_get(ctx);
    f = JS_IsException(rt) ? JS_EXCEPTION : JS_GetPropertyStr(ctx, rt, "names");
    names = JS_IsException(f) ? JS_EXCEPTION : JS_Call(ctx, f, rt, 1, (JSValueConst *)&exports);
    JS_FreeValue(ctx, f);
    JS_FreeValue(ctx, rt);
    m = JS_IsException(names) ? NULL : JS_NewCModule(ctx, name, cjs_module_init);
    if (m) {
        int64_t i, n = 0;
        if (JS_AddModuleExport(ctx, m, "default") < 0 || JS_GetLength(ctx, names, &n) < 0)
            m = NULL;
        for (i = 0; m && i < n; i++) {
            JSValue k = JS_GetPropertyInt64(ctx, names, i);
            const char *s = JS_IsException(k) ? NULL : JS_ToCString(ctx, k);
            if (!s || JS_AddModuleExport(ctx, m, s) < 0)
                m = NULL;
            JS_FreeCString(ctx, s);
            JS_FreeValue(ctx, k);
        }
    }
    if (m) {
        priv = JS_NewArray(ctx);
        if (JS_IsException(priv) || JS_SetPropertyUint32(ctx, priv, 0, JS_DupValue(ctx, exports)) < 0 ||
            JS_SetPropertyUint32(ctx, priv, 1, JS_DupValue(ctx, names)) < 0 || JS_SetModulePrivateValue(ctx, m, priv) < 0)
            m = NULL;
    }
    JS_FreeValue(ctx, exports);
    JS_FreeValue(ctx, names);
    return m;
}
#endif

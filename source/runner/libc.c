// The engine's std, os and bjson, without touching quickjs-libc.c: only what it calls is replaced here.
// - every evaluated file (import, std.loadScript, os.Worker, std.evalScript with a filename) accepts
//   TypeScript and JSX by its name;
// - the event loop also serves Atomics.waitAsync.
#include "host.h"
#include "paths.h"
#define JS_Eval(ctx, s, n, name, flags) JS_Eval(ctx, s, n, name, (flags) | qjs_flags(name))
#define JS_SetModuleLoaderFunc2(rt, norm, load, check, opaque) JS_SetModuleLoaderFunc2(rt, norm, qjs_loader, qjs_check_attributes, opaque)
#define JS_ExecutePendingJob qjs_job
#include "quickjs-libc.c"
#undef JS_ExecutePendingJob

// A waiter in waitAsync is woken from another thread, and the loop only knows timers, reads and workers: while someone
// is waiting, a short timer brings the loop back here. With no deadline and nothing else alive, the process may end.
static _Thread_local int64_t tick;
static JSValue nothing(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *av) { return JS_UNDEFINED; }
int qjs_job(JSRuntime *rt, JSContext **pctx)
{
    JSThreadState *ts = js_get_thread_state(rt); JSOSTimer *th; struct list_head *el; int64_t ms; int r = JS_ExecutePendingJob(rt, pctx), others = 0;
    if (r) return r;
    ms = JS_PollAsyncWaiters(rt);
    if (JS_IsJobPending(rt)) return JS_ExecutePendingJob(rt, pctx);
    if (ms < 0) return 0;
    list_for_each(el, &ts->os_timers) { th = list_entry(el, JSOSTimer, link); if (th->timer_id == tick) return 0; others |= !th->unref; }
    if (ms == INT64_MAX && !others && list_empty(&ts->os_rw_handlers) && !js_has_live_ports(ts) && !(qjs_test && test262_busy(qjs_test))) return 0;
    if (!(th = js_mallocz_rt(rt, sizeof *th))) return 0;
    th->timer_id = tick = -1 - (ts->next_timer_id++ & INT32_MAX); th->delay = ms < 4 ? ms : 4; th->timeout = js__hrtime_ms() + th->delay;
    th->func = JS_NewCFunction(qjs_ctx, nothing, "", 0); list_add_tail(&th->link, &ts->os_timers);
    ts->can_js_os_poll = true; return 0;
}

/* global console and timers: base.js, with what it needs on the native side. */
static const uint8_t base_code[] = {
#embed "base.qbc"
};
static JSValue n_write(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    int fd = 1; size_t n; const char *s; FILE *f;
    if (JS_ToInt32(ctx, &fd, a[0]) || !(s = JS_ToCStringLen(ctx, &n, a[1]))) return JS_EXCEPTION;
    f = fd == 2 ? stderr : stdout; if (f == stderr) fflush(stdout);
#ifdef _WIN32
    HANDLE h = (HANDLE)_get_osfhandle(fd); DWORD mode, k; size_t i = 0;
    if (GetFileType(h) == FILE_TYPE_CHAR && GetConsoleMode(h, &mode)) {
        fflush(f);
        for (; i < n; i += k) if (!WriteConsoleA(h, s + i, n - i > 1 << 14 ? 1 << 14 : (DWORD)(n - i), &k, NULL) || !k) break;
    } else
#endif
    fwrite(s, 1, n, f);
    fflush(f); JS_FreeCString(ctx, s); return JS_UNDEFINED;
}
static JSValue n_is_tty(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { int fd = 0; JS_ToInt32(ctx, &fd, a[0]); return JS_NewBool(ctx, isatty(fd)); }
static JSValue n_now(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return JS_NewFloat64(ctx, js__hrtime_ns() / 1e6); }
static JSValue n_class(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    JSAtom at; JSValue v;
    if (JS_IsProxy(a[0])) return JS_NewString(ctx, "Proxy");
    at = JS_GetClassName(JS_GetRuntime(ctx), JS_GetClassID(a[0])); v = JS_AtomToString(ctx, at); JS_FreeAtom(ctx, at); return v;
}
static JSValue n_target(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { JSValue v = argc > 1 && JS_ToBool(ctx, a[1]) ? JS_GetProxyHandler(ctx, a[0]) : JS_GetProxyTarget(ctx, a[0]); if (JS_IsException(v)) { JS_FreeValue(ctx, JS_GetException(ctx)); return JS_NULL; } return v; }   /* null: revoked */
static JSValue n_func_name(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return JS_GetSourceFunctionName(ctx, a[0]); }
static JSValue n_iterator_rest(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return argc > 1 ? JS_NewBool(ctx, JS_IsPairIterator(a[0])) : JS_PreviewMapIterator(ctx, a[0], false); }
static JSValue n_promise(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return JS_NewInt32(ctx, JS_PromiseState(ctx, a[0])); }
static JSValue n_context(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return JS_GetAsyncContext(ctx); }
static JSValue n_set_context(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { JS_SetAsyncContext(ctx, a[0]); return JS_UNDEFINED; }
static JSValue n_timer_start(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    JSThreadState *ts = js_get_thread_state(JS_GetRuntime(ctx)); JSValue r;
    ts->can_js_os_poll = true;
    r = js_os_setTimeout(ctx, this_, 2, a, JS_ToBool(ctx, a[2]));
    if (!JS_IsException(r) && argc > 3 && JS_ToBool(ctx, a[3])) list_entry(ts->os_timers.prev, JSOSTimer, link)->immediate = 1;   /* setImmediate */
    return r;
}
static JSValue n_timer_ref(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    int id; JSOSTimer *th;
    if (JS_ToInt32(ctx, &id, a[0])) return JS_EXCEPTION;
    if ((th = find_timer_by_id(js_get_thread_state(JS_GetRuntime(ctx)), id))) th->unref = !JS_ToBool(ctx, a[1]);
    return JS_UNDEFINED;
}
static const uint8_t console_code[] = {
#embed "console.qbc"
}, inspect_code[] = {
#embed "inspect.qbc"
};
static JSValue n_embedded(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)   /* only when someone uses it */
{
    const char *s = JS_ToCString(ctx, a[0]); JSValue f; int con;
    if (!s) return JS_EXCEPTION;
    con = !strcmp(s, "console"); JS_FreeCString(ctx, s);
    f = JS_ReadObject(ctx, con ? console_code : inspect_code, con ? sizeof console_code : sizeof inspect_code, JS_READ_OBJ_BYTECODE);
    return JS_IsException(f) ? f : JS_EvalFunction(ctx, f);
}
const char *qjs_expr;   /* the text of -e */
static JSValue n_source_text(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    const char *p = JS_ToCString(ctx, a[0]); size_t n; uint8_t *s; JSValue v = JS_UNDEFINED;
    if (!p) return JS_EXCEPTION;
    if (!strcmp(p, "<cmdline>")) { if (qjs_expr) v = JS_NewString(ctx, qjs_expr); }
    else if ((s = js_load_file(ctx, &n, p))) { if (n < 8 << 20) v = JS_NewStringLen(ctx, (char *)s, n); js_free(ctx, s); }
    JS_FreeCString(ctx, p); return v;
}
static JSValue n_promise_result(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { return JS_PromiseResult(ctx, a[0]); }
static const JSCFunctionListEntry natives[] = {
    JS_CFUNC_DEF("write", 2, n_write), JS_CFUNC_DEF("isTTY", 1, n_is_tty), JS_CFUNC_DEF("now", 0, n_now), JS_CFUNC_DEF("classOf", 1, n_class), JS_CFUNC_DEF("proxyTarget", 1, n_target), JS_CFUNC_DEF("sourceText", 1, n_source_text), JS_CFUNC_DEF("funcName", 1, n_func_name), JS_CFUNC_DEF("embedded", 1, n_embedded), JS_CFUNC_DEF("promiseResult", 1, n_promise_result), JS_CFUNC_DEF("iteratorRest", 1, n_iterator_rest), JS_CFUNC_DEF("promiseState", 1, n_promise),
    JS_CFUNC_DEF("context", 0, n_context), JS_CFUNC_DEF("setContext", 1, n_set_context), JS_CFUNC_DEF("timerStart", 3, n_timer_start), JS_CFUNC_DEF("timerStop", 1, js_os_clearTimeout), JS_CFUNC_DEF("timerRef", 2, n_timer_ref),
};
int qjs_base(JSContext *ctx)
{
    JSValue f = JS_ReadObject(ctx, base_code, sizeof base_code, JS_READ_OBJ_BYTECODE), a[2], r;
    if (!JS_IsException(f)) f = JS_EvalFunction(ctx, f);
    JS_SetOwnErrorStack(JS_GetRuntime(ctx), "wirch:");   /* error.stack as in Bun; --test262 does not come through here */
    a[0] = JS_NewObject(ctx); a[1] = JS_GetGlobalObject(ctx); JS_SetPropertyFunctionList(ctx, a[0], natives, countof(natives));
    r = JS_IsException(f) ? f : JS_Call(ctx, f, JS_UNDEFINED, 2, (JSValueConst *)a);
    JS_FreeValue(ctx, a[0]); JS_FreeValue(ctx, a[1]); JS_FreeValue(ctx, f); JS_FreeValue(ctx, r);
    return JS_IsException(r) ? -1 : 0;
}

/* js_std_await, but without spinning forever when nothing else can settle the promise. */
JSValue qjs_await(JSContext *ctx, JSValue obj)
{
    JSRuntime *rt = JS_GetRuntime(ctx); JSThreadState *ts = js_get_thread_state(rt); JSContext *c; int r;
    while (JS_IsPromise(obj) && JS_PromiseState(ctx, obj) == JS_PROMISE_PENDING) {
        if ((r = qjs_job(rt, &c)) < 0) js_std_dump_error(c);
        if (r) continue;
        js_std_promise_rejection_check(ctx);
        if (ts->can_js_os_poll && !js_os_poll(ctx)) continue;
        JS_FreeValue(ctx, obj);
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "top-level await: the promise was never settled");
    }
    return js_std_await(ctx, obj);
}

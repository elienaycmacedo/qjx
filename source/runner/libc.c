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

/* console.Console and util.inspect, in JavaScript, read at their first use; the global console and the timers are in console.c. */
static const uint8_t console_code[] = {
#embed "console.qbc"
}, inspect_code[] = {
#embed "inspect.qbc"
};
const char *qjs_expr;   /* the text of -e */
static JSValue load_embedded(JSContext *ctx, bool console)
{
    JSValue f = JS_ReadObject(ctx, console ? console_code : inspect_code, console ? sizeof console_code : sizeof inspect_code, JS_READ_OBJ_BYTECODE);
    return JS_IsException(f) ? f : JS_EvalFunction(ctx, f);
}
#include "console.c"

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

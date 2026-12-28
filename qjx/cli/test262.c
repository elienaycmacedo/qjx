/* The $262 object of test262. It exists only when the CLI gets --test262; nothing here is reachable in normal use.
   Each agent is a thread with its own runtime; the shared state lives in the Host, tied to the main runtime. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef QJS_THREADS   /* the qjs executable uses this file without libuv */
#include "host.h"
int test262_busy(void *at);
#else
#include "core.h"
#endif

typedef struct Report { struct Report *next; char s[]; } Report;
typedef struct Agent { struct Agent *next; uv_thread_t tid; struct Host *host; char *script; JSValue fn, sab; uint8_t *buf; size_t size; int32_t val; int pending, done; } Agent;
/* The runtime's opaque: the main one has a null self, an agent's points to it. */
typedef struct Host { uv_mutex_t lock; uv_cond_t cond; Agent *agents; Report *reports; int ending; } Host;
typedef struct Where { Host *host; Agent *self; } Where;
static JSValue make(JSContext *ctx);

static void agent_main(void *p)
{
    Agent *a = p; Host *h = a->host; Where at = { h, a }; JSRuntime *rt = JS_NewRuntime(); JSContext *ctx = rt ? JS_NewContext(rt) : NULL, *c; JSValue v; int k;
    if (ctx) {
        JS_SetMaxStackSize(rt, 512 * 1024); JS_SetRuntimeOpaque(rt, &at); JS_SetCanBlock(rt, true); core_intrinsics(ctx);
        v = make(ctx); JS_FreeValue(ctx, v);
        v = JS_Eval(ctx, a->script, strlen(a->script), "<agent>", JS_EVAL_TYPE_GLOBAL); if (JS_IsException(v)) JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, v);
        for (;;) {
            int64_t ms; int end;
            while ((k = JS_ExecutePendingJob(rt, &c)) != 0) if (k < 0) JS_FreeValue(c, JS_GetException(c));
            if (JS_IsUndefined(a->fn)) {   /* finished, except for Atomics.waitAsync */
                ms = JS_PollAsyncWaiters(rt); uv_mutex_lock(&h->lock); end = h->ending; uv_mutex_unlock(&h->lock);
                if (JS_IsJobPending(rt)) continue;
                if (ms < 0 || end) break;
                uv_sleep(ms < 5 ? (unsigned)ms : 5); continue;
            }
            uv_mutex_lock(&h->lock); while (!a->pending) uv_cond_wait(&h->cond, &h->lock);
            a->pending = 0; uv_cond_broadcast(&h->cond); uv_mutex_unlock(&h->lock);
            JSValue f = a->fn, arg[2] = { JS_NewArrayBuffer(ctx, a->buf, a->size, 0, NULL, NULL, true), JS_NewInt32(ctx, a->val) };
            a->fn = JS_UNDEFINED; v = JS_Call(ctx, f, JS_UNDEFINED, 2, (JSValueConst *)arg);
            JS_FreeValue(ctx, f); JS_FreeValue(ctx, arg[0]); JS_FreeValue(ctx, arg[1]); if (JS_IsException(v)) JS_FreeValue(ctx, JS_GetException(ctx));
            JS_FreeValue(ctx, v);
        }
        JS_FreeContext(ctx);
    }
    if (rt) JS_FreeRuntime(rt);
    uv_mutex_lock(&h->lock); a->done = 1; a->pending = 0; uv_cond_broadcast(&h->cond); uv_mutex_unlock(&h->lock);
}
enum { START, GET_REPORT, BROADCAST, REPORT, LEAVING, RECEIVE, SLEEP, NOW };
static JSValue agent_fn(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *av, int what)
{
    Where *at = JS_GetRuntimeOpaque(JS_GetRuntime(ctx)); Host *h = at->host; Agent *a = at->self; const char *s; JSValue v = JS_UNDEFINED; int32_t n;
    if (what <= BROADCAST ? a != NULL : what <= RECEIVE && !a) return JS_ThrowTypeError(ctx, "funcao de agente chamada no lugar errado");
    switch (what) {
    case START:
        if (!(s = JS_ToCString(ctx, av[0])) || !(a = calloc(1, sizeof *a))) return JS_EXCEPTION;
        if ((a->script = malloc(strlen(s) + 1))) strcpy(a->script, s); JS_FreeCString(ctx, s); a->host = h; a->fn = a->sab = JS_UNDEFINED;
        if (uv_thread_create(&a->tid, agent_main, a)) { free(a->script); free(a); return JS_ThrowInternalError(ctx, "thread"); }
        a->next = h->agents; h->agents = a; break;
    case GET_REPORT: {
        Report *r; uv_mutex_lock(&h->lock); if ((r = h->reports)) h->reports = r->next; uv_mutex_unlock(&h->lock);
        v = r ? JS_NewString(ctx, r->s) : JS_NULL; free(r); break; }
    case BROADCAST: {
        size_t size; uint8_t *buf = JS_GetArrayBuffer(ctx, &size, av[0]);
        if (!buf || JS_ToInt32(ctx, &n, av[1])) return JS_EXCEPTION;
        uv_mutex_lock(&h->lock);
        for (a = h->agents; a; a = a->next) if (!a->done) { JS_FreeValue(ctx, a->sab); a->sab = JS_DupValue(ctx, av[0]); a->buf = buf; a->size = size; a->val = n; a->pending = 1; }
        uv_cond_broadcast(&h->cond);
        for (a = h->agents; a; ) if (a->pending) { uv_cond_wait(&h->cond, &h->lock); a = h->agents; } else a = a->next;
        uv_mutex_unlock(&h->lock); break; }
    case REPORT: {
        Report *r, **p; size_t k; if (!(s = JS_ToCStringLen(ctx, &k, av[0]))) return JS_EXCEPTION;
        r = malloc(sizeof *r + k + 1); memcpy(r->s, s, k + 1); r->next = NULL; JS_FreeCString(ctx, s);
        uv_mutex_lock(&h->lock); for (p = &h->reports; *p; p = &(*p)->next) ; *p = r; uv_mutex_unlock(&h->lock); break; }
    case RECEIVE: JS_FreeValue(ctx, a->fn); a->fn = JS_DupValue(ctx, av[0]); break;
    case SLEEP: if (JS_ToInt32(ctx, &n, av[0])) return JS_EXCEPTION; uv_sleep(n); break;
    case NOW: v = JS_NewFloat64(ctx, uv_hrtime() / 1e6);
    }
    return v;
}
static JSValue fn262(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *av, int what)
{
    JSContext *c; const char *s; size_t n; JSValue v;
    switch (what) {
    case 0:
        if (!(c = JS_NewContext(JS_GetRuntime(ctx)))) return JS_ThrowOutOfMemory(ctx);
        core_intrinsics(c); JS_SetContextOpaque(c, JS_GetContextOpaque(ctx)); v = make(c); JS_FreeContext(c); return v;   /* v keeps the context alive */
    case 1: JS_DetachArrayBuffer(ctx, av[0]); return JS_NULL;
    case 2: if (!(s = JS_ToCStringLen(ctx, &n, av[0]))) return JS_EXCEPTION; v = JS_Eval(ctx, s, n, "<evalScript>", JS_EVAL_TYPE_GLOBAL); JS_FreeCString(ctx, s); return v;
    case 3: JS_RunGC(JS_GetRuntime(ctx)); return JS_UNDEFINED;
    default: return JS_NULL;   /* IsHTMLDDA */
    }
}
static JSValue print(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *av) { const char *s = JS_ToCString(ctx, av[0]); if (!s) return JS_EXCEPTION; puts(s); fflush(stdout); JS_FreeCString(ctx, s); return JS_UNDEFINED; }
/* %AbstractModuleSource%, and the module that has a source of it (INTERPRETING.md) */
static const char SOURCE_CLASS[] = "(class AbstractModuleSource { constructor() { throw new TypeError('abstract') } get [Symbol.toStringTag]() { return undefined } })";
static int source_init(JSContext *ctx, JSModuleDef *m) { return 0; }
JSModuleDef *test262_source(JSContext *ctx)
{
    static const char make_source[] = "Object.create(Object.create($262.AbstractModuleSource.prototype))";
    JSModuleDef *m = JS_NewCModule(ctx, TEST262_SOURCE, source_init); JSValue v;
    if (!m) return NULL;
    v = JS_Eval(ctx, make_source, sizeof make_source - 1, "<host>", JS_EVAL_TYPE_GLOBAL); if (JS_IsException(v)) return NULL;
    JS_SetModuleSource(ctx, m, v); return m;
}
static JSValue make(JSContext *ctx)   /* creates $262 in the realm of ctx and returns it */
{
    static const char *const names[] = { "createRealm", "detachArrayBuffer", "evalScript", "gc", "IsHTMLDDA" }, *const agent[] = { "start", "getReport", "broadcast", "report", "leaving", "receiveBroadcast", "sleep", "monotonicNow" };
    static const uint8_t len[] = { 0, 1, 1, 0, 0 }, alen[] = { 1, 0, 2, 1, 0, 1, 1, 0 };
    JSValue g = JS_GetGlobalObject(ctx), o = JS_NewObject(ctx), ag = JS_NewObject(ctx), f;
    for (int i = 0; i < 5; i++) { f = JS_NewCFunctionMagic(ctx, fn262, names[i], len[i], JS_CFUNC_generic_magic, i); if (i == 4) JS_SetIsHTMLDDA(ctx, f); JS_SetPropertyStr(ctx, o, names[i], f); }
    for (int i = 0; i < 8; i++) JS_SetPropertyStr(ctx, ag, agent[i], JS_NewCFunctionMagic(ctx, agent_fn, agent[i], alen[i], JS_CFUNC_generic_magic, i));
    JS_SetPropertyStr(ctx, o, "AbstractModuleSource", JS_Eval(ctx, SOURCE_CLASS, sizeof SOURCE_CLASS - 1, "<host>", JS_EVAL_TYPE_GLOBAL));
    JS_SetPropertyStr(ctx, o, "agent", ag); JS_SetPropertyStr(ctx, o, "global", JS_DupValue(ctx, g));
    JS_DefinePropertyValueStr(ctx, g, "print", JS_NewCFunction(ctx, print, "print", 1), JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE);
    JS_DefinePropertyValueStr(ctx, g, "$262", JS_DupValue(ctx, o), JS_PROP_C_W_E & ~JS_PROP_ENUMERABLE); JS_FreeValue(ctx, g); return o;
}
void *test262_new(JSContext *ctx)
{
    Where *at = calloc(1, sizeof *at + sizeof(Host));
    if (at) { at->host = (Host *)(at + 1); uv_mutex_init(&at->host->lock); uv_cond_init(&at->host->cond); JS_SetRuntimeOpaque(JS_GetRuntime(ctx), at); JS_FreeValue(ctx, make(ctx)); }
    return at;
}
void test262_free(JSContext *ctx, void *at)
{
    Host *h = at ? ((Where *)at)->host : NULL; Agent *a; Report *r;
    if (!h) return;
    uv_mutex_lock(&h->lock); h->ending = 1; uv_mutex_unlock(&h->lock);
    for (; (a = h->agents); free(a)) { uv_thread_join(&a->tid); h->agents = a->next; JS_FreeValue(ctx, a->sab); free(a->script); }
    for (; (r = h->reports); free(r)) h->reports = r->next;
    uv_mutex_destroy(&h->lock); uv_cond_destroy(&h->cond); free(at);
}
#ifdef QJS_THREADS
int test262_busy(void *at)
{
    Host *h = ((Where *)at)->host; int n = 0; uv_mutex_lock(&h->lock); for (Agent *a = h->agents; a; a = a->next) n += !a->done; uv_mutex_unlock(&h->lock); return n;
}
#endif

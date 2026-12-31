/* What qjs.c, libc.c and test262.c share. No libuv: threads and the clock come from the engine's cutils.h. */
#ifndef QJS_HOST_H
#define QJS_HOST_H
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "wirch.h"
#include "cutils.h"
#include "quicktemporal.h"
#ifdef WIRCH_NO_INTL
#define core_intrinsics(ctx) JS_AddIntrinsicTemporal(ctx, NULL)
#else
#include "quickintl.h"
extern int (*js_std_zone_changed)(const char *name);   /* quickjs-libc.c: std.setenv("TZ", ...) */
#define core_intrinsics(ctx) (js_std_zone_changed = JS_SetLocalZone, JS_AddIntrinsicIntl(ctx) || JS_AddIntrinsicTemporal(ctx, JS_GetIntlTemporalHost()))
#endif
/* the global console and the timers (console.c); what they hold goes with the context, also in a worker */
int qjs_base(JSContext *ctx);
void qjs_base_free(JSContext *ctx);
#define JS_FreeContext(ctx) (qjs_base_free(ctx), JS_FreeContext(ctx))
/* .ts, .tsx, .jsx... by the name; --ts and --jsx apply to what has no file ("<cmdline>", "<stdin>", "<evalScript>") */
extern int qjs_lang;
extern bool qjs_pure;   /* a context with only the language */
int qjs_tsconfig(const char *name);   /* the flags that its tsconfig.json gives a TypeScript file, see tsconfig.h */
static inline int qjs_flags(const char *name)
{
    int f = *name == '<' ? qjs_lang : qjs_pure ? quickts_eval_flags(name) : quickts_file_flags(name); size_t n = strlen(name);
    if ((f & JS_EVAL_FLAG_TYPESCRIPT) && *name != '<')
        f |= qjs_tsconfig(name);
    return f || qjs_pure || *name == '<' || n < 3 || strcmp(name + n - 3, ".js") ? f : JS_EVAL_FLAG_JSX;   /* .js accepts JSX, as in Bun */
}
JSModuleDef *qjs_loader(JSContext *ctx, const char *name, void *opaque, JSValueConst attributes);
int qjs_check_attributes(JSContext *ctx, void *opaque, JSValueConst attributes);
int qjs_job(JSRuntime *rt, JSContext **pctx);   /* JS_ExecutePendingJob plus the wait of Atomics.waitAsync */
extern _Thread_local JSContext *qjs_ctx;   /* the main context of this thread */
#define TEST262_SOURCE "<module source>"
JSModuleDef *test262_source(JSContext *ctx);
void *test262_new(JSContext *ctx);
void test262_free(JSContext *ctx, void *at);
int test262_busy(void *at);   /* an agent is still running */
extern void *qjs_test;
/* test262.c's agents use the engine's threads under libuv's names */
#define uv_thread_t js_thread_t
#define uv_mutex_t js_mutex_t
#define uv_cond_t js_cond_t
#define uv_mutex_init js_mutex_init
#define uv_mutex_destroy js_mutex_destroy
#define uv_mutex_lock js_mutex_lock
#define uv_mutex_unlock js_mutex_unlock
#define uv_cond_init js_cond_init
#define uv_cond_destroy js_cond_destroy
#define uv_cond_wait js_cond_wait
#define uv_cond_broadcast js_cond_broadcast
#define uv_thread_create(t, f, a) js_thread_create(t, f, a, 0)
#define uv_thread_join(t) js_thread_join(*(t))
#define uv_hrtime js__hrtime_ns
#ifdef _WIN32
#define uv_sleep(ms) Sleep(ms)
#else
#include <time.h>
static inline void uv_sleep(unsigned ms) { struct timespec t = { ms / 1000, ms % 1000 * 1000000L }; nanosleep(&t, NULL); }
#endif
#endif

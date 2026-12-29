/* The engine as a program in another language sees it: through the C API of quickjs.h and the
 * shim of source/export, with the sources of `zig build static` (quickjs.c, libregexp.c,
 * libunicode.c, dtoa.c, qts_shim.c) and nothing of the command line. Built by `zig build bench` as output/bin/bench-embed; run.js runs it. Each benchmark
 * warms up, then runs in growing batches for MS milliseconds of CPU time (the first argument, 500 by
 * default; on Windows, of time), and prints the time of one call as "@bench " and JSON, as child.js does. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "quickjs.h"
#ifdef _WIN32
#include <windows.h>
static double now_ms(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}
#else
#include <time.h>
static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); /* CPU time, as child.js measures */
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}
#endif

static double budget = 500;
static JSRuntime *rt;
static JSContext *ctx;
static JSValue fn_add, fn_loop, obj;

static void check(JSValue v, const char *what)
{
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(ctx);
        const char *s = JS_ToCString(ctx, e);
        fprintf(stderr, "%s: %s\n", what, s ? s : "exception");
        exit(1);
    }
}

static JSValue eval(const char *code)
{
    JSValue v = JS_Eval(ctx, code, strlen(code), "<bench>", JS_EVAL_TYPE_GLOBAL);
    check(v, code);
    return v;
}

/* the benchmarks: each does one unit of work */
static void b_runtime(void)
{
    JSRuntime *r = JS_NewRuntime();
    JSContext *c = JS_NewContext(r);
    JS_FreeContext(c);
    JS_FreeRuntime(r);
}

static void b_eval(void)
{
    JS_FreeValue(ctx, eval("1 + 2 * 3"));
}

static void b_eval_function(void)
{
    JS_FreeValue(ctx, eval("(function (a, b) { let s = 0; for (let i = a; i < b; i++) s += i; return s; })(0, 10)"));
}

static void b_call_js(void)
{
    JSValue a[2] = { JS_NewInt32(ctx, 1), JS_NewInt32(ctx, 2) };
    JSValue r = JS_Call(ctx, fn_add, JS_UNDEFINED, 2, a);
    check(r, "call");
    JS_FreeValue(ctx, r);
}

static int calls;
static JSValue native_inc(JSContext *c, JSValueConst this_val, int argc, JSValueConst *argv)
{
    calls++;
    return JS_NewInt32(c, calls);
}

static void b_call_c_from_js(void) /* 1000 calls a run */
{
    JSValue r = JS_Call(ctx, fn_loop, JS_UNDEFINED, 0, NULL);
    check(r, "loop");
    JS_FreeValue(ctx, r);
}

static void b_properties(void)
{
    JS_SetPropertyStr(ctx, obj, "count", JS_NewInt32(ctx, 7));
    JSValue v = JS_GetPropertyStr(ctx, obj, "count");
    int32_t n;
    JS_ToInt32(ctx, &n, v);
    JS_FreeValue(ctx, v);
}

static void b_strings(void)
{
    JSValue s = JS_NewString(ctx, "the quick brown fox jumps over the lazy dog");
    const char *c = JS_ToCString(ctx, s);
    JS_FreeCString(ctx, c);
    JS_FreeValue(ctx, s);
}

static void b_json(void)
{
    static const char text[] = "{\"id\":42,\"name\":\"Tuxpo\",\"tags\":[\"a\",\"b\",\"c\"],\"ok\":true,\"ratio\":0.5}";
    JSValue v = JS_ParseJSON(ctx, text, sizeof text - 1, "<json>");
    check(v, "json");
    JSValue s = JS_JSONStringify(ctx, v, JS_UNDEFINED, JS_UNDEFINED);
    JS_FreeValue(ctx, s);
    JS_FreeValue(ctx, v);
}

/* The shim of source/export (qts_*.c): what a binding in another language calls, one function
   call per step, where C code gets the inline macros of quickjs.h. */
JSValue qts_DupValue(JSContext *ctx, JSValueConst v);
void qts_FreeValue(JSContext *ctx, JSValue v);
int32_t qts_ValueGetTag(JSValueConst v);
JSValue qts_NewFloat64(JSContext *ctx, double d);
double qts_ValueGetFloat64(JSValueConst v);
JSValue qts_NewInt32(JSContext *ctx, int32_t val);
int32_t qts_ValueGetInt(JSValueConst v);

static volatile double sink_d;
static volatile int32_t sink_i;

static void b_shim_dup_free(void)
{
    for (int i = 0; i < 1000; i++)
        qts_FreeValue(ctx, qts_DupValue(ctx, obj));
}

static void b_shim_tags(void)
{
    JSValue v[4] = { obj, JS_NewInt32(ctx, 7), JS_NewFloat64(ctx, 0.5), JS_TRUE };
    int32_t t = 0;
    for (int i = 0; i < 1000; i++)
        t += qts_ValueGetTag(v[i & 3]);
    sink_i = t;
}

static void b_shim_doubles(void)
{
    double d = 0;
    for (int i = 0; i < 1000; i++)
        d = qts_ValueGetFloat64(qts_NewFloat64(ctx, d + 0.25));
    sink_d = d;
}

static void b_shim_ints(void)
{
    int32_t n = 0;
    for (int i = 0; i < 1000; i++)
        n = qts_ValueGetInt(qts_NewInt32(ctx, n + 1));
    sink_i = n;
}

static void measure(const char *name, void (*fn)(void), double per)
{
    double t, spent = 0;
    long n = 1, total = 0;
    for (double w = 0; w < budget / 5; n *= 2) {
        t = now_ms();
        for (long i = 0; i < n; i++) fn();
        w += now_ms() - t;
    }
    n = 1;
    while (spent < budget) {
        t = now_ms();
        for (long i = 0; i < n; i++) fn();
        spent += now_ms() - t;
        total += n;
        if (spent < budget / 10) n *= 2;
    }
    printf("@bench {\"name\":\"embed: %s\",\"value\":%.3f,\"unit\":\"ns\",\"better\":\"lower\"}\n", name, spent / total * 1e6 / per);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    if (argc > 1)
        budget = atof(argv[1]);
    rt = JS_NewRuntime();
    ctx = JS_NewContext(rt);
    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "inc", JS_NewCFunction(ctx, native_inc, "inc", 0));
    JS_FreeValue(ctx, global);
    fn_add = eval("(function (a, b) { return a + b; })");
    fn_loop = eval("(function () { let s = 0; for (let i = 0; i < 1000; i++) s += inc(); return s; })");
    obj = JS_NewObject(ctx);

    measure("new runtime and context", b_runtime, 1);
    measure("eval an expression", b_eval, 1);
    measure("eval a function and call it", b_eval_function, 1);
    measure("call a JS function from C", b_call_js, 1);
    measure("call a C function from JS", b_call_c_from_js, 1000);
    measure("set and get a property from C", b_properties, 1);
    measure("string to C and back", b_strings, 1);
    measure("parse and stringify JSON", b_json, 1);
    measure("shim: dup and free an object", b_shim_dup_free, 1000);
    measure("shim: read a tag", b_shim_tags, 1000);
    measure("shim: a double in and out", b_shim_doubles, 1000);
    measure("shim: an int in and out", b_shim_ints, 1000);

    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, fn_loop);
    JS_FreeValue(ctx, fn_add);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return 0;
}

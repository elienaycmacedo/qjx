/*
 * quickts static linking: exported versions of the static inline helpers,
 * value macros, and struct sizes of quickjs.h so a host language (such as
 * Free Pascal in Kepler.QuickJs) never depends on internal inline bodies,
 * reference-count header offsets, or per-target JSValue layouts.
 *
 * Portable across clang (Linux) and clang-cl (Windows) with -Wall -Wextra.
 */
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#include "quickjs.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/* ========================================================================= */
/* Special JSValue constants                                                 */
/* ========================================================================= */

JSValue qts_Null(void)
{
    return JS_NULL;
}

JSValue qts_Undefined(void)
{
    return JS_UNDEFINED;
}

JSValue qts_False(void)
{
    return JS_FALSE;
}

JSValue qts_True(void)
{
    return JS_TRUE;
}

JSValue qts_Exception(void)
{
    return JS_EXCEPTION;
}

JSValue qts_Uninitialized(void)
{
    return JS_UNINITIALIZED;
}

/* ========================================================================= */
/* Low-level JSValue constructors and accessors                              */
/* ========================================================================= */

JSValue qts_MkVal(int32_t tag, int32_t val)
{
    return JS_MKVAL(tag, val);
}

JSValue qts_MkPtr(int32_t tag, void *p)
{
    return JS_MKPTR(tag, p);
}

int32_t qts_ValueGetTag(JSValueConst v)
{
    return JS_VALUE_GET_TAG(v);
}

int32_t qts_ValueGetNormTag(JSValueConst v)
{
    return JS_VALUE_GET_NORM_TAG(v);
}

int32_t qts_ValueGetInt(JSValueConst v)
{
    return JS_VALUE_GET_INT(v);
}

int32_t qts_ValueGetBool(JSValueConst v)
{
    return JS_VALUE_GET_BOOL(v);
}

double qts_ValueGetFloat64(JSValueConst v)
{
    return JS_VALUE_GET_FLOAT64(v);
}

int64_t qts_ValueGetShortBigInt(JSValueConst v)
{
    return (int64_t)JS_VALUE_GET_SHORT_BIG_INT(v);
}

void *qts_ValueGetPtr(JSValueConst v)
{
    return JS_VALUE_GET_PTR(v);
}

int qts_ValueHasRefCount(JSValueConst v)
{
    return JS_VALUE_HAS_REF_COUNT(v);
}

int qts_ValueIsNaN(JSValueConst v)
{
    return JS_VALUE_IS_NAN(v);
}

/* ========================================================================= */
/* Typed JSValue constructors                                                */
/* ========================================================================= */

JSValue qts_NewBool(JSContext *ctx, int val)
{
    return JS_NewBool(ctx, val);
}

JSValue qts_NewInt32(JSContext *ctx, int32_t val)
{
    return JS_NewInt32(ctx, val);
}

JSValue qts_NewCatchOffset(JSContext *ctx, int32_t val)
{
    return JS_NewCatchOffset(ctx, val);
}

JSValue qts_NewInt64(JSContext *ctx, int64_t val)
{
    return JS_NewInt64(ctx, val);
}

JSValue qts_NewUint32(JSContext *ctx, uint32_t val)
{
    return JS_NewUint32(ctx, val);
}

JSValue qts_NewFloat64(JSContext *ctx, double d)
{
    return JS_NewFloat64(ctx, d);
}

JSValue qts_NewString(JSContext *ctx, const char *str)
{
    return JS_NewString(ctx, str);
}

/* ========================================================================= */
/* Type predicates                                                           */
/* ========================================================================= */

int qts_IsNumber(JSValueConst v)
{
    return JS_IsNumber(v);
}

int qts_IsBigInt(JSContext *ctx, JSValueConst v)
{
    (void)ctx;
    return JS_IsBigInt(v);
}

int qts_IsBool(JSValueConst v)
{
    return JS_IsBool(v);
}

int qts_IsNull(JSValueConst v)
{
    return JS_IsNull(v);
}

int qts_IsUndefined(JSValueConst v)
{
    return JS_IsUndefined(v);
}

int qts_IsException(JSValueConst v)
{
    return JS_IsException(v);
}

int qts_IsUninitialized(JSValueConst v)
{
    return JS_IsUninitialized(v);
}

int qts_IsString(JSValueConst v)
{
    return JS_IsString(v);
}

int qts_IsSymbol(JSValueConst v)
{
    return JS_IsSymbol(v);
}

int qts_IsObject(JSValueConst v)
{
    return JS_IsObject(v);
}

int qts_IsModule(JSValueConst v)
{
    return JS_VALUE_GET_TAG(v) == JS_TAG_MODULE;
}

/* ========================================================================= */
/* Reference counting                                                        */
/* ========================================================================= */

void qts_FreeValue(JSContext *ctx, JSValue v)
{
    JS_FreeValue(ctx, v);
}

void qts_FreeValueRT(JSRuntime *rt, JSValue v)
{
    JS_FreeValueRT(rt, v);
}

JSValue qts_DupValue(JSContext *ctx, JSValueConst v)
{
    return JS_DupValue(ctx, v);
}

JSValue qts_DupValueRT(JSRuntime *rt, JSValueConst v)
{
    return JS_DupValueRT(rt, v);
}

/* ========================================================================= */
/* Conversions, strings, atoms, properties, C functions, quickts flags       */
/* ========================================================================= */

int qts_ToUint32(JSContext *ctx, uint32_t *pres, JSValueConst val)
{
    return JS_ToUint32(ctx, pres, val);
}

const char *qts_ToCStringLen(JSContext *ctx, size_t *plen, JSValueConst val1)
{
    return JS_ToCStringLen(ctx, plen, val1);
}

const char *qts_ToCString(JSContext *ctx, JSValueConst val1)
{
    return JS_ToCString(ctx, val1);
}

const char *qts_AtomToCString(JSContext *ctx, JSAtom atom)
{
    return JS_AtomToCString(ctx, atom);
}

JSValue qts_GetProperty(JSContext *ctx, JSValueConst this_obj, JSAtom prop)
{
    return JS_GetProperty(ctx, this_obj, prop);
}

int qts_SetProperty(JSContext *ctx, JSValueConst this_obj, JSAtom prop, JSValue val)
{
    return JS_SetProperty(ctx, this_obj, prop, val);
}

JSValue qts_NewCFunction(JSContext *ctx, JSCFunction *func, const char *name, int length)
{
    return JS_NewCFunction(ctx, func, name, length);
}

JSValue qts_NewCFunctionMagic(JSContext *ctx, JSCFunctionMagic *func, const char *name,
                              int length, JSCFunctionEnum cproto, int magic)
{
    return JS_NewCFunctionMagic(ctx, func, name, length, cproto, magic);
}

int qts_EvalFlags(const char *filename)
{
    return quickts_eval_flags(filename);
}

/* ========================================================================= */
/* Struct sizes for ABI layout verification                                  */
/* ========================================================================= */

int qts_SizeOfJSValue(void)
{
    return (int)sizeof(JSValue);
}

int qts_SizeOfJSMallocState(void)
{
    return 0;
}

int qts_SizeOfJSMallocFunctions(void)
{
    return (int)sizeof(JSMallocFunctions);
}

int qts_SizeOfJSMemoryUsage(void)
{
    return (int)sizeof(JSMemoryUsage);
}

int qts_SizeOfJSPropertyEnum(void)
{
    return (int)sizeof(JSPropertyEnum);
}

int qts_SizeOfJSPropertyDescriptor(void)
{
    return (int)sizeof(JSPropertyDescriptor);
}

int qts_SizeOfJSClassExoticMethods(void)
{
    return (int)sizeof(JSClassExoticMethods);
}

int qts_SizeOfJSClassDef(void)
{
    return (int)sizeof(JSClassDef);
}

int qts_SizeOfJSSharedArrayBufferFunctions(void)
{
    return (int)sizeof(JSSharedArrayBufferFunctions);
}

int qts_SizeOfJSCFunctionListEntry(void)
{
    return (int)sizeof(JSCFunctionListEntry);
}

int qts_SizeOfJSPrintValueOptions(void)
{
    return 0;
}

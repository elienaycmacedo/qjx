// Intl (ECMA-402) over the C API of ICU. A single compilation unit: the parts live in quickintl_*.h.
// No global state: everything belongs to the context (prototypes) or to the object (ICU formatters).
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "quickjs-c-atomics.h"
#include "quickintl.h"
#include "unicode/ucal.h"
#include "unicode/uchar.h"
#include "unicode/ucol.h"
#include "unicode/ucurr.h"
#include "unicode/unorm2.h"
#include "unicode/uenum.h"
#include "unicode/uformattedvalue.h"
#include "unicode/uloc.h"
#include "unicode/uregion.h"
#include "unicode/uscript.h"
#include "unicode/unumberformatter.h"
#include "unicode/unumberrangeformatter.h"
#include "unicode/unumsys.h"
#include "unicode/upluralrules.h"
#include "unicode/ustring.h"
#include "unicode/udatpg.h"

#define TAG(s) JS_PROP_STRING_DEF("[Symbol.toStringTag]", s, JS_PROP_CONFIGURABLE)
#define countof(x) (sizeof(x) / sizeof((x)[0]))
enum { I_COLLATOR, I_NUMBER, I_PLURAL, I_DATE, I_RELATIVE, I_LIST, I_NAMES, I_SEGMENTER, I_DURATION, I_LOCALE, I_SEGMENTS, I_SEGMENT_ITER, I_COUNT, I_CACHE, I_ITERATOR };   /* the last three are not classes: the legacy symbol, the cached formatters and Symbol.iterator */
static JSClassID intl_id(int kind) { return JS_GetIntlClassID() + kind; }
static int intl_ready(JSContext *ctx);
/* an object of an Intl class for new.target: its prototype may come from the realm of new.target,
   whose Intl may not be made yet */
static JSValue intl_object(JSContext *ctx, JSValueConst target, JSClassID id)
{
    JSContext *realm = JS_GetFunctionRealm(ctx, target);
    if (!realm || (realm != ctx && intl_ready(realm))) return JS_EXCEPTION;
    return JS_NewObjectFromCtor(ctx, target, id);
}
int quickintl_canonicalize(const char *tag, char *out, int size);
void quickintl_chinese_format(UDateFormat *f);
void *quickintl_zone_open(const UChar *id);   /* the local time zone of Date, without a calendar (quickintl_icu.cpp) */
void quickintl_zone_close(void *z);
int quickintl_zone_offset(void *z, double t, int local, int32_t *raw, int32_t *dst);
int quickintl_zone_transition(void *z, double t, int next, double *out);
int quickintl_zone_name(void *z, int daylight, const char *locale, UChar *out, int size);   /* the Chinese calendar of Temporal for a formatter (quickintl_icu.cpp) */

/* ---------- values and options ---------- */
#define TAG_MAX 1024   /* the whole tag, with extensions */
#define LOC_MAX 160    /* language-script-region and the -u- keys that apply */
enum { NONE = -1, FAIL = -2 };

static void put(JSContext *ctx, JSValue o, const char *k, JSValue v) { JS_DefinePropertyValueStr(ctx, o, k, v, JS_PROP_C_W_E); }
static void put_str(JSContext *ctx, JSValue o, const char *k, const char *s) { put(ctx, o, k, JS_NewString(ctx, s)); }
static JSValue u16(JSContext *ctx, const UChar *s, int n) { return JS_NewStringUTF16(ctx, (const uint16_t *)s, n); }
static JSValue icu_error(JSContext *ctx, UErrorCode e) { return e == U_MEMORY_ALLOCATION_ERROR ? JS_ThrowOutOfMemory(ctx) : JS_ThrowRangeError(ctx, "ICU: %s", u_errorName(e)); }
/* GetOptionsObject; with coerce, CoerceOptionsToObject */
static JSValue options_object(JSContext *ctx, JSValueConst v, int coerce)
{
    if (JS_IsUndefined(v)) return JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsObject(v)) return JS_DupValue(ctx, v);
    return coerce ? JS_ToObject(ctx, v) : JS_ThrowTypeError(ctx, "options argument is not an object or undefined");
}
/* A list of names is a single string, "a|b|c"; the functions work with the position. */
static int enum_find(const char *list, const char *s, size_t n)
{
    for (int i = 0; ; i++) {
        const char *e = strchr(list, '|'); size_t k = e ? (size_t)(e - list) : strlen(list);
        if (k == n && !memcmp(list, s, n)) return i;
        if (!e) return NONE;
        list = e + 1;
    }
}
static const char *enum_name(const char *list, int i, char *buf)   /* buf of at least 32 */
{
    const char *e; for (; i; i--) list = strchr(list, '|') + 1;
    e = strchr(list, '|'); snprintf(buf, 32, "%.*s", (int)(e ? e - list : (int)strlen(list)), list); return buf;
}
static void put_enum(JSContext *ctx, JSValue o, const char *k, const char *list, int i) { char b[32]; if (i >= 0) put_str(ctx, o, k, enum_name(list, i, b)); }
static int enum_error(JSContext *ctx, const char *name, const char *list)   /* x must be either "a", "b", or "c" */
{
    char m[512]; int n = snprintf(m, sizeof m, "%s must be ", name), count = 1, i; const char *p; char b[32];
    for (p = list; *p; p++) count += *p == '|';
    if (count > 1 && strncmp(list, "cardinal", 8) && enum_find("hourCycle|weekday|era|year|month|day|dayPeriod|hour|minute|second|timeZoneName|dateStyle|timeStyle", name, strlen(name)) < 0) n += snprintf(m + n, sizeof m - n, "either ");
    for (i = 0; i < count; i++) n += snprintf(m + n, sizeof m - n, "%s\"%s\"", !i ? "" : i < count - 1 ? ", " : count > 2 ? ", or " : " or ", enum_name(list, i, b));
    JS_ThrowRangeError(ctx, "%s", m); return FAIL;
}
/* The string of an option: NULL and *err = 0 if it is undefined. Free it with JS_FreeCString. */
static const char *opt_text(JSContext *ctx, JSValueConst o, const char *name, int *err)
{
    JSValue v = JS_GetPropertyStr(ctx, o, name); const char *s = NULL; size_t n;
    *err = JS_IsException(v);
    if (!*err && !JS_IsUndefined(v)) { s = JS_ToCStringLen(ctx, &n, v); *err = !s; if (s && strlen(s) != n) { JS_FreeCString(ctx, s); s = JS_ToCString(ctx, JS_UNDEFINED); } }
    JS_FreeValue(ctx, v); return s;
}
static int opt_enum(JSContext *ctx, JSValueConst o, const char *name, const char *list, int def)
{
    int err, i; const char *s = opt_text(ctx, o, name, &err);
    if (!s) return err ? FAIL : def;
    i = enum_find(list, s, strlen(s)); JS_FreeCString(ctx, s); return i == NONE ? enum_error(ctx, name, list) : i;
}
static int opt_bool(JSContext *ctx, JSValueConst o, const char *name, int def)
{
    JSValue v = JS_GetPropertyStr(ctx, o, name); int b;
    if (JS_IsException(v)) return FAIL;
    b = JS_IsUndefined(v) ? def : JS_ToBool(ctx, v); JS_FreeValue(ctx, v); return b;
}
static int number_in(JSContext *ctx, JSValue v, const char *name, int min, int max, int def)   /* DefaultNumberOption; consumes v */
{
    double d;
    if (JS_IsException(v)) return FAIL;
    if (JS_IsUndefined(v)) return def;
    if (JS_ToFloat64(ctx, &d, v)) { JS_FreeValue(ctx, v); return FAIL; }
    JS_FreeValue(ctx, v);
    if (!(d >= min && d <= max)) { JS_ThrowRangeError(ctx, "%s is out of range", name); return FAIL; }
    return (int)floor(d);
}
static int opt_num(JSContext *ctx, JSValueConst o, const char *name, int min, int max, int def) { return number_in(ctx, JS_GetPropertyStr(ctx, o, name), name, min, max, def); }

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
/* A list of strings that becomes a JS array, sorted and without duplicates if asked. */
typedef struct { char **s; int n, max, oom; } Texts;
static void texts_add(Texts *t, const char *s)
{
    if (t->n == t->max) { int m = t->max ? t->max * 2 : 16; char **p = realloc(t->s, m * sizeof *p); if (!p) { t->oom = 1; return; } t->s = p; t->max = m; }
    if ((t->s[t->n] = malloc(strlen(s) + 1))) strcpy(t->s[t->n++], s); else t->oom = 1;
}
static void texts_free(Texts *t) { while (t->n) free(t->s[--t->n]); free(t->s); memset(t, 0, sizeof *t); }
static JSValue texts_array(JSContext *ctx, Texts *t, int sort)   /* consumes t */
{
    JSValue a = t->oom ? JS_ThrowOutOfMemory(ctx) : JS_NewArray(ctx); int k = 0;
    if (sort && t->n) qsort(t->s, t->n, sizeof *t->s, by_text);
    if (!JS_IsException(a)) for (int i = 0; i < t->n; i++) if (!sort || !i || strcmp(t->s[i], t->s[i - 1])) JS_DefinePropertyValueUint32(ctx, a, k++, JS_NewString(ctx, t->s[i]), JS_PROP_C_W_E);
    texts_free(t); return a;
}

#include "quickintl_locale.h"
#include "quickintl_number.h"
#include "quickintl_date.h"
#include "quickintl_text.h"
#include "quickintl_duration.h"

/* ---------- registration ---------- */
typedef struct { const char *name; int len; JSCFunction *ctor; const JSCFunctionListEntry *proto, *statics; uint8_t nproto, nstatics; JSClassFinalizer *fin; JSClassGCMark *mark; int call; } Service;   /* call: allowed without new */
static const Service services[I_COUNT] = {
    [I_LOCALE] = { "Locale", 1, locale_new, locale_proto, NULL, countof(locale_proto), 0, locale_free },
    [I_NUMBER] = { "NumberFormat", 0, number_new, number_proto, supported_of_number, countof(number_proto), 1, number_free, number_mark, 1 },
    [I_COLLATOR] = { "Collator", 0, collator_new, collator_proto, supported_of_collator, countof(collator_proto), 1, collator_free, collator_mark, 1 },
    [I_RELATIVE] = { "RelativeTimeFormat", 0, relative_new, relative_proto, supported_of_relative, countof(relative_proto), 1, relative_free },
    [I_LIST] = { "ListFormat", 0, list_new, list_proto, supported_of_list, countof(list_proto), 1, list_free },
    [I_NAMES] = { "DisplayNames", 2, names_new, names_proto, supported_of_names, countof(names_proto), 1, names_free },
    [I_SEGMENTER] = { "Segmenter", 0, segmenter_new, segmenter_proto, supported_of_segmenter, countof(segmenter_proto), 1, segmenter_free },
    [I_DATE] = { "DateTimeFormat", 0, date_new, date_proto, supported_of_date, countof(date_proto), 1, date_free, date_mark, 1 },
    [I_DURATION] = { "DurationFormat", 0, duration_new, duration_proto, supported_of_duration, countof(duration_proto), 1, duration_free },
    [I_PLURAL] = { "PluralRules", 0, plural_new, plural_proto, supported_of_plural, countof(plural_proto), 1, plural_free },
};
static const uint8_t order[] = { I_COLLATOR, I_DATE, I_NAMES, I_DURATION, I_LIST, I_LOCALE, I_NUMBER, I_PLURAL, I_RELATIVE, I_SEGMENTER };
static const JSCFunctionListEntry intl_funcs[] = {
    JS_CFUNC_DEF("getCanonicalLocales", 1, get_canonical_locales),
    JS_CFUNC_DEF("supportedValuesOf", 1, supported_values_of), TAG("Intl"),
};
/* The methods that already exist in the engine and that ECMA-402 redefines. */
static const struct { const char *owner, *name; JSCFunctionMagic *f; uint8_t len, magic; } methods[] = {
    { "Number", "toLocaleString", number_locale_string, 0, 0 }, { "BigInt", "toLocaleString", number_locale_string, 0, 1 },
    { "Date", "toLocaleString", date_locale_string, 0, 0 }, { "Date", "toLocaleDateString", date_locale_string, 0, 1 }, { "Date", "toLocaleTimeString", date_locale_string, 0, 2 },
    { "String", "localeCompare", locale_compare, 1, 0 }, { "String", "toLocaleLowerCase", locale_case, 0, 0 }, { "String", "toLocaleUpperCase", locale_case, 0, 1 }, { "String", "normalize", text_normalize, 0, 0 },
};
/* each method checks that Intl is made, since it makes objects of the Intl classes */
static JSValue locale_method(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int i)
{
    return intl_ready(ctx) ? JS_EXCEPTION : methods[i].f(ctx, this_, argc, a, methods[i].magic);
}
static JSValue temporal_locale_lazy(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    return intl_ready(ctx) ? JS_EXCEPTION : temporal_locale_string(ctx, this_, argc, a);
}
static void replace_methods(JSContext *ctx)
{
    JSValue g = JS_GetGlobalObject(ctx);
    for (int i = 0; i < (int)countof(methods); i++) {
        JSValue c = JS_GetPropertyStr(ctx, g, methods[i].owner), p = JS_GetPropertyStr(ctx, c, "prototype");
        JS_DefinePropertyValueStr(ctx, p, methods[i].name, JS_NewCFunctionMagic(ctx, locale_method, methods[i].name, methods[i].len, JS_CFUNC_generic_magic, i), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        JS_FreeValue(ctx, p); JS_FreeValue(ctx, c);
    }
    JS_FreeValue(ctx, g);
}

/* the Intl object, its constructors and the prototypes of its classes, for the context: made at
   the first use of the global Intl (JS_DefinePropertyLazy) or of a method that formats, since
   most programs never use them and they are a good part of the time that a context takes to start */
static JSValue intl_make(JSContext *ctx)
{
    JSRuntime *rt = JS_GetRuntime(ctx); JSValue intl = JS_NewObject(ctx);
    if (JS_IsException(intl)) return intl;
    JS_SetPropertyFunctionList(ctx, intl, intl_funcs, countof(intl_funcs));
    for (int i = 0; i < (int)countof(order); i++) {
        const Service *s = &services[order[i]]; JSClassID id = intl_id(order[i]); JSValue f, p; const JSClassDef def = { s->name, .finalizer = s->fin, .gc_mark = s->mark };
        if (!s->name) continue;
        if (!JS_IsRegisteredClass(rt, id) && JS_NewClass(rt, id, &def)) { JS_FreeValue(ctx, intl); return JS_EXCEPTION; }
        p = JS_NewObject(ctx); f = JS_NewCFunction2(ctx, s->ctor, s->name, s->len, s->call ? JS_CFUNC_generic : JS_CFUNC_constructor, 0);
        JS_SetPropertyFunctionList(ctx, p, s->proto, s->nproto);
        if (s->statics) JS_SetPropertyFunctionList(ctx, f, s->statics, s->nstatics);
        JS_SetConstructorBit(ctx, f, true); JS_SetConstructor(ctx, f, p);
        JS_SetClassProto(ctx, id, p); JS_DefinePropertyValueStr(ctx, intl, s->name, f, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    }
    if (segment_classes(ctx)) { JS_FreeValue(ctx, intl); return JS_EXCEPTION; }
    JS_SetClassProto(ctx, intl_id(I_COUNT), JS_NewSymbol(ctx, "IntlLegacyConstructedSymbol", false));   /* last: the sign that Intl is made (the slot holds null before) */
    return intl;
}

/* before Intl code runs without the global Intl: the classes, through the global Intl if it is
   still there and was never used, or made alone if the program deleted it first */
static int intl_ready(JSContext *ctx)
{
    JSValue v = JS_GetClassProto(ctx, intl_id(I_COUNT)), g, o;
    bool ready = JS_IsSymbol(v);
    JS_FreeValue(ctx, v);
    if (ready) return 0;
    g = JS_GetGlobalObject(ctx); o = JS_GetPropertyStr(ctx, g, "Intl"); JS_FreeValue(ctx, g);
    if (JS_IsException(o)) return -1;
    JS_FreeValue(ctx, o);
    v = JS_GetClassProto(ctx, intl_id(I_COUNT)); ready = JS_IsSymbol(v); JS_FreeValue(ctx, v);
    if (ready) return 0;
    o = intl_make(ctx);
    if (JS_IsException(o)) return -1;
    JS_FreeValue(ctx, o);
    return 0;
}

int JS_AddIntrinsicIntl(JSContext *ctx)
{
    JSValue g = JS_GetGlobalObject(ctx); int r;
    JS_SetHasIntl(ctx, true); replace_methods(ctx); use_local_zone(JS_GetRuntime(ctx)); segment_intrinsics(ctx, g);
    r = JS_DefinePropertyLazy(ctx, g, "Intl", intl_make, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, g); return r;
}

/* Collator, ListFormat, RelativeTimeFormat, DisplayNames, Segmenter and the String methods that depend on the locale. */
#include "unicode/ubrk.h"
#include "unicode/uldnames.h"
#include "unicode/ulistformatter.h"
#include "unicode/ureldatefmt.h"

/* ---------- Collator ---------- */
static const char sensitivities[] = "base|accent|case|variant", case_firsts[] = "upper|lower|false";
typedef struct { char locale[LOC_MAX], id[LOC_MAX], co[40]; int search, sensitivity, punctuation, numeric, first; UCollator *c; JSValue bound; } Collator;
static void collator_free(JSRuntime *rt, JSValueConst v) { Collator *f = JS_GetOpaque(v, intl_id(I_COLLATOR)); if (!f) return; if (f->c) ucol_close(f->c); JS_FreeValueRT(rt, f->bound); js_free_rt(rt, f); }
static void collator_mark(JSRuntime *rt, JSValueConst v, JS_MarkFunc *mark) { Collator *f = JS_GetOpaque(v, intl_id(I_COLLATOR)); if (f) JS_MarkValue(rt, f->bound, mark); }
static int collator_init(JSContext *ctx, Collator *f, JSValueConst locales, JSValueConst options)
{
    Texts t; JSValue o; Key key[3] = { { "kn" }, { "kf" }, { "co" } }; int i; char id[LOC_MAX + 64]; UErrorCode e = U_ZERO_ERROR;
    f->bound = JS_UNDEFINED;
    if (locale_list(ctx, locales, &t)) return -1;
    o = options_object(ctx, options, 1); if (JS_IsException(o)) { texts_free(&t); return -1; }
    if ((f->search = opt_enum(ctx, o, "usage", "sort|search", 0)) == FAIL || opt_enum(ctx, o, "localeMatcher", "lookup|best fit", 1) == FAIL || opt_type(ctx, o, "collation", key[2].opt, 40) == FAIL
        || (i = opt_bool(ctx, o, "numeric", NONE)) == FAIL || (f->first = opt_enum(ctx, o, "caseFirst", case_firsts, NONE)) == FAIL) { texts_free(&t); goto fail; }
    if (i >= 0) strcpy(key[0].opt, i ? "true" : "false");
    if (f->first >= 0) enum_name(case_firsts, f->first, key[1].opt);
    if (resolve_locale(ctx, I_COLLATOR, &t, key, f->search ? 2 : 3, f->locale, f->id)) goto fail;   /* when searching, the collation cannot be chosen */
    f->numeric = !strcmp(key[0].val, "true"); f->first = *key[1].val ? enum_find(case_firsts, key[1].val, strlen(key[1].val)) : 2; strcpy(f->co, !f->search && *key[2].val ? key[2].val : "default");
    if ((f->sensitivity = opt_enum(ctx, o, "sensitivity", sensitivities, 3)) == FAIL || (f->punctuation = opt_bool(ctx, o, "ignorePunctuation", NONE)) == FAIL) goto fail;
    JS_FreeValue(ctx, o); strcpy(id, f->id);
    if (f->search || strcmp(f->co, "default")) uloc_setKeywordValue("collation", f->search ? "search" : uloc_toLegacyType("co", f->co), id, sizeof id, &e);
    f->c = ucol_open(id, &e); ucol_setAttribute(f->c, UCOL_NORMALIZATION_MODE, UCOL_ON, &e);
    ucol_setAttribute(f->c, UCOL_STRENGTH, f->sensitivity == 3 ? UCOL_TERTIARY : f->sensitivity == 1 ? UCOL_SECONDARY : UCOL_PRIMARY, &e);
    if (f->sensitivity == 2) ucol_setAttribute(f->c, UCOL_CASE_LEVEL, UCOL_ON, &e);
    if (f->numeric) ucol_setAttribute(f->c, UCOL_NUMERIC_COLLATION, UCOL_ON, &e);
    ucol_setAttribute(f->c, UCOL_CASE_FIRST, f->first == 0 ? UCOL_UPPER_FIRST : f->first == 1 ? UCOL_LOWER_FIRST : UCOL_OFF, &e);
    if (f->punctuation >= 0) ucol_setAttribute(f->c, UCOL_ALTERNATE_HANDLING, f->punctuation ? UCOL_SHIFTED : UCOL_NON_IGNORABLE, &e); else f->punctuation = ucol_getAttribute(f->c, UCOL_ALTERNATE_HANDLING, &e) == UCOL_SHIFTED;
    if (U_FAILURE(e)) { icu_error(ctx, e); return -1; }
    return 0;
fail:
    JS_FreeValue(ctx, o); return -1;
}
static JSValue collator_make(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_COLLATOR, Collator, collator_init); }
static JSValue collator_new(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return collator_make(ctx, JS_IsConstructor(ctx, target) ? target : JS_UNDEFINED, argc, a); }
static JSValue collator_run(JSContext *ctx, const Collator *f, JSValueConst a, JSValueConst b)
{
    size_t n, m; const uint16_t *s, *t; int r;
    if (!(s = JS_ToCStringLenUTF16(ctx, &n, a))) return JS_EXCEPTION;
    if (!(t = JS_ToCStringLenUTF16(ctx, &m, b))) { JS_FreeCStringUTF16(ctx, s); return JS_EXCEPTION; }
    r = ucol_strcoll(f->c, (const UChar *)s, (int)n, (const UChar *)t, (int)m); JS_FreeCStringUTF16(ctx, s); JS_FreeCStringUTF16(ctx, t); return JS_NewInt32(ctx, r);
}
static JSValue collator_bound(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int magic, JSValue *data) { return collator_run(ctx, JS_GetOpaque(data[0], intl_id(I_COLLATOR)), argc ? a[0] : JS_UNDEFINED, argc > 1 ? a[1] : JS_UNDEFINED); }
static JSValue collator_compare(JSContext *ctx, JSValueConst this_)
{
    Collator *f = intl_this(ctx, this_, I_COLLATOR);
    if (!f) return JS_EXCEPTION;
    if (JS_IsUndefined(f->bound)) f->bound = JS_NewCFunctionData2(ctx, collator_bound, "", 2, 0, 1, &this_);
    return JS_DupValue(ctx, f->bound);
}
static JSValue collator_resolved(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    Collator *f = intl_this(ctx, this_, I_COLLATOR); JSValue o;
    if (!f) return JS_EXCEPTION;
    o = JS_NewObject(ctx); put_str(ctx, o, "locale", f->locale); put_str(ctx, o, "usage", f->search ? "search" : "sort"); put_enum(ctx, o, "sensitivity", sensitivities, f->sensitivity); put(ctx, o, "ignorePunctuation", JS_NewBool(ctx, f->punctuation));
    put_str(ctx, o, "collation", f->co); put(ctx, o, "numeric", JS_NewBool(ctx, f->numeric)); put_enum(ctx, o, "caseFirst", case_firsts, f->first); return o;
}
static const JSCFunctionListEntry collator_proto[] = { JS_CGETSET_DEF("compare", collator_compare, NULL), JS_CFUNC_DEF("resolvedOptions", 0, collator_resolved), TAG("Intl.Collator") };

/* ---------- String methods ---------- */
static JSValue this_text(JSContext *ctx, JSValueConst v, const char *name) { return JS_IsNull(v) || JS_IsUndefined(v) ? JS_ThrowTypeError(ctx, "String.prototype.%s requires that |this| not be null or undefined", name) : JS_ToString(ctx, v); }
static JSValue locale_compare(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int magic)
{
    JSValue s = this_text(ctx, this_, "localeCompare"), t, f, r;
    if (JS_IsException(s)) return s;
    t = JS_ToString(ctx, argc ? a[0] : JS_UNDEFINED); if (JS_IsException(t)) { JS_FreeValue(ctx, s); return t; }
    f = cached(ctx, 4, collator_make, argc > 1 ? argc - 1 : 0, a + 1); r = JS_IsException(f) ? f : collator_run(ctx, JS_GetOpaque(f, intl_id(I_COLLATOR)), s, t);
    if (!JS_IsException(f)) JS_FreeValue(ctx, f);
    JS_FreeValue(ctx, s); JS_FreeValue(ctx, t); return r;
}
static JSValue locale_case(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int upper)
{
    JSValue s = this_text(ctx, this_, upper ? "toLocaleUpperCase" : "toLocaleLowerCase"), r; Texts l; char tag[TAG_MAX], lang[4] = ""; const uint16_t *p; UChar *q = NULL; size_t n; int m, max; UErrorCode e; 
    if (JS_IsException(s)) return s;
    if (locale_list(ctx, argc ? a[0] : JS_UNDEFINED, &l)) { JS_FreeValue(ctx, s); return JS_EXCEPTION; }
    if (l.n) snprintf(tag, sizeof tag, "%s", l.s[0]); else default_locale(tag, sizeof tag);
    m = (int)strcspn(tag, "-"); if (enum_find("tr|az|lt|el", tag, m) >= 0) snprintf(lang, sizeof lang, "%.*s", m, tag);   /* the others have no rule of their own */
    texts_free(&l); p = JS_ToCStringLenUTF16(ctx, &n, s); JS_FreeValue(ctx, s); if (!p) return JS_EXCEPTION;
    for (max = (int)n + 16; ; max = m) {
        UChar *t = js_realloc(ctx, q, (max + 1) * sizeof *q); if (!t) { r = JS_EXCEPTION; break; }
        q = t; e = U_ZERO_ERROR; m = upper ? u_strToUpper(q, max, (const UChar *)p, (int)n, lang, &e) : u_strToLower(q, max, (const UChar *)p, (int)n, lang, &e);
        if (e != U_BUFFER_OVERFLOW_ERROR) { r = U_FAILURE(e) ? icu_error(ctx, e) : u16(ctx, q, m); break; }
    }
    js_free(ctx, q); JS_FreeCStringUTF16(ctx, p); return r;
}

static JSValue text_normalize(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int magic)   /* the ICU table is newer than the engine's */
{
    JSValue s = this_text(ctx, this_, "normalize"), r = JS_EXCEPTION; int form = 0, m; const char *f; const uint16_t *p; UChar *q; size_t n; UErrorCode e = U_ZERO_ERROR; const UNormalizer2 *z;
    if (JS_IsException(s)) return s;
    if (argc && !JS_IsUndefined(a[0])) {
        if (!(f = JS_ToCStringLen(ctx, &n, a[0]))) { JS_FreeValue(ctx, s); return r; }
        form = enum_find("NFC|NFD|NFKC|NFKD", f, n); JS_FreeCString(ctx, f);
        if (form < 0) { JS_FreeValue(ctx, s); return JS_ThrowRangeError(ctx, "argument does not match any normalization form"); }
    }
    z = form == 0 ? unorm2_getNFCInstance(&e) : form == 1 ? unorm2_getNFDInstance(&e) : form == 2 ? unorm2_getNFKCInstance(&e) : unorm2_getNFKDInstance(&e);
    if (U_FAILURE(e)) { JS_FreeValue(ctx, s); return icu_error(ctx, e); }
    if (!(p = JS_ToCStringLenUTF16(ctx, &n, s))) { JS_FreeValue(ctx, s); return r; }
    if (unorm2_isNormalized(z, (const UChar *)p, (int)n, &e)) { JS_FreeCStringUTF16(ctx, p); return s; }
    JS_FreeValue(ctx, s); e = U_ZERO_ERROR; m = unorm2_normalize(z, (const UChar *)p, (int)n, NULL, 0, &e); q = js_malloc(ctx, (m + 1) * sizeof *q);
    if (q) { e = U_ZERO_ERROR; m = unorm2_normalize(z, (const UChar *)p, (int)n, q, m + 1, &e); r = U_FAILURE(e) ? icu_error(ctx, e) : u16(ctx, q, m); js_free(ctx, q); }
    JS_FreeCStringUTF16(ctx, p); return r;
}

/* ---------- ListFormat ---------- */
static const char list_types[] = "conjunction|disjunction|unit", styles3[] = "long|short|narrow";
typedef struct { char locale[LOC_MAX], id[LOC_MAX]; int type, style; UListFormatter *f; UFormattedList *r; } ListFormat;
static void list_free(JSRuntime *rt, JSValueConst v) { ListFormat *f = JS_GetOpaque(v, intl_id(I_LIST)); if (!f) return; if (f->f) ulistfmt_close(f->f); if (f->r) ulistfmt_closeResult(f->r); js_free_rt(rt, f); }
static int list_init(JSContext *ctx, ListFormat *f, JSValueConst locales, JSValueConst options)
{
    Texts t; JSValue o; UErrorCode e = U_ZERO_ERROR; int r = -1;
    if (locale_list(ctx, locales, &t)) return -1;
    o = options_object(ctx, options, 0); if (JS_IsException(o)) { texts_free(&t); return -1; }
    if (opt_enum(ctx, o, "localeMatcher", "lookup|best fit", 1) == FAIL || (f->type = opt_enum(ctx, o, "type", list_types, 0)) == FAIL || (f->style = opt_enum(ctx, o, "style", styles3, 0)) == FAIL) texts_free(&t);
    else if (!resolve_locale(ctx, I_LIST, &t, NULL, 0, f->locale, f->id)) {
        f->f = ulistfmt_openForType(f->id, (UListFormatterType)f->type, (UListFormatterWidth)f->style, &e); f->r = ulistfmt_openResult(&e); if (U_FAILURE(e)) icu_error(ctx, e); else r = 0;
    }
    JS_FreeValue(ctx, o); return r;
}
static JSValue list_new(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_LIST, ListFormat, list_init); }
typedef struct { const UChar **s; int32_t *len; int n, max; } Strings;
static void strings_free(JSContext *ctx, Strings *l) { while (l->n) JS_FreeCStringUTF16(ctx, (const uint16_t *)l->s[--l->n]); js_free(ctx, l->s); js_free(ctx, l->len); }
static int strings_add(JSContext *ctx, Strings *l, JSValueConst v)
{
    size_t n; const uint16_t *s;
    if (l->n == l->max) { int m = l->max * 2 + 8; void *p = js_realloc(ctx, l->s, m * sizeof *l->s), *q; if (!p) return -1; l->s = p; if (!(q = js_realloc(ctx, l->len, m * sizeof *l->len))) return -1; l->len = q; l->max = m; }
    if (!(s = JS_ToCStringLenUTF16(ctx, &n, v))) return -1;
    l->s[l->n] = (const UChar *)s; l->len[l->n++] = (int)n; return 0;
}
static int strings_from(JSContext *ctx, JSValueConst iterable, Strings *l)   /* StringListFromIterable */
{
    JSValue sym, m, it, next, r, v; JSAtom k; int done, err = 0;
    memset(l, 0, sizeof *l);
    if (JS_IsUndefined(iterable)) return 0;
    sym = JS_GetClassProto(ctx, intl_id(I_ITERATOR)); k = JS_ValueToAtom(ctx, sym); JS_FreeValue(ctx, sym); m = JS_GetProperty(ctx, iterable, k); JS_FreeAtom(ctx, k);
    if (JS_IsException(m)) return -1;
    if (!JS_IsFunction(ctx, m)) { JS_FreeValue(ctx, m); JS_ThrowTypeError(ctx, "Type error"); return -1; }
    it = JS_Call(ctx, m, iterable, 0, NULL); JS_FreeValue(ctx, m); if (JS_IsException(it)) return -1;
    if (!JS_IsObject(it)) { JS_FreeValue(ctx, it); JS_ThrowTypeError(ctx, "iterator is not an object"); return -1; }
    next = JS_GetPropertyStr(ctx, it, "next"); if (JS_IsException(next)) { JS_FreeValue(ctx, it); return -1; }
    while (!err) {
        r = JS_Call(ctx, next, it, 0, NULL); if (JS_IsException(r)) { err = 1; break; }
        if (!JS_IsObject(r)) { JS_FreeValue(ctx, r); JS_ThrowTypeError(ctx, "iterator result is not an object"); err = 1; break; }
        v = JS_GetPropertyStr(ctx, r, "done"); done = JS_IsException(v) ? -1 : JS_ToBool(ctx, v); JS_FreeValue(ctx, v);
        if (done) { JS_FreeValue(ctx, r); err = done < 0; break; }
        v = JS_GetPropertyStr(ctx, r, "value"); JS_FreeValue(ctx, r); if (JS_IsException(v)) { err = 1; break; }
        if (!JS_IsString(v)) { JS_ThrowTypeError(ctx, "Iterable passed to ListFormat includes non String"); err = 2; } else if (strings_add(ctx, l, v)) err = 2;
        JS_FreeValue(ctx, v);
    }
    if (err == 2) {   /* closes the iterator, keeping the error */
        JSValue x = JS_GetException(ctx); m = JS_GetPropertyStr(ctx, it, "return"); r = JS_IsFunction(ctx, m) ? JS_Call(ctx, m, it, 0, NULL) : JS_UNDEFINED;
        if (JS_IsException(m) || JS_IsException(r)) JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, m); JS_FreeValue(ctx, r); JS_Throw(ctx, x);
    }
    JS_FreeValue(ctx, next); JS_FreeValue(ctx, it); if (err) { strings_free(ctx, l); return -1; }
    return 0;
}
static const char *list_part(const Span *s, const UChar *t, void *arg) { return s->category == UFIELD_CATEGORY_LIST && s->field == ULISTFMT_ELEMENT_FIELD ? "element" : "literal"; }
static JSValue list_run(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int parts)
{
    ListFormat *f = intl_this(ctx, this_, I_LIST); Strings l; UErrorCode e = U_ZERO_ERROR; const UFormattedValue *u; JSValue r;
    if (!f || strings_from(ctx, a[0], &l)) return JS_EXCEPTION;
    ulistfmt_formatStringsToResult(f->f, l.s, l.len, l.n, f->r, &e); u = ulistfmt_resultAsValue(f->r, &e); strings_free(ctx, &l);
    r = U_FAILURE(e) ? icu_error(ctx, e) : parts ? value_parts(ctx, u, list_part, NULL, 0) : value_text(ctx, u, 0); return r;
}
static JSValue list_resolved(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    ListFormat *f = intl_this(ctx, this_, I_LIST); JSValue o;
    if (!f) return JS_EXCEPTION;
    o = JS_NewObject(ctx); put_str(ctx, o, "locale", f->locale); put_enum(ctx, o, "type", list_types, f->type); put_enum(ctx, o, "style", styles3, f->style); return o;
}
static const JSCFunctionListEntry list_proto[] = { JS_CFUNC_MAGIC_DEF("format", 1, list_run, 0), JS_CFUNC_MAGIC_DEF("formatToParts", 1, list_run, 1), JS_CFUNC_DEF("resolvedOptions", 0, list_resolved), TAG("Intl.ListFormat") };

/* ---------- RelativeTimeFormat ---------- */
typedef struct { char locale[LOC_MAX], id[LOC_MAX], nu[40]; int style, automatic; URelativeDateTimeFormatter *f; UFormattedRelativeDateTime *r; } RelativeFormat;
static void relative_free(JSRuntime *rt, JSValueConst v) { RelativeFormat *f = JS_GetOpaque(v, intl_id(I_RELATIVE)); if (!f) return; if (f->f) ureldatefmt_close(f->f); if (f->r) ureldatefmt_closeResult(f->r); js_free_rt(rt, f); }
static int relative_init(JSContext *ctx, RelativeFormat *f, JSValueConst locales, JSValueConst options)
{
    Texts t; JSValue o; Key key = { "nu" }; UErrorCode e = U_ZERO_ERROR; char id[LOC_MAX + 64]; UNumberFormat *nf; int r = -1;
    if (locale_list(ctx, locales, &t)) return -1;
    o = options_object(ctx, options, 1); if (JS_IsException(o)) { texts_free(&t); return -1; }
    if (opt_enum(ctx, o, "localeMatcher", "lookup|best fit", 1) == FAIL || opt_type(ctx, o, "numberingSystem", key.opt, sizeof key.opt) == FAIL) texts_free(&t);
    else if (!resolve_locale(ctx, I_RELATIVE, &t, &key, 1, f->locale, f->id) && (f->style = opt_enum(ctx, o, "style", styles3, 0)) != FAIL && (f->automatic = opt_enum(ctx, o, "numeric", "always|auto", 0)) != FAIL) {
        if (*key.val) strcpy(f->nu, key.val); else default_numbering(f->id, f->nu);
        strcpy(id, f->id); uloc_setKeywordValue("numbers", f->nu, id, sizeof id, &e); nf = unum_open(UNUM_DECIMAL, NULL, 0, id, NULL, &e); if (nf) unum_setAttribute(nf, UNUM_MINIMUM_GROUPING_DIGITS, UNUM_MINIMUM_GROUPING_DIGITS_AUTO);
        f->f = ureldatefmt_open(id, nf, (UDateRelativeDateTimeFormatterStyle)f->style, UDISPCTX_CAPITALIZATION_NONE, &e); f->r = ureldatefmt_openResult(&e); if (U_FAILURE(e)) icu_error(ctx, e); else r = 0;
    }
    JS_FreeValue(ctx, o); return r;
}
static JSValue relative_new(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_RELATIVE, RelativeFormat, relative_init); }
static const char *relative_part(const Span *s, const UChar *t, void *arg)
{
    if (s->category != UFIELD_CATEGORY_NUMBER) return "literal";
    switch (s->field) {
    case UNUM_INTEGER_FIELD: return "integer";
    case UNUM_FRACTION_FIELD: return "fraction";
    case UNUM_DECIMAL_SEPARATOR_FIELD: return "decimal";
    case UNUM_GROUPING_SEPARATOR_FIELD: return "group";
    case UNUM_SIGN_FIELD: return "minusSign";
    default: return "literal";
    }
}
static JSValue relative_run(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int parts)
{
    static const char units[] = "year|quarter|month|week|day|hour|minute|second"; RelativeFormat *f = intl_this(ctx, this_, I_RELATIVE); double d; const char *s; size_t n; int u; UErrorCode e = U_ZERO_ERROR; const UFormattedValue *v; char b[32];
    if (!f || JS_ToFloat64(ctx, &d, a[0]) || !(s = JS_ToCStringLen(ctx, &n, a[1]))) return JS_EXCEPTION;
    u = enum_find(units, s, n > 1 && s[n - 1] == 's' ? n - 1 : n); JS_FreeCString(ctx, s);
    if (u < 0) return JS_ThrowRangeError(ctx, "unit argument is not a recognized unit type");
    if (!isfinite(d)) return JS_ThrowRangeError(ctx, "number argument must be finite");
    if (f->automatic) ureldatefmt_formatToResult(f->f, d, (URelativeDateTimeUnit)u, f->r, &e); else ureldatefmt_formatNumericToResult(f->f, d, (URelativeDateTimeUnit)u, f->r, &e);
    v = ureldatefmt_resultAsValue(f->r, &e); return U_FAILURE(e) ? icu_error(ctx, e) : parts ? value_parts(ctx, v, relative_part, (void *)enum_name(units, u, b), 0) : value_text(ctx, v, 0);
}
static JSValue relative_resolved(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    RelativeFormat *f = intl_this(ctx, this_, I_RELATIVE); JSValue o;
    if (!f) return JS_EXCEPTION;
    o = JS_NewObject(ctx); put_str(ctx, o, "locale", f->locale); put_enum(ctx, o, "style", styles3, f->style); put_enum(ctx, o, "numeric", "always|auto", f->automatic); put_str(ctx, o, "numberingSystem", f->nu); return o;
}
static const JSCFunctionListEntry relative_proto[] = { JS_CFUNC_MAGIC_DEF("format", 2, relative_run, 0), JS_CFUNC_MAGIC_DEF("formatToParts", 2, relative_run, 1), JS_CFUNC_DEF("resolvedOptions", 0, relative_resolved), TAG("Intl.RelativeTimeFormat") };

/* ---------- DisplayNames ---------- */
static const char name_styles[] = "narrow|short|long", name_types[] = "language|region|script|currency|calendar|dateTimeField";
enum { N_LANGUAGE, N_REGION, N_SCRIPT, N_CURRENCY, N_CALENDAR, N_FIELD };
typedef struct { char locale[LOC_MAX], id[LOC_MAX]; int style, type, none, standard; ULocaleDisplayNames *f; } DisplayNames;
static void names_free(JSRuntime *rt, JSValueConst v) { DisplayNames *f = JS_GetOpaque(v, intl_id(I_NAMES)); if (!f) return; if (f->f) uldn_close(f->f); js_free_rt(rt, f); }
static int names_init(JSContext *ctx, DisplayNames *f, JSValueConst locales, JSValueConst options)
{
    Texts t; JSValue o; UErrorCode e = U_ZERO_ERROR; int r = -1;
    if (locale_list(ctx, locales, &t)) return -1;
    o = JS_IsUndefined(options) ? JS_ThrowTypeError(ctx, "type must not be undefined") : options_object(ctx, options, 0); if (JS_IsException(o)) { texts_free(&t); return -1; }
    if (opt_enum(ctx, o, "localeMatcher", "lookup|best fit", 1) == FAIL || (f->style = opt_enum(ctx, o, "style", name_styles, 2)) == FAIL || (f->type = opt_enum(ctx, o, "type", name_types, NONE)) == FAIL) texts_free(&t);
    else if (f->type < 0) { texts_free(&t); JS_ThrowTypeError(ctx, "type must not be undefined"); }
    else if ((f->none = opt_enum(ctx, o, "fallback", "code|none", 0)) == FAIL || (f->standard = opt_enum(ctx, o, "languageDisplay", "dialect|standard", 0)) == FAIL) texts_free(&t);
    else if (!resolve_locale(ctx, I_NAMES, &t, NULL, 0, f->locale, f->id)) {
        UDisplayContext c[] = { f->standard ? UDISPCTX_STANDARD_NAMES : UDISPCTX_DIALECT_NAMES, UDISPCTX_CAPITALIZATION_FOR_STANDALONE, f->style == 2 ? UDISPCTX_LENGTH_FULL : UDISPCTX_LENGTH_SHORT, UDISPCTX_NO_SUBSTITUTE };
        f->f = uldn_openForContext(f->id, c, 4, &e); if (U_FAILURE(e)) icu_error(ctx, e); else r = 0;
    }
    JS_FreeValue(ctx, o); return r;
}
static JSValue names_new(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_NAMES, DisplayNames, names_init); }
static JSValue names_of(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    static const char *const what[] = { "language id", "region subtag", "script subtag", "well-formed currency code", "calendar code", "dateTimeField code" }, fields[] = "era|year|quarter|month|weekOfYear|weekday|day|dayPeriod|hour|minute|second|timeZoneName";
    static const uint8_t icu_fields[] = { UDATPG_ERA_FIELD, UDATPG_YEAR_FIELD, UDATPG_QUARTER_FIELD, UDATPG_MONTH_FIELD, UDATPG_WEEK_OF_YEAR_FIELD, UDATPG_WEEKDAY_FIELD, UDATPG_DAY_FIELD, UDATPG_DAYPERIOD_FIELD, UDATPG_HOUR_FIELD, UDATPG_MINUTE_FIELD, UDATPG_SECOND_FIELD, UDATPG_ZONE_FIELD };
    DisplayNames *f = intl_this(ctx, this_, I_NAMES); const char *s, *p; char code[TAG_MAX], id[TAG_MAX]; size_t len; int n, ok = 0, i; UChar out[512], cur[4]; const UChar *name = out; UErrorCode e = U_ZERO_ERROR;
    if (!f || !(s = JS_ToCStringLen(ctx, &len, a[0]))) return JS_EXCEPTION;
    snprintf(code, sizeof code, "%s", s); JS_FreeCString(ctx, s); n = (int)len; i = NONE;
    if (len && strlen(code) == len) switch (f->type) {
    case N_LANGUAGE: ok = tag_valid(code) && tag_base(code) == n && !same_text(code, "x-", 2); break;
    case N_REGION: ok = is_region(code, n); break;
    case N_SCRIPT: ok = is_script(code, n); break;
    case N_CURRENCY: ok = n == 3 && all(code, 3, 1, 0); break;
    case N_CALENDAR: ok = is_type(code); break;
    default: ok = (i = enum_find(fields, code, n)) >= 0;
    }
    if (!ok) return JS_ThrowRangeError(ctx, "argument is not a %s", what[f->type]);
    n = 0;
    switch (f->type) {
    case N_LANGUAGE: if (tag_canonical(ctx, code, id)) return JS_EXCEPTION; strcpy(code, id); tag_to_icu(code, id, sizeof id); n = uldn_localeDisplayName(f->f, id, out, 512, &e); break;
    case N_REGION: for (char *q = code; *q; q++) if (alpha(*q)) *q &= ~32; n = uldn_regionDisplayName(f->f, code, out, 512, &e); break;
    case N_SCRIPT: for (char *q = code; *q; q++) *q = q == code ? *q & ~32 : lower(*q); n = uldn_scriptDisplayName(f->f, code, out, 512, &e); break;
    case N_CURRENCY:
        for (char *q = code; *q; q++) *q &= ~32;
        u_charsToUChars(code, cur, 4); name = ucurr_getName(cur, f->id, f->style == 2 ? UCURR_LONG_NAME : f->style ? UCURR_SYMBOL_NAME : UCURR_NARROW_SYMBOL_NAME, NULL, &n, &e);
        if (e == U_USING_DEFAULT_WARNING && n == 3 && !u_memcmp(name, cur, 3)) n = 0;   /* only the code: there is no name */
        break;
    case N_CALENDAR: for (char *q = code; *q; q++) *q = lower(*q); p = uloc_toLegacyType("calendar", code); n = uldn_keyValueDisplayName(f->f, "calendar", p ? p : code, out, 512, &e); break;
    default: { UDateTimePatternGenerator *g = patterns(ctx, f->id, &e); if (g) n = udatpg_getFieldDisplayName(g, (UDateTimePatternField)icu_fields[i], f->style == 2 ? UDATPG_WIDE : f->style ? UDATPG_ABBREVIATED : UDATPG_NARROW, out, 512, &e); }
    }
    if (U_SUCCESS(e) && n > 0) return u16(ctx, name, n);
    return f->none ? JS_UNDEFINED : JS_NewString(ctx, code);
}
static JSValue names_resolved(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    DisplayNames *f = intl_this(ctx, this_, I_NAMES); JSValue o;
    if (!f) return JS_EXCEPTION;
    o = JS_NewObject(ctx); put_str(ctx, o, "locale", f->locale); put_enum(ctx, o, "style", name_styles, f->style); put_enum(ctx, o, "type", name_types, f->type); put_enum(ctx, o, "fallback", "code|none", f->none);
    if (f->type == N_LANGUAGE) put_enum(ctx, o, "languageDisplay", "dialect|standard", f->standard);
    return o;
}
static const JSCFunctionListEntry names_proto[] = { JS_CFUNC_DEF("of", 1, names_of), JS_CFUNC_DEF("resolvedOptions", 0, names_resolved), TAG("Intl.DisplayNames") };

/* ---------- Segmenter ---------- */
static const char granularities[] = "grapheme|word|sentence";
typedef struct { char locale[LOC_MAX], id[LOC_MAX]; int kind; UBreakIterator *b; } Segmenter;
typedef struct { UBreakIterator *b; UChar *text; int len, word; JSValue input; } Segments;
typedef struct { UBreakIterator *b; JSValue segments; } SegmentIter;   /* the string belongs to the Segments */
static void segmenter_free(JSRuntime *rt, JSValueConst v) { Segmenter *f = JS_GetOpaque(v, intl_id(I_SEGMENTER)); if (!f) return; if (f->b) ubrk_close(f->b); js_free_rt(rt, f); }
static void segments_free(JSRuntime *rt, JSValueConst v) { Segments *f = JS_GetOpaque(v, intl_id(I_SEGMENTS)); if (!f) return; if (f->b) ubrk_close(f->b); js_free_rt(rt, f->text); JS_FreeValueRT(rt, f->input); js_free_rt(rt, f); }
static void segment_iter_free(JSRuntime *rt, JSValueConst v) { SegmentIter *f = JS_GetOpaque(v, intl_id(I_SEGMENT_ITER)); if (!f) return; if (f->b) ubrk_close(f->b); JS_FreeValueRT(rt, f->segments); js_free_rt(rt, f); }
static void segment_iter_mark(JSRuntime *rt, JSValueConst v, JS_MarkFunc *mark) { SegmentIter *f = JS_GetOpaque(v, intl_id(I_SEGMENT_ITER)); if (f) JS_MarkValue(rt, f->segments, mark); }
static int segmenter_init(JSContext *ctx, Segmenter *f, JSValueConst locales, JSValueConst options)
{
    static const UBreakIteratorType kinds[] = { UBRK_CHARACTER, UBRK_WORD, UBRK_SENTENCE }; Texts t; JSValue o; UErrorCode e = U_ZERO_ERROR; int r = -1;
    if (locale_list(ctx, locales, &t)) return -1;
    o = options_object(ctx, options, 0); if (JS_IsException(o)) { texts_free(&t); return -1; }
    if (opt_enum(ctx, o, "localeMatcher", "lookup|best fit", 1) == FAIL) texts_free(&t);
    else if (!resolve_locale(ctx, I_SEGMENTER, &t, NULL, 0, f->locale, f->id) && (f->kind = opt_enum(ctx, o, "granularity", granularities, 0)) != FAIL) { f->b = ubrk_open(kinds[f->kind], f->id, NULL, 0, &e); if (U_FAILURE(e)) icu_error(ctx, e); else r = 0; }
    JS_FreeValue(ctx, o); return r;
}
static JSValue segmenter_new(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_SEGMENTER, Segmenter, segmenter_init); }
static JSValue segmenter_segment(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    Segmenter *f = intl_this(ctx, this_, I_SEGMENTER); JSValue s, o; Segments *g; const uint16_t *p; size_t n; UErrorCode e = U_ZERO_ERROR;
    if (!f) return JS_EXCEPTION;
    s = JS_ToString(ctx, a[0]); if (JS_IsException(s)) return s;
    o = JS_NewObjectClass(ctx, intl_id(I_SEGMENTS)); g = JS_IsException(o) ? NULL : js_mallocz(ctx, sizeof *g); if (!g) { JS_FreeValue(ctx, s); JS_FreeValue(ctx, o); return JS_EXCEPTION; }
    g->input = s; g->word = f->kind == 1; JS_SetOpaque(o, g);
    if (!(p = JS_ToCStringLenUTF16(ctx, &n, s))) { JS_FreeValue(ctx, o); return JS_EXCEPTION; }
    if ((g->text = js_malloc(ctx, (n + 1) * sizeof *g->text))) { memcpy(g->text, p, n * sizeof *p); g->text[n] = 0; g->len = (int)n; g->b = ubrk_clone(f->b, &e); ubrk_setText(g->b, g->text, g->len, &e); }
    JS_FreeCStringUTF16(ctx, p); if (g->text && U_SUCCESS(e)) return o;
    if (g->text) icu_error(ctx, e);
    JS_FreeValue(ctx, o); return JS_EXCEPTION;
}
static JSValue segment_data(JSContext *ctx, const Segments *g, UBreakIterator *b, int start, int end)
{
    JSValue o = JS_NewObject(ctx); put(ctx, o, "segment", u16(ctx, g->text + start, end - start)); put(ctx, o, "index", JS_NewInt32(ctx, start)); put(ctx, o, "input", JS_DupValue(ctx, g->input));
    if (g->word) put(ctx, o, "isWordLike", JS_NewBool(ctx, ubrk_getRuleStatus(b) >= UBRK_WORD_NONE_LIMIT));
    return o;
}
static JSValue segments_containing(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    Segments *g = intl_this(ctx, this_, I_SEGMENTS); double d; int start, end;
    if (!g || JS_ToFloat64(ctx, &d, a[0])) return JS_EXCEPTION;
    d = isnan(d) ? 0 : trunc(d); if (d < 0 || d >= g->len) return JS_UNDEFINED;
    start = ubrk_preceding(g->b, (int)d + 1); end = ubrk_following(g->b, (int)d); return segment_data(ctx, g, g->b, start < 0 ? 0 : start, end < 0 ? g->len : end);
}
static JSValue segments_iterator(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    Segments *g = intl_this(ctx, this_, I_SEGMENTS); JSValue o; SegmentIter *i; UErrorCode e = U_ZERO_ERROR;
    if (!g) return JS_EXCEPTION;
    o = JS_NewObjectClass(ctx, intl_id(I_SEGMENT_ITER)); i = JS_IsException(o) ? NULL : js_mallocz(ctx, sizeof *i); if (!i) { JS_FreeValue(ctx, o); return JS_EXCEPTION; }
    i->segments = JS_DupValue(ctx, this_); JS_SetOpaque(o, i); i->b = ubrk_clone(g->b, &e); if (U_FAILURE(e)) { JS_FreeValue(ctx, o); return icu_error(ctx, e); }
    ubrk_first(i->b); return o;
}
static JSValue segment_next(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int *done, int magic)
{
    SegmentIter *i = intl_this(ctx, this_, I_SEGMENT_ITER); int start, end;
    *done = 0; if (!i) return JS_EXCEPTION;
    start = ubrk_current(i->b); end = ubrk_next(i->b); if (end == UBRK_DONE) { *done = 1; return JS_UNDEFINED; }
    return segment_data(ctx, JS_GetOpaque(i->segments, intl_id(I_SEGMENTS)), i->b, start, end);
}
static JSValue segmenter_resolved(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    Segmenter *f = intl_this(ctx, this_, I_SEGMENTER); JSValue o;
    if (!f) return JS_EXCEPTION;
    o = JS_NewObject(ctx); put_str(ctx, o, "locale", f->locale); put_enum(ctx, o, "granularity", granularities, f->kind); return o;
}
static const JSCFunctionListEntry segmenter_proto[] = { JS_CFUNC_DEF("segment", 1, segmenter_segment), JS_CFUNC_DEF("resolvedOptions", 0, segmenter_resolved), TAG("Intl.Segmenter") };
static const JSCFunctionListEntry segments_proto[] = { JS_CFUNC_DEF("containing", 1, segments_containing), JS_CFUNC_DEF("[Symbol.iterator]", 0, segments_iterator) };
static const JSCFunctionListEntry segment_iter_proto[] = { JS_ITERATOR_NEXT_DEF("next", 0, segment_next, 0), TAG("Segment String Iterator") };
static int hidden_class(JSContext *ctx, int kind, const char *name, JSClassFinalizer *fin, JSClassGCMark *mark, JSValue proto, const JSCFunctionListEntry *list, int n)   /* no constructor; consumes proto */
{
    JSRuntime *rt = JS_GetRuntime(ctx); const JSClassDef def = { name, .finalizer = fin, .gc_mark = mark };
    if (!JS_IsRegisteredClass(rt, intl_id(kind)) && JS_NewClass(rt, intl_id(kind), &def)) return -1;
    JS_SetPropertyFunctionList(ctx, proto, list, n); JS_SetClassProto(ctx, intl_id(kind), proto); return 0;
}
/* Symbol.iterator and %IteratorPrototype%, read from the globals when the context starts, before
   a program can replace them: the classes of the segments are made later, with Intl */
static void segment_intrinsics(JSContext *ctx, JSValueConst global)
{
    JSValue it = JS_GetPropertyStr(ctx, global, "Iterator"), sym = JS_GetPropertyStr(ctx, global, "Symbol");
    JS_SetClassProto(ctx, intl_id(I_ITERATOR), JS_GetPropertyStr(ctx, sym, "iterator"));
    JS_SetClassProto(ctx, intl_id(I_SEGMENT_ITER), JS_GetPropertyStr(ctx, it, "prototype"));   /* until the class has its own */
    JS_FreeValue(ctx, it); JS_FreeValue(ctx, sym);
}
static int segment_classes(JSContext *ctx)
{
    JSValue base = JS_GetClassProto(ctx, intl_id(I_SEGMENT_ITER)); int r;
    r = hidden_class(ctx, I_SEGMENTS, "Segments", segments_free, NULL, JS_NewObject(ctx), segments_proto, countof(segments_proto)) || hidden_class(ctx, I_SEGMENT_ITER, "Segment String Iterator", segment_iter_free, segment_iter_mark, JS_NewObjectProto(ctx, base), segment_iter_proto, countof(segment_iter_proto));
    JS_FreeValue(ctx, base); return r;
}

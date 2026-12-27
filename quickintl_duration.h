/* Intl.DurationFormat: cada unidade por um formatador de numeros, e a juncao pelo ListFormat do ICU. */
#include "unicode/ures.h"

enum { U_YEARS, U_MONTHS, U_WEEKS, U_DAYS, U_HOURS, U_MINUTES, U_SECONDS, U_MILLI, U_MICRO, U_NANO, U_UNITS };
static const char duration_units[] = "years|months|weeks|days|hours|minutes|seconds|milliseconds|microseconds|nanoseconds", duration_styles[] = "long|short|narrow|digital", unit_styles[] = "long|short|narrow|numeric|2-digit";
enum { S_SHORT = 1, S_NUMERIC = 3, S_TWO, S_DIGITAL = 3 };
typedef struct {
    char locale[LOC_MAX], id[LOC_MAX], nu[40]; int style, digits, unit[U_UNITS], always[U_UNITS]; UChar sep[8]; int sep_len;
    UNumberFormatter *f[U_UNITS][2]; UFormattedNumber *r; UListFormatter *lf; UFormattedList *lr;   /* o segundo de cada par nunca mostra o sinal */
} DurationFormat;
static void duration_free(JSRuntime *rt, JSValueConst v)
{
    DurationFormat *f = JS_GetOpaque(v, intl_id(I_DURATION));
    if (!f) return;
    for (int i = 0; i < U_UNITS * 2; i++) if (f->f[i / 2][i & 1]) unumf_close(f->f[i / 2][i & 1]);
    if (f->r) unumf_closeResult(f->r); if (f->lf) ulistfmt_close(f->lf); if (f->lr) ulistfmt_closeResult(f->lr);
    js_free_rt(rt, f);
}
static int duration_enum(JSContext *ctx, JSValueConst o, const char *name, const char *label, const char *list, int def)
{
    int err, i; const char *s = opt_text(ctx, o, name, &err);
    if (!s) return err ? FAIL : def;
    i = enum_find(list, s, strlen(s)); JS_FreeCString(ctx, s); return i == NONE ? enum_error(ctx, label, list) : i;
}
static int numeric_like(int style) { return style >= S_NUMERIC; }
static int duration_unit_options(JSContext *ctx, JSValueConst o, DurationFormat *f, int u, int prev)   /* GetDurationUnitOptions */
{
    char name[32], shown[40]; int s, d, always = 1, hms = u >= U_HOURS && u <= U_SECONDS;
    enum_name(duration_units, u, name); snprintf(shown, sizeof shown, "%sDisplay", name);
    s = duration_enum(ctx, o, name, "style", hms ? unit_styles : u < U_HOURS ? styles3 : "long|short|narrow|numeric", NONE); if (s == FAIL) return -1;
    if (s == NONE) {
        if (f->style == S_DIGITAL) { s = u < U_HOURS ? S_SHORT : S_NUMERIC; always = hms; }
        else if (numeric_like(prev)) { s = S_NUMERIC; always = u == U_MINUTES || u == U_SECONDS; }
        else { s = f->style; always = 0; }
    }
    if (u > U_SECONDS && s == S_NUMERIC) always = 0;   /* e a fracao da unidade anterior */
    if ((d = duration_enum(ctx, o, shown, "display name", "auto|always", always)) == FAIL) return -1;
    if ((d && u > U_SECONDS && s == S_NUMERIC) || (numeric_like(prev) && !numeric_like(s))) { JS_ThrowRangeError(ctx, "style option is inconsistent"); return -1; }
    if ((u == U_MINUTES || u == U_SECONDS) && numeric_like(prev)) s = S_TWO;
    f->unit[u] = s; f->always[u] = d; return 0;
}
static void time_separator(DurationFormat *f)
{
    UErrorCode e = U_ZERO_ERROR; UResourceBundle *a = ures_open(NULL, f->id, &e), *b = ures_getByKey(a, "NumberElements", NULL, &e), *c = ures_getByKey(b, f->nu, NULL, &e), *d = ures_getByKey(c, "symbols", NULL, &e); int32_t n = 0;
    const UChar *s = ures_getStringByKey(d, "timeSeparator", &n, &e);
    if (U_SUCCESS(e) && n > 0 && n < 8) u_memcpy(f->sep, s, f->sep_len = n); else { *f->sep = ':'; f->sep_len = 1; }
    ures_close(d); ures_close(c); ures_close(b); ures_close(a);
}
static int duration_init(JSContext *ctx, DurationFormat *f, JSValueConst locales, JSValueConst options)
{
    Texts t; JSValue o; Key key = { "nu" }; UErrorCode e = U_ZERO_ERROR; int i, r = -1;
    if (locale_list(ctx, locales, &t)) return -1;
    o = options_object(ctx, options, 0); if (JS_IsException(o)) { texts_free(&t); return -1; }
    if (opt_enum(ctx, o, "localeMatcher", "lookup|best fit", 1) == FAIL || opt_type(ctx, o, "numberingSystem", key.opt, sizeof key.opt) == FAIL) { texts_free(&t); goto end; }
    if (resolve_locale(ctx, I_DURATION, &t, &key, 1, f->locale, f->id)) goto end;
    if (*key.val) strcpy(f->nu, key.val); else default_numbering(f->id, f->nu);
    if ((f->style = opt_enum(ctx, o, "style", duration_styles, S_SHORT)) == FAIL) goto end;
    for (i = 0; i < U_UNITS; i++) if (duration_unit_options(ctx, o, f, i, i > U_HOURS ? f->unit[i - 1] : NONE)) goto end;
    if ((f->digits = opt_num(ctx, o, "fractionalDigits", 0, 9, NONE)) == FAIL) goto end;
    time_separator(f); f->r = unumf_openResult(&e); f->lr = ulistfmt_openResult(&e);
    f->lf = ulistfmt_openForType(f->id, ULISTFMT_TYPE_UNITS, f->style == S_DIGITAL ? ULISTFMT_WIDTH_SHORT : (UListFormatterWidth)f->style, &e);
    if (U_FAILURE(e)) icu_error(ctx, e); else r = 0;
end:
    JS_FreeValue(ctx, o); return r;
}
static JSValue duration_new(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_DURATION, DurationFormat, duration_init); }

/* ---------- o valor ---------- */
/* Segundos e nanossegundos exatos da unidade u em diante; 0 se passar do limite. Todo double inteiro se divide sem erro. */
static int duration_total(const double *v, int from, int64_t *sec, int64_t *nano)
{
    static const double scale[U_UNITS] = { [U_DAYS] = 86400, [U_HOURS] = 3600, [U_MINUTES] = 60, [U_SECONDS] = 1, [U_MILLI] = 1e3, [U_MICRO] = 1e6, [U_NANO] = 1e9 }; int64_t s = 0, n = 0;
    for (int u = from; u < U_UNITS; u++) {
        double x = v[u], r;
        if (u <= U_SECONDS) { if (fabs(x) >= 9007199254740992.0 / scale[u]) return 0; s += (int64_t)x * (int64_t)scale[u]; continue; }
        r = fmod(x, scale[u]); x = (x - r) / scale[u]; if (fabs(x) >= 9007199254740992.0) return 0;
        s += (int64_t)x; n += (int64_t)r * (int64_t)(1e9 / scale[u]);
    }
    s += n / 1000000000; n %= 1000000000; *sec = s; *nano = n; return llabs(s) < 9007199254740992;
}
static int duration_valid(const double *v)
{
    int sign = 0; int64_t s, n;
    for (int i = 0; i < U_UNITS; i++) { int k = (v[i] > 0) - (v[i] < 0); if (!isfinite(v[i]) || (k && sign && k != sign) || (i < U_DAYS && fabs(v[i]) >= 4294967296.0)) return 0; if (k) sign = k; }
    return duration_total(v, U_DAYS, &s, &n);
}
static int parse_duration(const char *s, double *v)   /* ISO 8601, como o Temporal */
{
    static const char letters[] = "ymwdhms"; int sign = *s == '-' ? -1 : 1, u = -1, any = 0, time = 0; char *end;
    if (*s == '-' || *s == '+') s++;
    if (lower(*s++) != 'p') return 0;
    while (*s) {
        double x; int64_t frac = -1; const char *p;
        if (!time && lower(*s) == 't') { time = 1; any = 0; s++; if (u < U_DAYS) u = U_DAYS; continue; }
        if (!digit(*s)) return 0;
        x = strtod(s, &end); for (p = s; digit(*p); p++) ;
        if (*p == '.' || *p == ',') {
            int k = 0; frac = 0; x = 0; for (const char *q = s; q < p; q++) x = x * 10 + (*q - '0');
            for (p++; digit(*p); p++, k++) if (k < 9) frac = frac * 10 + (*p - '0');
            if (!k || k > 9) return 0;
            for (; k < 9; k++) frac *= 10;
        }
        do if (++u > U_SECONDS) return 0; while (letters[u] != lower(*p) || (u > U_DAYS) != time);
        v[u] = x ? sign * x : 0; any = 1; s = p + 1;
        if (frac >= 0) {
            if (u < U_HOURS || *s) return 0;
            if (u == U_HOURS) { frac *= 3600; v[U_MINUTES] = sign * (double)(frac / 60000000000); frac %= 60000000000; } else if (u == U_MINUTES) frac *= 60;
            if (u != U_SECONDS) v[U_SECONDS] = sign * (double)(frac / 1000000000);
            frac %= 1000000000; v[U_MILLI] = sign * (double)(frac / 1000000); v[U_MICRO] = sign * (double)(frac / 1000 % 1000); v[U_NANO] = sign * (double)(frac % 1000);
        }
    }
    return any;
}
static int to_duration(JSContext *ctx, JSValueConst x, double *v)   /* ToDurationRecord */
{
    static const uint8_t alphabetical[] = { U_DAYS, U_HOURS, U_MICRO, U_MILLI, U_MINUTES, U_MONTHS, U_NANO, U_SECONDS, U_WEEKS, U_YEARS }; int any = 0; char name[32];
    const Temporal *t = temporal_of(x); memset(v, 0, U_UNITS * sizeof *v);
    if (t && t->kind == T_DURATION) { memcpy(v, t->u.dur, sizeof t->u.dur); return 0; }
    if (JS_IsString(x)) {
        size_t n; const char *s = JS_ToCStringLen(ctx, &n, x); if (!s) return -1;
        any = strlen(s) == n && parse_duration(s, v); if (!any) JS_ThrowRangeError(ctx, "'%s' is not a valid Duration string", s);
        JS_FreeCString(ctx, s); if (!any) return -1;
    } else if (!JS_IsObject(x)) { JS_ThrowTypeError(ctx, "Intl.DurationFormat.prototype.format argument needs to be an object or a string"); return -1; }
    else for (int i = 0; i < U_UNITS; i++) {
        int u = alphabetical[i], err; JSValue p = JS_GetPropertyStr(ctx, x, enum_name(duration_units, u, name));
        if (JS_IsException(p)) return -1;
        if (JS_IsUndefined(p)) continue;
        err = JS_ToFloat64(ctx, &v[u], p); JS_FreeValue(ctx, p); if (err) return -1;
        if (!isfinite(v[u]) || v[u] != trunc(v[u])) { JS_ThrowRangeError(ctx, "Temporal.Duration properties must be integers"); return -1; }
        v[u] += 0.0; any = 1;
    }
    if (!any) { JS_ThrowTypeError(ctx, "Object must contain at least one Temporal.Duration property"); return -1; }
    if (!duration_valid(v)) { JS_ThrowRangeError(ctx, "Temporal.Duration properties must be finite and of consistent sign"); return -1; }
    return 0;
}

/* ---------- formatacao ---------- */
static int fraction_follows(const DurationFormat *f, int u) { return u >= U_SECONDS && u < U_NANO && f->unit[u + 1] == S_NUMERIC; }
static UNumberFormatter *duration_number(DurationFormat *f, int u, int unsigned_, UErrorCode *e)
{
    UNumberFormatter **p = &f->f[u][unsigned_]; Skeleton k = { { 0 }, 0 }; Digits d = { .min_int = 1, .max_frac = 3, .increment = 1, .mode = 6 }; char name[32]; int s = f->unit[u];
    if (*p) return *p;
    if (fraction_follows(f, u)) { d.min_frac = f->digits < 0 ? 0 : f->digits; d.max_frac = f->digits < 0 ? 9 : f->digits; d.mode = 3; }
    if (s == S_TWO) d.min_int = 2;
    digits_skeleton(&k, &d); sk(&k, " numbering-system/"); sk(&k, f->nu); sk(&k, unsigned_ ? " sign-never" : " sign-auto");
    if (numeric_like(s)) sk(&k, " group-off");
    else { enum_name(duration_units, u, name); name[strlen(name) - 1] = 0; sk(&k, " unit/"); sk(&k, name); sk(&k, s == 0 ? " unit-width-full-name" : s == S_SHORT ? " unit-width-short" : " unit-width-narrow"); }
    return *p = open_skeleton(&k, f->id, e);
}
static void duration_fraction(const double *v, int u, char *out)   /* o total de u em diante, em decimal exato; out de 64 */
{
    int64_t s = 0, n = 0; char b[48]; int len, point = 9 - 3 * (u - U_SECONDS), skip;
    duration_total(v, u, &s, &n); len = snprintf(b, sizeof b, "%lld%09lld", (long long)llabs(s), (long long)llabs(n)) - point;
    for (skip = 0; skip < len - 1 && b[skip] == '0'; skip++) ;
    snprintf(out, 64, "%s%.*s.%s", s < 0 || n < 0 ? "-" : "", len - skip, b + skip, b + len);
    for (len = (int)strlen(out); out[len - 1] == '0'; ) out[--len] = 0;
    if (out[len - 1] == '.') out[len - 1] = 0;
}
#define ELEMENT_MAX 512
typedef struct { UChar text[U_UNITS][ELEMENT_MAX]; const UChar *s[U_UNITS]; int32_t len[U_UNITS]; JSValue parts[U_UNITS]; int n; } Pieces;
static int append_parts(JSContext *ctx, JSValue to, JSValue from, const char *unit)   /* consome from */
{
    int64_t n = 0, m = 0;
    if (JS_IsException(from) || JS_GetLength(ctx, from, &n) || JS_GetLength(ctx, to, &m)) { JS_FreeValue(ctx, from); return -1; }
    for (int i = 0; i < n; i++) { JSValue p = JS_GetPropertyUint32(ctx, from, i); if (unit) put_str(ctx, p, "unit", unit); if (JS_DefinePropertyValueUint32(ctx, to, (uint32_t)(m + i), p, JS_PROP_C_W_E) < 0) { JS_FreeValue(ctx, from); return -1; } }
    JS_FreeValue(ctx, from); return 0;
}
static JSValue literal_part(JSContext *ctx, const UChar *s, int n) { JSValue a = JS_NewArray(ctx), p = JS_NewObject(ctx); put_str(ctx, p, "type", "literal"); put(ctx, p, "value", u16(ctx, s, n)); JS_DefinePropertyValueUint32(ctx, a, 0, p, JS_PROP_C_W_E); return a; }
static int duration_pieces(JSContext *ctx, DurationFormat *f, const double *v, Pieces *q, int parts)
{
    int clock = 0, sign_shown = 0, negative = 0, i, u; char decimal[64], name[32];
    for (i = 0; i < U_UNITS; i++) negative |= v[i] < 0;
    for (u = 0; u < U_UNITS; u++) {
        int fraction = fraction_follows(f, u), zero = !v[u], needed = 0; Num x = { v[u], NULL }; UErrorCode e = U_ZERO_ERROR; const UFormattedValue *r; const UChar *s; int32_t n;
        for (i = u + 1; fraction && i < U_UNITS; i++) if (v[i]) { zero = 0; duration_fraction(v, u, decimal); x.s = decimal; }
        if (u == U_MINUTES && clock) { needed = f->always[U_SECONDS]; for (i = U_SECONDS; i < U_UNITS; i++) needed |= v[i] != 0; }
        if (!zero || f->always[u] || needed) {
            if (!sign_shown && zero && negative) x.d = -0.0;
            num_format(duration_number(f, u, sign_shown, &e), &x, f->r, &e); sign_shown = 1;
            r = unumf_resultAsValue(f->r, &e); s = ufmtval_getString(r, &n, &e); if (U_FAILURE(e)) { icu_error(ctx, e); return -1; }
            i = clock ? q->n - 1 : q->n;
            if (!clock) { q->s[i] = q->text[i]; q->len[i] = 0; q->parts[i] = parts ? JS_NewArray(ctx) : JS_UNDEFINED; q->n++; }
            if (q->len[i] + f->sep_len + n > ELEMENT_MAX) { JS_ThrowRangeError(ctx, "duration text is too long"); return -1; }
            if (clock) { u_memcpy(q->text[i] + q->len[i], f->sep, f->sep_len); q->len[i] += f->sep_len; if (parts && append_parts(ctx, q->parts[i], literal_part(ctx, f->sep, f->sep_len), NULL)) return -1; }
            u_memcpy(q->text[i] + q->len[i], s, n); q->len[i] += n;
            if (parts) { NumberFormat nf = { .style = UNIT }; NumberParts p = { &nf, &x }; enum_name(duration_units, u, name); name[strlen(name) - 1] = 0; if (append_parts(ctx, q->parts[i], value_parts(ctx, r, number_part, &p, 0), name)) return -1; }
            if (numeric_like(f->unit[u])) clock = 1;
        }
        if (fraction) break;
    }
    return 0;
}
static JSValue duration_join(JSContext *ctx, const UFormattedValue *v, Pieces *q)   /* os literais da lista entre as partes de cada elemento */
{
    UErrorCode e = U_ZERO_ERROR; int32_t n, at = 0, i = 0, a, b; const UChar *s = ufmtval_getString(v, &n, &e); UConstrainedFieldPosition *c = ucfpos_open(&e); JSValue out = JS_NewArray(ctx); int err = 0;
    ucfpos_constrainField(c, UFIELD_CATEGORY_LIST, ULISTFMT_ELEMENT_FIELD, &e);
    while (!err && i < q->n && ufmtval_nextPosition(v, c, &e) && U_SUCCESS(e)) {
        ucfpos_getIndexes(c, &a, &b, &e);
        if (a > at) err = append_parts(ctx, out, literal_part(ctx, s + at, a - at), NULL);
        if (!err) { err = append_parts(ctx, out, q->parts[i], NULL); q->parts[i++] = JS_UNDEFINED; }
        at = b;
    }
    if (!err && U_SUCCESS(e) && at < n) err = append_parts(ctx, out, literal_part(ctx, s + at, n - at), NULL);
    ucfpos_close(c); if (!err && U_SUCCESS(e)) return out;
    JS_FreeValue(ctx, out); return err ? JS_EXCEPTION : icu_error(ctx, e);
}
static JSValue duration_run(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int parts)
{
    DurationFormat *f = intl_this(ctx, this_, I_DURATION); double v[U_UNITS]; Pieces *q; JSValue r = JS_EXCEPTION; UErrorCode e = U_ZERO_ERROR; const UFormattedValue *u;
    if (!f || to_duration(ctx, a[0], v) || !(q = js_malloc(ctx, sizeof *q))) return r;
    q->n = 0;
    if (!duration_pieces(ctx, f, v, q, parts)) {
        ulistfmt_formatStringsToResult(f->lf, q->s, q->len, q->n, f->lr, &e); u = ulistfmt_resultAsValue(f->lr, &e);
        r = U_FAILURE(e) ? icu_error(ctx, e) : parts ? duration_join(ctx, u, q) : value_text(ctx, u, 0);
    }
    while (q->n) JS_FreeValue(ctx, q->parts[--q->n]);
    js_free(ctx, q); return r;
}
static JSValue duration_resolved(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    DurationFormat *f = intl_this(ctx, this_, I_DURATION); JSValue o; char name[40];
    if (!f) return JS_EXCEPTION;
    o = JS_NewObject(ctx); put_str(ctx, o, "locale", f->locale); put_str(ctx, o, "numberingSystem", f->nu); put_enum(ctx, o, "style", duration_styles, f->style);
    for (int i = 0; i < U_UNITS; i++) { enum_name(duration_units, i, name); put_enum(ctx, o, name, unit_styles, f->unit[i]); strcat(name, "Display"); put_enum(ctx, o, name, "auto|always", f->always[i]); }
    if (f->digits >= 0) put(ctx, o, "fractionalDigits", JS_NewInt32(ctx, f->digits));
    return o;
}
static const JSCFunctionListEntry duration_proto[] = { JS_CFUNC_MAGIC_DEF("format", 1, duration_run, 0), JS_CFUNC_MAGIC_DEF("formatToParts", 1, duration_run, 1), JS_CFUNC_DEF("resolvedOptions", 0, duration_resolved), TAG("Intl.DurationFormat") };

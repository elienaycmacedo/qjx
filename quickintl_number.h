/* Parts of a formatted string, Intl.NumberFormat and Intl.PluralRules. */

/* ---------- parts ---------- */
/* Each field paints its span, the largest first; consecutive spans of the same paint become one part. */
typedef struct { int start, end, category, field, order; } Span;
typedef const char *PartName(const Span *s, const UChar *text, void *arg);
static int by_span(const void *a, const void *b) { const Span *x = a, *y = b; int n = (y->end - y->start) - (x->end - x->start); return n ? n : x->order - y->order; }
static const char *const sources[] = { "shared", "startRange", "endRange" };
/* ranges: the value is a range, and each part says which side it came from */
static PartName date_part, relative_part;
static JSValue date_text(JSContext *ctx, const UChar *s, int n)   /* CLDR's thin spaces become plain spaces, as in the other engines */
{
    UChar *t = js_malloc(ctx, (n + 1) * sizeof *t); JSValue r;
    if (!t) return JS_EXCEPTION;
    for (int i = 0; i < n; i++) t[i] = s[i] == 0x202f || s[i] == 0x2009 ? ' ' : s[i];
    r = u16(ctx, t, n); js_free(ctx, t); return r;
}
static JSValue spans_parts(JSContext *ctx, const UChar *text, int len, Span *s, int n, PartName *name, void *arg, int ranges)
{
    JSValue out = JS_NewArray(ctx); int16_t *id = js_mallocz(ctx, (len + 1) * 2 * sizeof *id), *src = id + len + 1; int k = 0;
    if (!id) { JS_FreeValue(ctx, out); return JS_EXCEPTION; }
    qsort(s, n, sizeof *s, by_span);
    for (int i = 0; i < n; i++) {
        int range = s[i].category == UFIELD_CATEGORY_NUMBER_RANGE_SPAN || s[i].category == UFIELD_CATEGORY_DATE_INTERVAL_SPAN;
        if (range || s[i].category < UFIELD_CATEGORY_LIST_SPAN || s[i].category > 0x1000 + UFIELD_CATEGORY_LIST) for (int j = s[i].start; j < s[i].end; j++) if (range) src[j] = s[i].field + 1; else id[j] = i + 1;
    }
    for (int i = 0, j; i < len; i = j) {
        JSValue p = JS_NewObject(ctx); const char *t;
        for (j = i + 1; j < len && id[j] == id[i] && src[j] == src[i]; j++) ;
        t = id[i] ? name(&s[id[i] - 1], text + i, arg) : "literal";
        put_str(ctx, p, "type", t); put(ctx, p, "value", name == date_part ? date_text(ctx, text + i, j - i) : u16(ctx, text + i, j - i)); if (ranges) put_str(ctx, p, "source", sources[src[i]]);
        if (name == relative_part && strcmp(t, "literal")) put_str(ctx, p, "unit", arg);
        JS_DefinePropertyValueUint32(ctx, out, k++, p, JS_PROP_C_W_E);
    }
    js_free(ctx, id); return out;
}
static JSValue value_parts(JSContext *ctx, const UFormattedValue *v, PartName *name, void *arg, int ranges)
{
    UErrorCode e = U_ZERO_ERROR; int32_t len, n = 0, max = 0; const UChar *text = ufmtval_getString(v, &len, &e); UConstrainedFieldPosition *c = ucfpos_open(&e); Span *s = NULL; JSValue r;
    while (U_SUCCESS(e) && ufmtval_nextPosition(v, c, &e)) {
        if (name == relative_part && ucfpos_getCategory(c, &e) != UFIELD_CATEGORY_NUMBER) continue;
        if (n == max) { Span *t = realloc(s, (max += 32) * sizeof *s); if (!t) { e = U_MEMORY_ALLOCATION_ERROR; break; } s = t; }
        s[n].category = ucfpos_getCategory(c, &e); s[n].field = ucfpos_getField(c, &e); ucfpos_getIndexes(c, &s[n].start, &s[n].end, &e); s[n].order = n; n++;
    }
    if (ranges && name == date_part) {   /* ICU matches the fields of both sides by number, and loses the month that stands alone in one of them (d LLL - d MMM) */
        int from[2] = { len, len }, to[2] = { 0, 0 };
        for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (s[i].category == UFIELD_CATEGORY_DATE && s[j].category == UFIELD_CATEGORY_DATE && !strcmp(name(&s[i], text, arg), name(&s[j], text, arg))) {
            int a = s[i].start < s[j].start ? i : j, b = a == i ? j : i;
            if (s[a].start < from[0]) from[0] = s[a].start; if (s[a].end > to[0]) to[0] = s[a].end; if (s[b].start < from[1]) from[1] = s[b].start; if (s[b].end > to[1]) to[1] = s[b].end;
        }
        if (to[0] <= from[1]) for (int i = 0; i < n; i++) if (s[i].category == UFIELD_CATEGORY_DATE_INTERVAL_SPAN) { s[i].start = from[s[i].field & 1]; s[i].end = to[s[i].field & 1]; }
    }
    r = U_FAILURE(e) ? icu_error(ctx, e) : spans_parts(ctx, text, len, s, n, name, arg, ranges);
    if (c) ucfpos_close(c);
    free(s); return r;
}
static JSValue value_text(JSContext *ctx, const UFormattedValue *v, int date)
{
    UErrorCode e = U_ZERO_ERROR; int32_t n; const UChar *s = ufmtval_getString(v, &n, &e); return U_FAILURE(e) ? icu_error(ctx, e) : date ? date_text(ctx, s, n) : u16(ctx, s, n);
}

/* ---------- digits and rounding, shared by NumberFormat, PluralRules and DurationFormat ---------- */
static const char roundings[] = "ceil|floor|expand|trunc|halfCeil|halfFloor|halfExpand|halfTrunc|halfEven", notations[] = "standard|scientific|engineering|compact", priorities[] = "auto|morePrecision|lessPrecision", zeros[] = "auto|stripIfInteger";
enum { BY_FRACTION, BY_SIGNIFICANT, BY_MORE, BY_LESS };
typedef struct { int min_int, min_frac, max_frac, min_sig, max_sig, by, increment, mode, zeros, shown; } Digits;   /* shown: compact without options shows morePrecision */
static int digit_options(JSContext *ctx, JSValueConst o, Digits *d, int def_min, int def_max, int compact)
{
    static const int steps[] = { 1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000, 2500, 5000 }; static const char *const names[] = { "minimumFractionDigits", "maximumFractionDigits", "minimumSignificantDigits", "maximumSignificantDigits" };
    JSValue v[4] = { JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED }; int i, prio, has_sd, has_fd, need_sd, need_fd = 1, r = -1;
    memset(d, 0, sizeof *d);
    if ((d->min_int = opt_num(ctx, o, "minimumIntegerDigits", 1, 21, 1)) == FAIL) return -1;
    for (i = 0; i < 4; i++) { v[i] = JS_GetPropertyStr(ctx, o, names[i]); if (JS_IsException(v[i])) goto end; }
    if ((d->increment = opt_num(ctx, o, "roundingIncrement", 1, 5000, 1)) == FAIL) goto end;
    for (i = 0; i < (int)countof(steps) && steps[i] != d->increment; i++) ;
    if (i == countof(steps)) { JS_ThrowRangeError(ctx, "roundingIncrement must be one of 1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000, 2500, 5000"); goto end; }
    if ((d->mode = opt_enum(ctx, o, "roundingMode", roundings, 6)) == FAIL || (prio = opt_enum(ctx, o, "roundingPriority", priorities, 0)) == FAIL || (d->zeros = opt_enum(ctx, o, "trailingZeroDisplay", zeros, 0)) == FAIL) goto end;
    if (d->increment != 1) def_max = def_min;
    has_fd = !JS_IsUndefined(v[0]) || !JS_IsUndefined(v[1]); has_sd = !JS_IsUndefined(v[2]) || !JS_IsUndefined(v[3]);
    need_sd = prio || has_sd; if (!prio && (has_sd || (!has_fd && compact))) need_fd = 0;
#define TAKE(i, min, def) (r = number_in(ctx, v[i], names[i], min, i < 2 ? 100 : 21, def), v[i] = JS_UNDEFINED, r)
    if (need_sd) {
        d->min_sig = 1; d->max_sig = 21;
        if (has_sd && ((d->min_sig = TAKE(2, 1, 1)) == FAIL || (d->max_sig = TAKE(3, d->min_sig, 21)) == FAIL)) { r = -1; goto end; }
    }
    if (need_fd) {
        d->min_frac = def_min; d->max_frac = def_max;
        if (has_fd) {
            if ((d->min_frac = TAKE(0, 0, NONE)) == FAIL || (d->max_frac = TAKE(1, 0, NONE)) == FAIL) { r = -1; goto end; }
            if (d->min_frac == NONE) d->min_frac = def_min < d->max_frac ? def_min : d->max_frac;
            else if (d->max_frac == NONE) d->max_frac = def_max > d->min_frac ? def_max : d->min_frac;
            else if (d->min_frac > d->max_frac) { JS_ThrowRangeError(ctx, "Computed minimumFractionDigits is larger than maximumFractionDigits"); r = -1; goto end; }
        }
    }
#undef TAKE
    r = -1;
    if (!need_sd && !need_fd) { d->min_sig = 1; d->max_sig = 2; d->by = d->shown = BY_MORE; }
    else d->by = prio ? d->shown = prio + 1 : has_sd ? BY_SIGNIFICANT : BY_FRACTION;
    if (d->increment != 1) {
        if (d->by != BY_FRACTION) { JS_ThrowTypeError(ctx, "rounding type is not fraction-digits while roundingIncrement is specified"); goto end; }
        if (d->max_frac != d->min_frac) { JS_ThrowRangeError(ctx, "maximumFractionDigits and minimumFractionDigits are different while roundingIncrement is specified"); goto end; }
    }
    r = 0;
end:
    for (i = 0; i < 4; i++) JS_FreeValue(ctx, v[i]);
    return r;
}
static void digits_shown(JSContext *ctx, JSValue o, const Digits *d)
{
    put(ctx, o, "minimumIntegerDigits", JS_NewInt32(ctx, d->min_int));
    if (d->by != BY_SIGNIFICANT) { put(ctx, o, "minimumFractionDigits", JS_NewInt32(ctx, d->min_frac)); put(ctx, o, "maximumFractionDigits", JS_NewInt32(ctx, d->max_frac)); }
    if (d->by != BY_FRACTION) { put(ctx, o, "minimumSignificantDigits", JS_NewInt32(ctx, d->min_sig)); put(ctx, o, "maximumSignificantDigits", JS_NewInt32(ctx, d->max_sig)); }
}
static void rounding_shown(JSContext *ctx, JSValue o, const Digits *d)
{
    put(ctx, o, "roundingIncrement", JS_NewInt32(ctx, d->increment)); put_enum(ctx, o, "roundingMode", roundings, d->mode);
    put_enum(ctx, o, "roundingPriority", priorities, d->shown ? d->shown - 1 : 0); put_enum(ctx, o, "trailingZeroDisplay", zeros, d->zeros);
}
typedef struct { char s[900]; int n; } Skeleton;
static void sk(Skeleton *k, const char *s) { size_t n = strlen(s); if (k->n + n < sizeof k->s) { memcpy(k->s + k->n, s, n + 1); k->n += (int)n; } }
static void sk_repeat(Skeleton *k, char c, int n) { char b[2] = { c, 0 }; while (n-- > 0) sk(k, b); }
static void digits_skeleton(Skeleton *k, const Digits *d)
{
    static const char modes[] = "ceiling|floor|up|down|half-ceiling|half-floor|half-up|half-down|half-even"; char b[48];
    sk(k, " ");
    if (d->increment != 1) {   /* 25 with 3 digits: 0.025 */
        snprintf(b, sizeof b, "%d", d->increment); int n = (int)strlen(b); sk(k, "precision-increment/");
        if (n <= d->max_frac) { sk(k, "0."); sk_repeat(k, '0', d->max_frac - n); sk(k, b); } else { char c = b[n - d->max_frac]; b[n - d->max_frac] = 0; sk(k, b); if (d->max_frac) { b[0] = c; memmove(b + 1, b + n - d->max_frac + 1, d->max_frac); sk(k, "."); sk(k, b); } }
    } else {
        if (d->by != BY_SIGNIFICANT) { if (!d->max_frac && d->by == BY_FRACTION) sk(k, "precision-integer"); else { sk(k, "."); sk_repeat(k, '0', d->min_frac); sk_repeat(k, '#', d->max_frac - d->min_frac); } }
        if (d->by != BY_FRACTION) { if (d->by != BY_SIGNIFICANT) sk(k, "/"); sk_repeat(k, '@', d->min_sig); sk_repeat(k, '#', d->max_sig - d->min_sig); }
        if (d->by == BY_MORE) sk(k, "r"); else if (d->by == BY_LESS) sk(k, "s");
    }
    if (d->zeros) sk(k, "/w");
    sk(k, " rounding-mode-"); sk(k, enum_name(modes, d->mode, b));
    if (d->min_int > 1) { sk(k, " integer-width/+"); sk_repeat(k, '0', d->min_int); }
}
static UNumberFormatter *open_skeleton(const Skeleton *k, const char *id, UErrorCode *e)
{
    UChar s[sizeof k->s]; UParseError pe; u_charsToUChars(k->s, s, k->n + 1); return unumf_openForSkeletonAndLocaleWithError(s, k->n, id, &pe, e);
}

/* ---------- mathematical value: a double, or an exact decimal as a string ---------- */
typedef struct { double d; char *s; } Num;   /* s, if present, takes precedence over d */
/* exact 0x, 0o and 0b: converted to decimal by plain multiplication */
static char *radix_decimal(const char *s, int bits)
{
    size_t n = strlen(s), len = 1; char *r = malloc(n * bits / 3 + 3), *t;
    if (!r) return NULL;
    r[0] = 0;
    for (; *s; s++) {
        int c = lower(*s), v = digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 99, carry = v;
        if (v >= 1 << bits) { free(r); return NULL; }
        for (size_t i = 0; i < len; i++) { carry += r[i] << bits; r[i] = carry % 10; carry /= 10; }
        while (carry) { r[len++] = carry % 10; carry /= 10; }
    }
    if (!(t = malloc(len + 1))) { free(r); return NULL; }
    for (size_t i = 0; i < len; i++) t[i] = '0' + r[len - 1 - i];
    t[len] = 0; free(r); return t;
}
/* The engine reads 37 digits of a decimal, as ECMA-262 allows. ECMA-402 needs the exact value to know whether it exceeds the largest double. */
static int past_double(const char *s)
{
    static const char limit[] = "17976931348623158079372897140530341507993413271003782693617377898044496829276475094664901797758720709633028641669288791094655554785194040263065748867150582"
        "0681908902000708383676273854845817711531764475730270069855571366959622842914819860834936475292719074168444365510704342711559699508093042880177904174497792";
    char d[309]; int n = 0, point = 0, dot = 0, i;
    for (s += *s == '-' || *s == '+'; digit(*s) || *s == '.'; s++) {
        if (*s == '.') { dot = 1; continue; }
        if (n || *s != '0') { if (n < 309) d[n] = *s; n++; point += !dot; } else point -= dot;
    }
    if (point + (lower(*s) == 'e' ? atoi(s + 1) : 0) != 309) return 0;
    for (i = 0; i < 309; i++) { int c = i < n ? d[i] : '0'; if (c != limit[i]) return c > limit[i]; }
    return 1;
}
static int num_text(JSContext *ctx, JSValueConst v, Num *x)
{
    size_t n; const char *s0 = JS_ToCStringLen(ctx, &n, v), *s = s0; JSValue u; int bits;
    if (!s) return -1;
    u = JS_ToNumber(ctx, v); if (JS_ToFloat64(ctx, &x->d, u)) { JS_FreeCString(ctx, s0); return -1; }
    if (!isfinite(x->d) || !x->d) { JS_FreeCString(ctx, s0); return 0; }   /* what rounds to zero or infinity does so in the specification too */
    /* it is a valid, finite number: strips the spaces, which may be Unicode ones */
    while (*s && !digit(*s) && !strchr("+-.", *s)) s++;
    for (n = strlen(s); n && !alpha(s[n - 1]) && !digit(s[n - 1]) && s[n - 1] != '.'; n--) ;
    char *t = malloc(n + 1); if (!t) { JS_FreeCString(ctx, s0); JS_ThrowOutOfMemory(ctx); return -1; }
    memcpy(t, s, n); t[n] = 0; JS_FreeCString(ctx, s0);
    bits = t[0] == '0' && t[1] ? lower(t[1]) == 'x' ? 4 : lower(t[1]) == 'o' ? 3 : lower(t[1]) == 'b' ? 1 : 0 : 0;
    if (bits) { x->s = radix_decimal(t + 2, bits); free(t); return 0; }
    if (past_double(t)) { x->d = *t == '-' ? -INFINITY : INFINITY; free(t); return 0; }
    x->s = t; return 0;
}
static int to_num(JSContext *ctx, JSValueConst v, Num *x)   /* ToIntlMathematicalValue */
{
    JSValue p = JS_ToPrimitiveNumber(ctx, v); int k; x->s = NULL; x->d = 0;
    if (JS_IsException(p)) return -1;
    if (JS_IsBigInt(p)) { const char *s = JS_ToCString(ctx, p); k = s ? 0 : -1; if (s) { if (!(x->s = malloc(strlen(s) + 1))) { JS_ThrowOutOfMemory(ctx); k = -1; } else strcpy(x->s, s); JS_FreeCString(ctx, s); } }
    else if (JS_IsString(p)) k = num_text(ctx, p, x);
    else k = JS_ToFloat64(ctx, &x->d, p);
    JS_FreeValue(ctx, p); return k;
}
static int num_nan(const Num *x) { return !x->s && isnan(x->d); }
static void num_format(UNumberFormatter *f, const Num *x, UFormattedNumber *r, UErrorCode *e) { if (x->s) unumf_formatDecimal(f, x->s, (int)strlen(x->s), r, e); else unumf_formatDouble(f, x->d, r, e); }
static const char *num_decimal(JSContext *ctx, const Num *x, char *b)   /* b of 64 */
{
    if (x->s) return x->s;
    if (isinf(x->d)) return x->d < 0 ? "-Infinity" : "Infinity";
    if (!x->d) return signbit(x->d) ? "-0" : "0";
    JSValue v = JS_NewFloat64(ctx, x->d); const char *s = JS_ToCString(ctx, v); snprintf(b, 64, "%s", s ? s : "0"); JS_FreeCString(ctx, s); return b;
}

/* ---------- NumberFormat ---------- */
static const char styles[] = "decimal|percent|currency|unit", cur_displays[] = "code|symbol|narrowSymbol|name", cur_signs[] = "standard|accounting", widths[] = "short|narrow|long", groupings[] = "min2|auto|always|false", signs[] = "auto|never|always|exceptZero|negative";
enum { DECIMAL, PERCENT, CURRENCY, UNIT };
typedef struct {
    char locale[LOC_MAX], id[LOC_MAX], nu[40], currency[4], unit[64];
    int style, cur_display, cur_sign, unit_display, notation, compact, grouping, sign; Digits d;
    UNumberFormatter *f; UFormattedNumber *r; UNumberRangeFormatter *rf; UFormattedNumberRange *rr; JSValue bound;
} NumberFormat;
static void number_free(JSRuntime *rt, JSValueConst v)
{
    NumberFormat *f = JS_GetOpaque(v, intl_id(I_NUMBER));
    if (!f) return;
    if (f->f) unumf_close(f->f); if (f->r) unumf_closeResult(f->r); if (f->rf) unumrf_close(f->rf); if (f->rr) unumrf_closeResult(f->rr);
    JS_FreeValueRT(rt, f->bound); js_free_rt(rt, f);
}
static void number_mark(JSRuntime *rt, JSValueConst v, JS_MarkFunc *mark) { NumberFormat *f = JS_GetOpaque(v, intl_id(I_NUMBER)); if (f) JS_MarkValue(rt, f->bound, mark); }
static int unit_ok(const char *s)
{
    const char *p = strstr(s, "-per-");
    return p ? enum_find(units, s, p - s) >= 0 && enum_find(units, p + 5, strlen(p + 5)) >= 0 : enum_find(units, s, strlen(s)) >= 0;
}
static int opt_grouping(JSContext *ctx, JSValueConst o, int def)
{
    JSValue v = JS_GetPropertyStr(ctx, o, "useGrouping"); const char *s; int b, i;
    if (JS_IsException(v)) return FAIL;
    if (JS_IsUndefined(v)) return def;
    if (JS_IsBool(v)) { b = JS_ToBool(ctx, v); return b ? 2 : 3; }
    if (!(b = JS_ToBool(ctx, v))) { JS_FreeValue(ctx, v); return 3; }
    s = JS_ToCString(ctx, v); JS_FreeValue(ctx, v); if (!s) return FAIL;
    i = !strcmp(s, "true") || !strcmp(s, "false") ? def : enum_find("min2|auto|always", s, strlen(s)); JS_FreeCString(ctx, s);
    if (i == NONE) { JS_ThrowRangeError(ctx, "useGrouping must be either true, false, \"min2\", \"auto\", or \"always\""); return FAIL; }
    return i;
}
static void number_skeleton(const NumberFormat *f, Skeleton *k)
{
    static const char sign[] = "auto|never|always|except-zero|negative"; char b[32];
    k->n = 0; *k->s = 0; digits_skeleton(k, &f->d); sk(k, " numbering-system/"); sk(k, f->nu);
    if (f->style == PERCENT) sk(k, " percent scale/100");
    if (f->style == CURRENCY) { sk(k, " currency/"); sk(k, f->currency); sk(k, f->cur_display == 0 ? " unit-width-iso-code" : f->cur_display == 2 ? " unit-width-narrow" : f->cur_display == 3 ? " unit-width-full-name" : " unit-width-short"); }
    if (f->style == UNIT) { sk(k, " unit/"); sk(k, f->unit); sk(k, f->unit_display == 0 ? " unit-width-short" : f->unit_display == 1 ? " unit-width-narrow" : " unit-width-full-name"); }
    if (f->notation) sk(k, f->notation == 1 ? " scientific" : f->notation == 2 ? " engineering" : f->compact ? " compact-long" : " compact-short");
    sk(k, f->grouping == 0 ? " group-min2" : f->grouping == 1 ? " group-auto" : f->grouping == 2 ? " group-on-aligned" : " group-off");
    enum_name(sign, f->sign, b); sk(k, " sign-");
    if (f->style == CURRENCY && f->cur_sign && f->sign != 1) { sk(k, "accounting"); if (f->sign) { sk(k, "-"); sk(k, b); } } else sk(k, b);
}
static int number_init(JSContext *ctx, NumberFormat *f, JSValueConst locales, JSValueConst options)
{
    Texts t; JSValue o; Key key = { "nu" }; const char *s; int err, i, def_min, def_max; Skeleton k; UErrorCode e = U_ZERO_ERROR;
    f->bound = JS_UNDEFINED;
    if (locale_list(ctx, locales, &t)) return -1;
    o = options_object(ctx, options, 1); if (JS_IsException(o)) { texts_free(&t); return -1; }
    if (opt_enum(ctx, o, "localeMatcher", "lookup|best fit", 1) == FAIL || opt_type(ctx, o, "numberingSystem", key.opt, sizeof key.opt) == FAIL) { texts_free(&t); goto fail; }
    if (resolve_locale(ctx, I_NUMBER, &t, &key, 1, f->locale, f->id)) goto fail;
    if (*key.val) strcpy(f->nu, key.val); else default_numbering(f->id, f->nu);
    if ((f->style = opt_enum(ctx, o, "style", styles, 0)) == FAIL) goto fail;
    s = opt_text(ctx, o, "currency", &err); if (err) goto fail;
    if (s) { if (strlen(s) != 3 || !all(s, 3, 1, 0)) { JS_ThrowRangeError(ctx, "currency is not a well-formed currency code"); JS_FreeCString(ctx, s); goto fail; } for (i = 0; i < 4; i++) f->currency[i] = s[i] ? s[i] & ~32 : 0; JS_FreeCString(ctx, s); }
    else if (f->style == CURRENCY) { JS_ThrowTypeError(ctx, "currency must be a string"); goto fail; }
    if ((f->cur_display = opt_enum(ctx, o, "currencyDisplay", cur_displays, 1)) == FAIL || (f->cur_sign = opt_enum(ctx, o, "currencySign", cur_signs, 0)) == FAIL) goto fail;
    s = opt_text(ctx, o, "unit", &err); if (err) goto fail;
    if (s) { err = !unit_ok(s); snprintf(f->unit, sizeof f->unit, "%s", s); JS_FreeCString(ctx, s); if (err) { JS_ThrowRangeError(ctx, "unit is not a well-formed unit identifier"); goto fail; } }
    else if (f->style == UNIT) { JS_ThrowTypeError(ctx, "unit must be a string"); goto fail; }
    if ((f->unit_display = opt_enum(ctx, o, "unitDisplay", widths, 0)) == FAIL || (f->notation = opt_enum(ctx, o, "notation", notations, 0)) == FAIL) goto fail;
    def_min = 0; def_max = f->style == PERCENT ? 0 : 3;
    if (f->style == CURRENCY && !f->notation) { UChar c[4]; u_charsToUChars(f->currency, c, 4); def_min = def_max = ucurr_getDefaultFractionDigits(c, &e); if (U_FAILURE(e)) { def_min = def_max = 2; e = U_ZERO_ERROR; } }
    if (digit_options(ctx, o, &f->d, def_min, def_max, f->notation == 3)) goto fail;
    if ((f->compact = opt_enum(ctx, o, "compactDisplay", "short|long", 0)) == FAIL || (f->grouping = opt_grouping(ctx, o, f->notation == 3 ? 0 : 1)) == FAIL || (f->sign = opt_enum(ctx, o, "signDisplay", signs, 0)) == FAIL) goto fail;
    JS_FreeValue(ctx, o); number_skeleton(f, &k); f->f = open_skeleton(&k, f->id, &e); f->r = unumf_openResult(&e);
    if (U_FAILURE(e)) { icu_error(ctx, e); return -1; }
    return 0;
fail:
    JS_FreeValue(ctx, o); return -1;
}
/* A new service: allocates the structure and initializes it; on error the finalizer cleans up. */
static JSValue service_new(JSContext *ctx, JSValueConst target, int kind, size_t size, int (*init)(JSContext *, void *, JSValueConst, JSValueConst), int argc, JSValueConst *a)
{
    JSValue o = JS_NewObjectFromCtor(ctx, target, intl_id(kind)); void *p;
    if (JS_IsException(o)) return o;
    if (!(p = js_mallocz(ctx, size))) { JS_FreeValue(ctx, o); return JS_EXCEPTION; }
    JS_SetOpaque(o, p);
    if (init(ctx, p, argc > 0 ? a[0] : JS_UNDEFINED, argc > 1 ? a[1] : JS_UNDEFINED)) { JS_FreeValue(ctx, o); return JS_EXCEPTION; }
    return o;
}
#define NEW(kind, type, init) service_new(ctx, target, kind, sizeof(type), (int (*)(JSContext *, void *, JSValueConst, JSValueConst))init, argc, a)
/* Legacy constructors: Intl.X.call(an object that inherits from X) stores the formatter on the object, under a symbol. */
static int inherits(JSContext *ctx, JSValueConst v, int kind)
{
    JSValue proto = JS_GetClassProto(ctx, intl_id(kind)), p; int found = 0;
    if (JS_IsObject(v)) for (p = JS_GetPrototype(ctx, v); JS_IsObject(p) && !(found = JS_IsStrictEqual(ctx, p, proto)); ) { JSValue q = JS_GetPrototype(ctx, p); JS_FreeValue(ctx, p); p = q; } else p = JS_UNDEFINED;
    if (JS_IsException(p)) found = -1;
    JS_FreeValue(ctx, p); JS_FreeValue(ctx, proto); return found;
}
static JSValue legacy_new(JSContext *ctx, JSValueConst target, int kind, JSValue (*make)(JSContext *, JSValueConst, int, JSValueConst *), int argc, JSValueConst *a)
{
    int old = inherits(ctx, target, kind); JSValue v, sym; JSAtom k;
    if (old < 0) return JS_EXCEPTION;
    v = make(ctx, old || !JS_IsConstructor(ctx, target) ? JS_UNDEFINED : target, argc, a);
    if (!old || JS_IsException(v)) return v;
    sym = JS_GetClassProto(ctx, intl_id(I_COUNT)); k = JS_ValueToAtom(ctx, sym); JS_FreeValue(ctx, sym);
    old = JS_DefinePropertyValue(ctx, target, k, v, JS_PROP_THROW); JS_FreeAtom(ctx, k); return old < 0 ? JS_EXCEPTION : JS_DupValue(ctx, target);
}
static void *legacy_this(JSContext *ctx, JSValueConst v, int kind, JSValue *hold)   /* the formatter; *hold must be freed after use */
{
    void *p = JS_GetOpaque(v, intl_id(kind)); JSValue sym; JSAtom k; int old;
    *hold = JS_UNDEFINED;
    if (p) return *hold = JS_DupValue(ctx, v), p;
    if ((old = inherits(ctx, v, kind)) < 0) return NULL;
    if (!old) return intl_this(ctx, v, kind);
    sym = JS_GetClassProto(ctx, intl_id(I_COUNT)); k = JS_ValueToAtom(ctx, sym); JS_FreeValue(ctx, sym);
    *hold = JS_GetProperty(ctx, v, k); JS_FreeAtom(ctx, k); return JS_IsException(*hold) ? NULL : intl_this(ctx, *hold, kind);
}
static JSValue number_make(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_NUMBER, NumberFormat, number_init); }
static JSValue number_new(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return legacy_new(ctx, target, I_NUMBER, number_make, argc, a); }

typedef struct { const NumberFormat *f; const Num *x, *y; } NumberParts;
static const char *number_part(const Span *s, const UChar *t, void *arg)
{
    const NumberParts *p = arg; const Num *x = p->x;
    switch (s->field) {
    case UNUM_INTEGER_FIELD:
        if (u_charDigitValue(U16_IS_LEAD(*t) ? U16_GET_SUPPLEMENTARY(t[0], t[1]) : *t) < 0) { if (num_nan(x)) return "nan"; if ((!x->s && isinf(x->d)) || (p->y && !p->y->s && isinf(p->y->d))) return "infinity"; }
        return "integer";
    case UNUM_FRACTION_FIELD: return "fraction";
    case UNUM_DECIMAL_SEPARATOR_FIELD: return "decimal";
    case UNUM_EXPONENT_SYMBOL_FIELD: return "exponentSeparator";
    case UNUM_EXPONENT_SIGN_FIELD: return *t == '+' ? "exponentPlusSign" : "exponentMinusSign";
    case UNUM_EXPONENT_FIELD: return "exponentInteger";
    case UNUM_GROUPING_SEPARATOR_FIELD: return "group";
    case UNUM_CURRENCY_FIELD: return "currency";
    case UNUM_PERCENT_FIELD: return p->f->style == UNIT ? "unit" : "percentSign";
    case UNUM_SIGN_FIELD: for (; *t == 0x200e || *t == 0x200f || *t == 0x61c; t++) ; return *t == '+' || *t == 0xff0b ? "plusSign" : "minusSign";
    case UNUM_MEASURE_UNIT_FIELD: return "unit";
    case UNUM_COMPACT_FIELD: return "compact";
    case UNUM_APPROXIMATELY_SIGN_FIELD: return "approximatelySign";
    default: return "literal";
    }
}
static JSValue number_run(JSContext *ctx, NumberFormat *f, JSValueConst v, int parts)
{
    Num x; UErrorCode e = U_ZERO_ERROR; JSValue r; const UFormattedValue *u;
    if (to_num(ctx, v, &x)) return JS_EXCEPTION;
    num_format(f->f, &x, f->r, &e); u = unumf_resultAsValue(f->r, &e);
    if (U_FAILURE(e)) r = icu_error(ctx, e); else if (parts) { NumberParts p = { f, &x }; r = value_parts(ctx, u, number_part, &p, 0); } else r = value_text(ctx, u, 0);
    free(x.s); return r;
}
static JSValue number_bound(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int magic, JSValue *data) { return number_run(ctx, JS_GetOpaque(data[0], intl_id(I_NUMBER)), argc ? a[0] : JS_UNDEFINED, 0); }
static JSValue number_get_format(JSContext *ctx, JSValueConst this_)
{
    JSValue hold; NumberFormat *f = legacy_this(ctx, this_, I_NUMBER, &hold); JSValue r = JS_EXCEPTION;
    if (f) { if (JS_IsUndefined(f->bound)) f->bound = JS_NewCFunctionData2(ctx, number_bound, "", 1, 0, 1, (JSValueConst *)&hold); r = JS_DupValue(ctx, f->bound); }
    JS_FreeValue(ctx, hold); return r;
}
static JSValue number_parts(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { NumberFormat *f = intl_this(ctx, this_, I_NUMBER); return f ? number_run(ctx, f, a[0], 1) : JS_EXCEPTION; }
static int open_range(const Skeleton *k, const char *id, UNumberRangeFormatter **rf, UFormattedNumberRange **rr, UErrorCode *e)
{
    UChar s[sizeof k->s]; UParseError pe;
    if (*rf) return 0;
    u_charsToUChars(k->s, s, k->n + 1);
    *rf = unumrf_openForSkeletonWithCollapseAndIdentityFallback(s, k->n, UNUM_RANGE_COLLAPSE_AUTO, UNUM_IDENTITY_FALLBACK_APPROXIMATELY, id, &pe, e); *rr = unumrf_openResult(e); return U_FAILURE(*e);
}
static int two_nums(JSContext *ctx, JSValueConst *a, Num *x, Num *y)
{
    x->s = y->s = NULL;
    if (JS_IsUndefined(a[0]) || JS_IsUndefined(a[1])) { JS_ThrowTypeError(ctx, "start or end is undefined"); return -1; }
    if (to_num(ctx, a[0], x) || to_num(ctx, a[1], y)) return -1;
    if (num_nan(x) || num_nan(y)) { JS_ThrowRangeError(ctx, "Passed numbers are out of range"); return -1; }
    return 0;
}
static JSValue number_range(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int parts)
{
    NumberFormat *f = intl_this(ctx, this_, I_NUMBER); Num x, y; UErrorCode e = U_ZERO_ERROR; Skeleton k; JSValue r = JS_EXCEPTION; char b[64], c[64]; const UFormattedValue *u;
    if (!f) return r;
    if (!two_nums(ctx, a, &x, &y)) {
        number_skeleton(f, &k); open_range(&k, f->id, &f->rf, &f->rr, &e);
        unumrf_formatDecimalRange(f->rf, num_decimal(ctx, &x, b), (int)strlen(num_decimal(ctx, &x, b)), num_decimal(ctx, &y, c), (int)strlen(num_decimal(ctx, &y, c)), f->rr, &e); u = unumrf_resultAsValue(f->rr, &e);
        if (U_FAILURE(e)) r = icu_error(ctx, e); else if (parts) { NumberParts p = { f, &x, &y }; r = value_parts(ctx, u, number_part, &p, 1); } else r = value_text(ctx, u, 0);
    }
    free(x.s); free(y.s); return r;
}
static JSValue number_resolved(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    JSValue hold, o = JS_EXCEPTION; NumberFormat *f = legacy_this(ctx, this_, I_NUMBER, &hold);
    if (f) {
        o = JS_NewObject(ctx); put_str(ctx, o, "locale", f->locale); put_str(ctx, o, "numberingSystem", f->nu); put_enum(ctx, o, "style", styles, f->style);
        if (f->style == CURRENCY) { put_str(ctx, o, "currency", f->currency); put_enum(ctx, o, "currencyDisplay", cur_displays, f->cur_display); put_enum(ctx, o, "currencySign", cur_signs, f->cur_sign); }
        if (f->style == UNIT) { put_str(ctx, o, "unit", f->unit); put_enum(ctx, o, "unitDisplay", widths, f->unit_display); }
        digits_shown(ctx, o, &f->d); if (f->grouping == 3) put(ctx, o, "useGrouping", JS_FALSE); else put_enum(ctx, o, "useGrouping", groupings, f->grouping);
        put_enum(ctx, o, "notation", notations, f->notation); if (f->notation == 3) put_enum(ctx, o, "compactDisplay", "short|long", f->compact);
        put_enum(ctx, o, "signDisplay", signs, f->sign); rounding_shown(ctx, o, &f->d);
    }
    JS_FreeValue(ctx, hold); return o;
}
static const JSCFunctionListEntry number_proto[] = {
    JS_CGETSET_DEF("format", number_get_format, NULL), JS_CFUNC_MAGIC_DEF("formatRange", 2, number_range, 0), JS_CFUNC_MAGIC_DEF("formatRangeToParts", 2, number_range, 1),
    JS_CFUNC_DEF("formatToParts", 1, number_parts), JS_CFUNC_DEF("resolvedOptions", 0, number_resolved), TAG("Intl.NumberFormat"),
};

/* ---------- PluralRules ---------- */
typedef struct { char locale[LOC_MAX], id[LOC_MAX]; int type, notation, compact; Digits d; UPluralRules *p; UNumberFormatter *f; UFormattedNumber *r; UNumberRangeFormatter *rf; UFormattedNumberRange *rr; } PluralRules;
static void plural_free(JSRuntime *rt, JSValueConst v)
{
    PluralRules *f = JS_GetOpaque(v, intl_id(I_PLURAL));
    if (!f) return;
    if (f->p) uplrules_close(f->p); if (f->f) unumf_close(f->f); if (f->r) unumf_closeResult(f->r); if (f->rf) unumrf_close(f->rf); if (f->rr) unumrf_closeResult(f->rr);
    js_free_rt(rt, f);
}
static void plural_skeleton(const PluralRules *f, Skeleton *k) { k->n = 0; digits_skeleton(k, &f->d); if (f->notation) sk(k, f->notation == 1 ? " scientific" : f->notation == 2 ? " engineering" : f->compact ? " compact-long" : " compact-short"); }
static int plural_init(JSContext *ctx, PluralRules *f, JSValueConst locales, JSValueConst options)
{
    Texts t; JSValue o; UErrorCode e = U_ZERO_ERROR; Skeleton k; int r = -1;
    if (locale_list(ctx, locales, &t)) return -1;
    o = options_object(ctx, options, 1); if (JS_IsException(o)) { texts_free(&t); return -1; }
    if (opt_enum(ctx, o, "localeMatcher", "lookup|best fit", 1) == FAIL || (f->type = opt_enum(ctx, o, "type", "cardinal|ordinal", 0)) == FAIL || (f->notation = opt_enum(ctx, o, "notation", notations, 0)) == FAIL
        || (f->compact = opt_enum(ctx, o, "compactDisplay", "short|long", 0)) == FAIL || digit_options(ctx, o, &f->d, 0, 3, f->notation == 3)) texts_free(&t);
    else if (!resolve_locale(ctx, I_PLURAL, &t, NULL, 0, f->locale, f->id)) {
        plural_skeleton(f, &k); f->p = uplrules_openForType(f->id, f->type ? UPLURAL_TYPE_ORDINAL : UPLURAL_TYPE_CARDINAL, &e); f->f = open_skeleton(&k, f->id, &e); f->r = unumf_openResult(&e);
        if (U_FAILURE(e)) icu_error(ctx, e); else r = 0;
    }
    JS_FreeValue(ctx, o); return r;
}
static JSValue plural_new(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_PLURAL, PluralRules, plural_init); }
static JSValue plural_select(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    PluralRules *f = intl_this(ctx, this_, I_PLURAL); Num x; UErrorCode e = U_ZERO_ERROR; UChar w[16]; int n = 0;
    if (!f || to_num(ctx, a[0], &x)) return JS_EXCEPTION;
    if (!x.s && !isfinite(x.d)) return JS_NewString(ctx, "other");
    num_format(f->f, &x, f->r, &e); if (U_SUCCESS(e)) n = uplrules_selectFormatted(f->p, f->r, w, 16, &e);
    free(x.s); return U_FAILURE(e) ? icu_error(ctx, e) : u16(ctx, w, n);
}
static JSValue plural_range(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    PluralRules *f = intl_this(ctx, this_, I_PLURAL); Num x, y; UErrorCode e = U_ZERO_ERROR; UChar w[16]; int n; Skeleton k; char b[64], c[64]; JSValue r = JS_EXCEPTION;
    if (!f) return r;
    if (!two_nums(ctx, a, &x, &y)) {
        plural_skeleton(f, &k); open_range(&k, f->id, &f->rf, &f->rr, &e); unumrf_formatDecimalRange(f->rf, num_decimal(ctx, &x, b), (int)strlen(num_decimal(ctx, &x, b)), num_decimal(ctx, &y, c), (int)strlen(num_decimal(ctx, &y, c)), f->rr, &e);
        n = U_SUCCESS(e) ? uplrules_selectForRange(f->p, f->rr, w, 16, &e) : 0; r = U_FAILURE(e) ? icu_error(ctx, e) : u16(ctx, w, n);
    }
    free(x.s); free(y.s); return r;
}
static JSValue plural_resolved(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    static const char *const names[] = { "zero", "one", "two", "few", "many", "other" };
    PluralRules *f = intl_this(ctx, this_, I_PLURAL); JSValue o, list; UErrorCode e = U_ZERO_ERROR; UEnumeration *u; const char *s; int has = 0, k = 0;
    if (!f) return JS_EXCEPTION;
    o = JS_NewObject(ctx); put_str(ctx, o, "locale", f->locale); put_enum(ctx, o, "type", "cardinal|ordinal", f->type); put_enum(ctx, o, "notation", notations, f->notation);
    if (f->notation == 3) put_enum(ctx, o, "compactDisplay", "short|long", f->compact);
    digits_shown(ctx, o, &f->d); u = uplrules_getKeywords(f->p, &e);
    while (U_SUCCESS(e) && (s = uenum_next(u, NULL, &e))) for (int i = 0; i < 6; i++) if (!strcmp(s, names[i])) has |= 1 << i;
    if (u) uenum_close(u);
    list = JS_NewArray(ctx); for (int i = 0; i < 6; i++) if (has >> i & 1) JS_DefinePropertyValueUint32(ctx, list, k++, JS_NewString(ctx, names[i]), JS_PROP_C_W_E);
    put(ctx, o, "pluralCategories", list); rounding_shown(ctx, o, &f->d); return o;
}
static const JSCFunctionListEntry plural_proto[] = { JS_CFUNC_DEF("select", 1, plural_select), JS_CFUNC_DEF("selectRange", 2, plural_range), JS_CFUNC_DEF("resolvedOptions", 0, plural_resolved), TAG("Intl.PluralRules") };

/* The toLocale* methods create a formatter on each call. In the common case, with no options and a string locale, the
   context keeps the object; it is not visible to the program. */
static const char *own_zone(JSContext *ctx);
static JSValue cached(JSContext *ctx, int kind, JSValue (*make)(JSContext *, JSValueConst, int, JSValueConst *), int argc, JSValueConst *a)
{
    JSValue box, v; const char *s = NULL; char key[128]; size_t n; JSClassID slot = intl_id(I_CACHE); int count = 0;
    if ((argc > 1 && !JS_IsUndefined(a[1])) || (argc && !JS_IsUndefined(a[0]) && !JS_IsString(a[0]))) return make(ctx, JS_UNDEFINED, argc, a);
    if (argc && JS_IsString(a[0]) && !(s = JS_ToCStringLen(ctx, &n, a[0]))) return JS_EXCEPTION;
    if (s && (n > 40 || strlen(s) != n)) { JS_FreeCString(ctx, s); return make(ctx, JS_UNDEFINED, argc, a); }
    snprintf(key, sizeof key, "%d%s%s%s%s", kind, s ? ":" : "", s ? s : "", kind < 3 ? "@" : "", kind < 3 ? own_zone(ctx) : "");   /* 0 to 2: dates, which follow the local time zone */
    JS_FreeCString(ctx, s);
    box = JS_GetClassProto(ctx, slot); v = JS_IsObject(box) ? JS_GetPropertyStr(ctx, box, key) : JS_UNDEFINED;
    if (JS_IsUndefined(v) && !JS_IsException(v = make(ctx, JS_UNDEFINED, argc, a))) {
        JSValue c = JS_IsObject(box) ? JS_GetPropertyStr(ctx, box, "n") : JS_UNDEFINED; if (!JS_IsUndefined(c)) JS_ToInt32(ctx, &count, c);
        if (!JS_IsObject(box) || count >= 32) { JS_FreeValue(ctx, box); box = JS_NewObjectProto(ctx, JS_NULL); JS_SetClassProto(ctx, slot, JS_DupValue(ctx, box)); count = 0; }
        put(ctx, box, key, JS_DupValue(ctx, v)); put(ctx, box, "n", JS_NewInt32(ctx, count + 1));
    }
    JS_FreeValue(ctx, box); return v;
}

/* ---------- toLocaleString of Number and BigInt ---------- */
static JSValue number_locale_string(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int big)
{
    JSValue v = JS_GetPrimitiveValue(ctx, this_), f, r;
    if (!(big ? JS_IsBigInt(v) : JS_IsNumber(v))) { JS_FreeValue(ctx, v); return JS_ThrowTypeError(ctx, big ? "not a BigInt" : "not a number"); }
    f = cached(ctx, 3, number_make, argc, a); r = JS_IsException(f) ? f : number_run(ctx, JS_GetOpaque(f, intl_id(I_NUMBER)), v, 0);
    JS_FreeValue(ctx, v); if (!JS_IsException(f)) JS_FreeValue(ctx, f);
    return r;
}

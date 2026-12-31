/* Options, time zones, value conversion and duration arithmetic: what the classes use. */

typedef struct { double d[4]; TInt time; } Internal;   /* InternalDurationRecord: years, months, weeks, days; and the time in ns */

/* ---------- objects ---------- */
static JSClassID class_id(int kind) { return JS_GetTemporalClassID() + kind; }
static Temporal *as(JSValueConst v, int kind) { return JS_GetClassID(v) == class_id(kind) ? JS_GetOpaque(v, class_id(kind)) : NULL; }
static Temporal *as_any(JSValueConst v)
{
    int id = (int)JS_GetClassID(v) - (int)class_id(0); return id >= 0 && id < T_COUNT ? JS_GetOpaque(v, class_id(id)) : NULL;
}
static Temporal *get(JSContext *ctx, JSValueConst v, int kind) { return JS_GetOpaque2(ctx, v, class_id(kind)); }
static int temporal_ready(JSContext *ctx);
static JSValue wrap(JSContext *ctx, JSValueConst target, const Temporal *t)
{
    JSValue o; Temporal *p;
    if (JS_IsUndefined(target) && temporal_ready(ctx)) return JS_EXCEPTION;
    o = JS_NewObjectFromCtor(ctx, target, class_id(t->kind));
    if (JS_IsException(o)) return o;
    if (!(p = js_malloc(ctx, sizeof *p))) { JS_FreeValue(ctx, o); return JS_EXCEPTION; }
    *p = *t; JS_SetOpaque(o, p); return o;
}
static JSValue make_date(JSContext *ctx, JSValueConst target, TDate d, int cal)
{
    Temporal t = { .kind = T_DATE, .cal = (uint8_t)cal, .date = d }; if (!date_valid(d)) { out_of_range(ctx); return JS_EXCEPTION; } return wrap(ctx, target, &t);
}
static JSValue make_datetime(JSContext *ctx, JSValueConst target, TDate d, TTime h, int cal)
{
    Temporal t = { .kind = T_DATETIME, .cal = (uint8_t)cal, .date = d, .time = h }; if (!datetime_valid(d, h)) { out_of_range(ctx); return JS_EXCEPTION; } return wrap(ctx, target, &t);
}
static JSValue make_yearmonth(JSContext *ctx, JSValueConst target, TDate d, int cal)
{
    Temporal t = { .kind = T_YEARMONTH, .cal = (uint8_t)cal, .date = d }; if (!yearmonth_valid(d)) { out_of_range(ctx); return JS_EXCEPTION; } return wrap(ctx, target, &t);
}
static JSValue make_monthday(JSContext *ctx, JSValueConst target, TDate d, int cal)
{
    Temporal t = { .kind = T_MONTHDAY, .cal = (uint8_t)cal, .date = d }; if (!date_valid(d)) { out_of_range(ctx); return JS_EXCEPTION; } return wrap(ctx, target, &t);
}
static JSValue make_time(JSContext *ctx, JSValueConst target, TTime h) { Temporal t = { .kind = T_TIME, .time = h }; return wrap(ctx, target, &t); }
static JSValue make_instant(JSContext *ctx, JSValueConst target, TInt ns)
{
    Temporal t = { .kind = T_INSTANT, .ns = ns }; if (!ns_valid(ns)) { out_of_range(ctx); return JS_EXCEPTION; } return wrap(ctx, target, &t);
}
static JSValue make_zoned(JSContext *ctx, JSValueConst target, TInt ns, const char *zone, int cal)
{
    Temporal t = { .kind = T_ZONED, .cal = (uint8_t)cal, .ns = ns }; if (!ns_valid(ns)) { out_of_range(ctx); return JS_EXCEPTION; } strcpy(t.u.zone, zone); return wrap(ctx, target, &t);
}

/* ---------- options ---------- */
static int opt_object(JSContext *ctx, JSValueConst v) { return JS_IsUndefined(v) || JS_IsObject(v) ? 0 : type_error(ctx, "options must be an object"); }
static int option_text(JSContext *ctx, JSValueConst v, char *out)   /* 24 bytes; a long string or one with a NUL is no option at all */
{
    size_t n; const char *s = JS_ToCStringLen(ctx, &n, v); if (!s) return -1;
    snprintf(out, 24, "%s", n != strlen(s) ? "?" : s); JS_FreeCString(ctx, s); return 0;
}
static int opt_text(JSContext *ctx, JSValueConst o, const char *name, char *out)   /* 24 bytes; 1 if the option was given */
{
    JSValue v; int r; *out = 0; if (JS_IsUndefined(o)) return 0;
    v = JS_GetPropertyStr(ctx, o, name); if (JS_IsException(v)) return -1; if (JS_IsUndefined(v)) return 0;
    r = option_text(ctx, v, out); JS_FreeValue(ctx, v); return r ? -1 : 1;
}
static int find_name(const char *list, const char *s)
{
    size_t n = strlen(s); int i = 0; for (const char *p = list; ; i++) { const char *e = strchr(p, '|'); size_t m = e ? (size_t)(e - p) : strlen(p); if (m == n && !memcmp(p, s, n)) return i; if (!e) return -1; p = e + 1; }
}
static int bad_option(JSContext *ctx, const char *name, const char *s) { JS_ThrowRangeError(ctx, "invalid value for option %s: %s", name, s); return -1; }
static int opt_enum(JSContext *ctx, JSValueConst o, const char *name, const char *list, int def, int *out)
{
    char b[24]; int r = opt_text(ctx, o, name, b); if (r < 0) return -1; if (!r) { *out = def; return 0; }
    *out = find_name(list, b); return *out < 0 ? bad_option(ctx, name, b) : 0;
}
static int unit_find(const char *s)
{
    int i = find_name("year|month|week|day|hour|minute|second|millisecond|microsecond|nanosecond|auto|years|months|weeks|days|hours|minutes|seconds|milliseconds|microseconds|nanoseconds", s);
    return i > U_AUTO ? i - 11 : i;
}
static int opt_unit(JSContext *ctx, JSValueConst o, const char *name, int *out)
{
    char b[24]; int r = opt_text(ctx, o, name, b); if (r < 0) return -1; *out = U_NONE; if (!r) return 0;
    *out = unit_find(b); return *out < 0 ? bad_option(ctx, name, b) : 0;
}
static int opt_overflow(JSContext *ctx, JSValueConst o, int *reject) { return opt_object(ctx, o) || opt_enum(ctx, o, "overflow", "constrain|reject", 0, reject) ? -1 : 0; }
enum { D_COMPATIBLE, D_EARLIER, D_LATER, D_REJECT };
static int opt_disambiguation(JSContext *ctx, JSValueConst o, int *out) { return opt_enum(ctx, o, "disambiguation", "compatible|earlier|later|reject", D_COMPATIBLE, out); }
enum { O_PREFER, O_USE, O_IGNORE, O_REJECT };
static int opt_offset(JSContext *ctx, JSValueConst o, int def, int *out) { return opt_enum(ctx, o, "offset", "prefer|use|ignore|reject", def, out); }
static int opt_mode(JSContext *ctx, JSValueConst o, int def, int *out) { return opt_enum(ctx, o, "roundingMode", "ceil|floor|expand|trunc|halfCeil|halfFloor|halfExpand|halfTrunc|halfEven", def, out); }
enum { SHOW_AUTO, SHOW_ALWAYS, SHOW_NEVER, SHOW_CRITICAL };
static int opt_calendar_name(JSContext *ctx, JSValueConst o, int *out) { return opt_enum(ctx, o, "calendarName", "auto|always|never|critical", SHOW_AUTO, out); }
static int opt_increment(JSContext *ctx, JSValueConst o, int64_t *out)
{
    JSValue v; double d; int r; *out = 1; if (JS_IsUndefined(o)) return 0;
    v = JS_GetPropertyStr(ctx, o, "roundingIncrement"); if (JS_IsException(v)) return -1; if (JS_IsUndefined(v)) return 0;
    r = to_integer(ctx, v, "roundingIncrement", &d); JS_FreeValue(ctx, v); if (r) return -1;
    if (d < 1 || d > 1e9) return range_error(ctx, "roundingIncrement is out of range");
    *out = (int64_t)d; return 0;
}
static int check_increment(JSContext *ctx, int64_t inc, int64_t dividend, int inclusive)
{
    int64_t max = inclusive ? dividend : dividend > 1 ? dividend - 1 : 1; return inc > max || dividend % inc ? range_error(ctx, "roundingIncrement does not divide the next larger unit") : 0;
}
static int opt_digits(JSContext *ctx, JSValueConst o, int *out)
{
    JSValue v; double d; *out = P_AUTO; if (JS_IsUndefined(o)) return 0;
    v = JS_GetPropertyStr(ctx, o, "fractionalSecondDigits"); if (JS_IsException(v)) return -1; if (JS_IsUndefined(v)) return 0;
    if (!JS_IsNumber(v)) {
        char b[24]; int r = option_text(ctx, v, b); JS_FreeValue(ctx, v); if (r) return -1;
        return strcmp(b, "auto") ? range_error(ctx, "fractionalSecondDigits must be auto or 0 to 9") : 0;
    }
    JS_ToFloat64(ctx, &d, v); JS_FreeValue(ctx, v); if (!isfinite(d) || floor(d) < 0 || floor(d) > 9) return range_error(ctx, "fractionalSecondDigits must be auto or 0 to 9");
    *out = (int)floor(d); return 0;
}
/* ToSecondsStringPrecisionRecord: the precision of the string and the rounding increment, in ns */
static int seconds_precision(JSContext *ctx, int unit, int digits, int *precision, int64_t *step)
{
    static const int64_t ten[] = { 1000000000, 100000000, 10000000, 1000000, 100000, 10000, 1000, 100, 10, 1 };
    if (unit != U_NONE) {
        if (unit <= U_HOUR || unit == U_AUTO) return range_error(ctx, "invalid smallestUnit");
        *precision = unit == U_MINUTE ? P_MINUTE : (unit - U_SECOND) * 3; *step = unit_ns[unit];
    } else { *precision = digits; *step = digits == P_AUTO ? 1 : ten[digits]; }
    return 0;
}
typedef struct { int largest, smallest, mode; int64_t inc; } Settings;
/* GetDifferenceSettings. min and max: the accepted units; bad: the mask of the forbidden ones among them. */
static int difference_settings(JSContext *ctx, JSValueConst o, int since, int max, int min, unsigned bad, int fallback, int def, Settings *s)
{
    if (opt_object(ctx, o) || opt_unit(ctx, o, "largestUnit", &s->largest) || opt_increment(ctx, o, &s->inc) || opt_mode(ctx, o, R_TRUNC, &s->mode) || opt_unit(ctx, o, "smallestUnit", &s->smallest)) return -1;
#define BAD(u) ((u) != U_NONE && ((u) < max || (u) > min || bad >> (u) & 1))
    if (s->largest == U_AUTO) s->largest = U_NONE;
    if (BAD(s->largest)) return range_error(ctx, "invalid largestUnit");
    if (since) s->mode = round_negate(s->mode);
    if (BAD(s->smallest)) return range_error(ctx, "invalid smallestUnit");
#undef BAD
    if (s->smallest == U_NONE) s->smallest = fallback;
    if (s->largest == U_NONE) s->largest = larger(def, s->smallest);
    if (s->largest > s->smallest) return range_error(ctx, "smallestUnit cannot be larger than largestUnit");
    return unit_max[s->smallest] ? check_increment(ctx, s->inc, unit_max[s->smallest], 0) : 0;
}

/* ---------- time zones ---------- */
static int zone_fixed(const char *z, int64_t *ns)
{
    *ns = 0; if (*z == '+' || *z == '-') return parse_offset(&z, ns, NULL); return !strcmp(z, "UTC");
}
#define floor_ms temporal_ms
static int zone_offset(JSContext *ctx, const char *z, TInt ns, int64_t *off)
{
    int64_t ms; if (zone_fixed(z, off)) return 0;
    if (host_of(ctx)->zone_offset(ctx, z, floor_ms(ns), &ms)) return -1;
    *off = ms * 1000000; return 0;
}
static int zone_local(JSContext *ctx, const char *z, TInt ns, TDate *d, TTime *t) { int64_t off; if (zone_offset(ctx, z, ns, &off)) return -1; ns_utc(i_add(ns, i_of(off)), d, t); return 0; }
static int check_ns(JSContext *ctx, TInt ns) { return ns_valid(ns) ? 0 : out_of_range(ctx); }
static int zone_possible(JSContext *ctx, const char *z, TInt utc, TInt *out)   /* GetPossibleEpochNanoseconds, from smallest to largest; how many, or -1 */
{
    int64_t off, o[3]; int n = 0, i; const JSTemporalHost *h = host_of(ctx);
    if (zone_fixed(z, &off)) { out[0] = i_sub(utc, i_of(off)); return check_ns(ctx, out[0]) ? -1 : 1; }
    for (i = 0; i < 3; i++) { int64_t ms = floor_ms(utc) + (i - 1) * INT64_C(86400000); if (h->zone_offset(ctx, z, ms, &off)) return -1; o[i] = off * 1000000; }
    for (i = 0; i < 3; i++) {
        TInt c = i_sub(utc, i_of(o[i])); int k = 0; while (k < n && i_cmp(out[k], c)) k++;
        if (k < n || n == 2) continue;
        if (zone_offset(ctx, z, c, &off)) return -1;
        if (off == o[i]) out[n++] = c;
    }
    if (n == 2 && i_cmp(out[0], out[1]) > 0) { TInt c = out[0]; out[0] = out[1]; out[1] = c; }
    for (i = 0; i < n; i++) if (check_ns(ctx, out[i])) return -1;
    return n;
}
static int zone_pick(JSContext *ctx, const char *z, TInt utc, int mode, TInt *p, int n, TInt *out)   /* DisambiguatePossibleEpochNanoseconds */
{
    int64_t before, after; TInt a = i_sub(utc, i_of(DAY_NS)), b = i_add(utc, i_of(DAY_NS));
    if (n < 0) return -1;
    if (n == 1) { *out = p[0]; return 0; }
    if (mode == D_REJECT) return range_error(ctx, n ? "local time happens twice in this time zone" : "local time does not exist in this time zone");
    if (n) { *out = p[mode == D_LATER ? n - 1 : 0]; return 0; }
    if (check_ns(ctx, a) || zone_offset(ctx, z, a, &before) || check_ns(ctx, b) || zone_offset(ctx, z, b, &after)) return -1;
    n = zone_possible(ctx, z, mode == D_EARLIER ? i_sub(utc, i_of(after - before)) : i_add(utc, i_of(after - before)), p); if (n < 0) return -1;
    if (!n) return out_of_range(ctx);
    *out = p[mode == D_EARLIER ? 0 : n - 1]; return 0;
}
static int zone_epoch(JSContext *ctx, const char *z, TDate d, TTime t, int mode, TInt *out)   /* GetEpochNanosecondsFor */
{
    TInt p[2], utc = utc_ns(d, t); int n = zone_possible(ctx, z, utc, p); return zone_pick(ctx, z, utc, mode, p, n, out);
}
static int zone_day_start(JSContext *ctx, const char *z, TDate d, TInt *out)   /* GetStartOfDay */
{
    TInt p[2], utc = utc_ns(d, midnight); int n = zone_possible(ctx, z, utc, p); int64_t ms;
    if (n < 0) return -1; if (n) { *out = p[0]; return 0; }
    if (check_ns(ctx, i_sub(utc, i_of(DAY_NS)))) return -1;
    n = host_of(ctx)->zone_transition(ctx, z, floor_ms(i_sub(utc, i_of(DAY_NS))), 1, &ms); if (n < 0) return -1;
    if (!n) return out_of_range(ctx);
    *out = i_mul64(i_of(ms), 1000000); return check_ns(ctx, *out);
}
/* InterpretISODateTimeOffset */
enum { B_WALL, B_EXACT, B_OPTION };
static int interpret(JSContext *ctx, TDate d, const TTime *t, int behaviour, int64_t offset, const char *z, int disambiguation, int option, int minutes, TInt *out)
{
    TInt utc, p[2]; int n;
    if (!t) return zone_day_start(ctx, z, d, out);
    if (behaviour == B_WALL || (behaviour == B_OPTION && option == O_IGNORE)) return zone_epoch(ctx, z, d, *t, disambiguation, out);
    utc = utc_ns(d, *t);
    if (behaviour == B_EXACT || option == O_USE) { *out = i_sub(utc, i_of(offset)); return check_ns(ctx, *out); }
    if (date_days(d) > MAX_DAYS || date_days(d) < -MAX_DAYS) return out_of_range(ctx);
    if ((n = zone_possible(ctx, z, utc, p)) < 0) return -1;
    for (int i = 0; i < n; i++) {
        TInt o = i_sub(utc, p[i]); if (!i_cmp(o, i_of(offset)) || (minutes && !i_cmp(i_round(o, i_of(60000000000), R_HALF_EXPAND), i_of(offset)))) { *out = p[i]; return 0; }
    }
    if (option == O_REJECT) return range_error(ctx, "offset does not match the time zone");
    return zone_pick(ctx, z, utc, disambiguation, p, n, out);
}
static int zone_named(JSContext *ctx, const char *s, char *out)
{
    const JSTemporalHost *h = host_of(ctx); int64_t ns; const char *p = s;
    if (*s == '+' || *s == '-') { if (parse_offset(&p, &ns, NULL) && !*p) { put_offset(out, ns, 0); return 0; } }
    else if ((s[0] | 32) == 'u' && (s[1] | 32) == 't' && (s[2] | 32) == 'c' && !s[3]) { strcpy(out, "UTC"); return 0; }
    else if (h && h->zone_find(ctx, s, out)) return 0;
    JS_ThrowRangeError(ctx, "invalid time zone: %s", s); return -1;
}
static int zone_from_text(JSContext *ctx, const char *s, char *out, int iso)
{
    char name[ZONE_MAX]; const char *p = s; Parsed r;
    if (parse_zone_name(&p, name) && !*p) return zone_named(ctx, name, out);
    if (iso && (parse_datetime(s, &r, P_Z) || parse_plain_time(s, &r) || parse_plain_year_month(s, &r) || parse_plain_month_day(s, &r))) {
        if (r.has_zone) return zone_named(ctx, r.zone, out);
        if (r.z) { strcpy(out, "UTC"); return 0; }
        if (r.has_offset && !r.offset_seconds) { put_offset(out, r.offset, 0); return 0; }
    }
    JS_ThrowRangeError(ctx, "invalid time zone: %s", s); return -1;
}
static const char *get_text(JSContext *ctx, JSValueConst v, const char *what)   /* strings only; TypeError for the rest */
{
    if (!JS_IsString(v)) { JS_ThrowTypeError(ctx, "%s must be a string", what); return NULL; }
    return to_text(ctx, v, what);
}
static int zone_from_value(JSContext *ctx, JSValueConst v, char *out)   /* ToTemporalTimeZoneIdentifier */
{
    Temporal *t = as(v, T_ZONED); const char *s; int r;
    if (t) { strcpy(out, t->u.zone); return 0; }
    if (!(s = get_text(ctx, v, "time zone"))) return -1;
    r = zone_from_text(ctx, s, out, 1); JS_FreeCString(ctx, s); return r;
}
static int zone_equal(JSContext *ctx, const char *a, const char *b)
{
    const JSTemporalHost *h = host_of(ctx); if (!strcmp(a, b)) return 1;
    return *a != '+' && *a != '-' && *b != '+' && *b != '-' && h && h->zone_same(ctx, a, b);
}

/* ---------- the calendar of a value ---------- */
static int cal_from_parsed(JSContext *ctx, const Parsed *r) { return r->has_cal ? cal_find(ctx, r->cal) : TCAL_ISO; }
static int cal_from_value(JSContext *ctx, JSValueConst v)   /* ToTemporalCalendarIdentifier; -1 with an exception */
{
    Temporal *t = as_any(v); const char *s; Parsed r; int c;
    if (has_calendar(t)) return t->cal;
    if (!(s = get_text(ctx, v, "calendar"))) return -1;
    if (parse_datetime(s, &r, P_Z) || parse_plain_time(s, &r) || parse_plain_year_month(s, &r) || parse_plain_month_day(s, &r)) c = cal_from_parsed(ctx, &r); else c = cal_find(ctx, s);
    JS_FreeCString(ctx, s); return c;
}
static int cal_argument(JSContext *ctx, JSValueConst v)   /* the calendar passed to a constructor */
{
    const char *s; int c; if (JS_IsUndefined(v)) return TCAL_ISO; if (!(s = get_text(ctx, v, "calendar"))) return -1; c = cal_find(ctx, s); JS_FreeCString(ctx, s); return c;
}
static int cal_of_object(JSContext *ctx, JSValueConst o)   /* GetTemporalCalendarIdentifierWithISODefault */
{
    Temporal *t = as_any(o); JSValue v; int c; if (has_calendar(t)) return t->cal;
    v = JS_GetPropertyStr(ctx, o, "calendar"); if (JS_IsException(v)) return -1; if (JS_IsUndefined(v)) return TCAL_ISO;
    c = cal_from_value(ctx, v); JS_FreeValue(ctx, v); return c;
}
static int bad_text(JSContext *ctx, const char *s, const char *what) { JS_ThrowRangeError(ctx, "cannot parse %s: %s", what, s); JS_FreeCString(ctx, s); return -1; }

/* ---------- value -> date, time... ---------- */
static int to_date(JSContext *ctx, JSValueConst v, JSValueConst options, TDate *d, int *cal)   /* ToTemporalDate */
{
    int reject; TTime h; Fields f; Parsed r; const char *s; Temporal *t;
    if (JS_IsObject(v)) {
        if ((t = as_any(v)) && (t->kind == T_DATE || t->kind == T_DATETIME || t->kind == T_ZONED)) {
            if (t->kind == T_ZONED) { if (zone_local(ctx, t->u.zone, t->ns, d, &h)) return -1; } else *d = t->date;
            *cal = t->cal; return opt_overflow(ctx, options, &reject);
        }
        return (*cal = cal_of_object(ctx, v)) < 0 || read_fields(ctx, *cal, v, F_DATE, 0, 0, &f) || opt_overflow(ctx, options, &reject) || date_from_fields(ctx, *cal, &f, reject, d) ? -1 : 0;
    }
    if (!(s = get_text(ctx, v, "date"))) return -1;
    if (!parse_datetime(s, &r, 0)) return bad_text(ctx, s, "date");
    JS_FreeCString(ctx, s); *d = r.date;
    if ((*cal = cal_from_parsed(ctx, &r)) < 0 || opt_overflow(ctx, options, &reject)) return -1;
    return date_valid(*d) ? 0 : out_of_range(ctx);
}
static int to_time(JSContext *ctx, JSValueConst v, JSValueConst options, TTime *h)   /* ToTemporalTime */
{
    int reject; TDate d; Fields f; Parsed r; const char *s; Temporal *t;
    if (JS_IsObject(v)) {
        if ((t = as_any(v)) && (t->kind == T_TIME || t->kind == T_DATETIME || t->kind == T_ZONED)) {
            if (t->kind == T_ZONED) { if (zone_local(ctx, t->u.zone, t->ns, &d, h)) return -1; } else *h = t->time;
            return opt_overflow(ctx, options, &reject);
        }
        return read_fields(ctx, TCAL_ISO, v, F_TIME, 0, 1, &f) || opt_overflow(ctx, options, &reject) || regulate_time(ctx, f.time, reject, h) ? -1 : 0;
    }
    if (!(s = get_text(ctx, v, "time"))) return -1;
    if (!parse_plain_time(s, &r)) return bad_text(ctx, s, "time");
    JS_FreeCString(ctx, s); *h = r.time; return opt_overflow(ctx, options, &reject);
}
static int to_datetime(JSContext *ctx, JSValueConst v, JSValueConst options, TDate *d, TTime *h, int *cal)   /* ToTemporalDateTime */
{
    int reject; Fields f; Parsed r; const char *s; Temporal *t; *h = midnight;
    if (JS_IsObject(v)) {
        if ((t = as_any(v)) && (t->kind == T_DATE || t->kind == T_DATETIME || t->kind == T_ZONED)) {
            if (t->kind == T_ZONED) { if (zone_local(ctx, t->u.zone, t->ns, d, h)) return -1; } else { *d = t->date; if (t->kind == T_DATETIME) *h = t->time; }
            *cal = t->cal; if (opt_overflow(ctx, options, &reject)) return -1;
        } else if ((*cal = cal_of_object(ctx, v)) < 0 || read_fields(ctx, *cal, v, F_DATE | F_TIME, 0, 0, &f) || opt_overflow(ctx, options, &reject) || date_from_fields(ctx, *cal, &f, reject, d) || regulate_time(ctx, f.time, reject, h)) return -1;
    } else {
        if (!(s = get_text(ctx, v, "date and time"))) return -1;
        if (!parse_datetime(s, &r, 0)) return bad_text(ctx, s, "date and time");
        JS_FreeCString(ctx, s); *d = r.date; *h = r.time; if ((*cal = cal_from_parsed(ctx, &r)) < 0 || opt_overflow(ctx, options, &reject)) return -1;
    }
    return datetime_valid(*d, *h) ? 0 : out_of_range(ctx);
}
static int to_yearmonth(JSContext *ctx, JSValueConst v, JSValueConst options, TDate *d, int *cal)
{
    int reject; Fields f; Parsed r; const char *s; Temporal *t;
    if (JS_IsObject(v)) {
        if ((t = as(v, T_YEARMONTH))) { *d = t->date; *cal = t->cal; return opt_overflow(ctx, options, &reject); }
        return (*cal = cal_of_object(ctx, v)) < 0 || read_fields(ctx, *cal, v, F_YEAR | F_MONTH | F_CODE, 0, 0, &f) || opt_overflow(ctx, options, &reject) || yearmonth_from_fields(ctx, *cal, &f, reject, d) ? -1 : 0;
    }
    if (!(s = get_text(ctx, v, "year and month"))) return -1;
    if (!parse_plain_year_month(s, &r)) return bad_text(ctx, s, "year and month");
    JS_FreeCString(ctx, s); if ((*cal = cal_from_parsed(ctx, &r)) < 0 || opt_overflow(ctx, options, &reject)) return -1;
    if (!yearmonth_valid(r.date)) return out_of_range(ctx);
    return fields_from_iso(ctx, *cal, r.date, K_YEARMONTH, &f) || yearmonth_from_fields(ctx, *cal, &f, 0, d) ? -1 : 0;
}
static int to_monthday(JSContext *ctx, JSValueConst v, JSValueConst options, TDate *d, int *cal)
{
    int reject; Fields f; Parsed r; const char *s; Temporal *t;
    if (JS_IsObject(v)) {
        if ((t = as(v, T_MONTHDAY))) { *d = t->date; *cal = t->cal; return opt_overflow(ctx, options, &reject); }
        return (*cal = cal_of_object(ctx, v)) < 0 || read_fields(ctx, *cal, v, F_DATE, 0, 0, &f) || opt_overflow(ctx, options, &reject) || monthday_from_fields(ctx, *cal, &f, reject, d) ? -1 : 0;
    }
    if (!(s = get_text(ctx, v, "month and day"))) return -1;
    if (!parse_plain_month_day(s, &r)) return bad_text(ctx, s, "month and day");
    JS_FreeCString(ctx, s); if ((*cal = cal_from_parsed(ctx, &r)) < 0 || opt_overflow(ctx, options, &reject)) return -1;
    if (*cal == TCAL_ISO) { *d = (TDate){ 1972, r.date.m, r.date.d }; return 0; }
    if (!date_valid(r.date)) return out_of_range(ctx);
    return fields_from_iso(ctx, *cal, r.date, K_MONTHDAY, &f) || monthday_from_fields(ctx, *cal, &f, 0, d) ? -1 : 0;
}
static int to_instant(JSContext *ctx, JSValueConst v, TInt *ns)
{
    Temporal *t = as_any(v); JSValue p; Parsed r; const char *s;
    if (t && (t->kind == T_INSTANT || t->kind == T_ZONED)) { *ns = t->ns; return 0; }
    p = JS_IsObject(v) ? JS_ToPrimitiveString(ctx, v) : JS_DupValue(ctx, v); if (JS_IsException(p)) return -1;
    s = get_text(ctx, p, "instant"); JS_FreeValue(ctx, p); if (!s) return -1;
    if (!parse_instant(s, &r)) return bad_text(ctx, s, "instant");
    JS_FreeCString(ctx, s); *ns = i_sub(utc_ns(r.date, r.time), i_of(r.z ? 0 : r.offset)); return check_ns(ctx, *ns);
}
static int zoned_options(JSContext *ctx, JSValueConst o, int def, int *disambiguation, int *offset, int *reject)
{
    return opt_object(ctx, o) || opt_disambiguation(ctx, o, disambiguation) || opt_offset(ctx, o, def, offset) || opt_enum(ctx, o, "overflow", "constrain|reject", 0, reject) ? -1 : 0;
}
static int to_zoned(JSContext *ctx, JSValueConst v, JSValueConst options, Temporal *out)   /* ToTemporalZonedDateTime */
{
    int dis, off, reject, cal; Fields f; Parsed r; const char *s; Temporal *t; TDate d; TTime h; char zone[ZONE_MAX]; TInt ns;
    if (JS_IsObject(v)) {
        if ((t = as(v, T_ZONED))) { *out = *t; return zoned_options(ctx, options, O_REJECT, &dis, &off, &reject); }
        if ((cal = cal_of_object(ctx, v)) < 0 || read_fields(ctx, cal, v, F_DATE | F_TIME | F_OFFSET | F_ZONE, F_ZONE, 0, &f) || zoned_options(ctx, options, O_REJECT, &dis, &off, &reject)
            || date_from_fields(ctx, cal, &f, reject, &d) || regulate_time(ctx, f.time, reject, &h) || interpret(ctx, d, &h, f.has & F_OFFSET ? B_OPTION : B_WALL, f.offset, f.zone, dis, off, 0, &ns)) return -1;
        strcpy(zone, f.zone);
    } else {
        if (!(s = get_text(ctx, v, "zoned date and time"))) return -1;
        if (!parse_datetime(s, &r, P_ZONED | P_Z)) return bad_text(ctx, s, "zoned date and time");
        JS_FreeCString(ctx, s);
        if (zone_named(ctx, r.zone, zone) || (cal = cal_from_parsed(ctx, &r)) < 0 || zoned_options(ctx, options, O_REJECT, &dis, &off, &reject)
            || interpret(ctx, r.date, r.has_time ? &r.time : NULL, r.z ? B_EXACT : r.has_offset ? B_OPTION : B_WALL, r.offset, zone, dis, off, !r.offset_seconds, &ns)) return -1;
    }
    memset(out, 0, sizeof *out); out->kind = T_ZONED; out->cal = (uint8_t)cal; out->ns = ns; strcpy(out->u.zone, zone); return 0;
}

/* ---------- durations ---------- */
static const char *const dur_names[] = { "years", "months", "weeks", "days", "hours", "minutes", "seconds", "milliseconds", "microseconds", "nanoseconds" };
static TInt dur_time(const double *d, int from)   /* from a unit on, in ns */
{
    TInt t = i_of(0); for (int i = from; i < 10; i++) t = i_add(t, i_mul64(i_of_double(d[i]), unit_ns[i])); return t;
}
static TInt dur_max(void) { return i_mul64(i_of(INT64_C(9007199254740992)), 1000000000); }   /* exclusive */
static int dur_sign(const double *d) { for (int i = 0; i < 10; i++) if (d[i]) return d[i] < 0 ? -1 : 1; return 0; }
static int dur_valid(const double *d)
{
    int s = dur_sign(d), i;
    for (i = 0; i < 10; i++) if (!isfinite(d[i]) || d[i] * s < 0 || (i < 3 ? fabs(d[i]) >= 4294967296.0 : fabs(d[i]) * (double)unit_ns[i] > 1e25)) return 0;
    return i_cmp(i_abs(dur_time(d, U_DAY)), dur_max()) < 0;
}
static int dur_invalid(JSContext *ctx) { return range_error(ctx, "invalid duration"); }
static JSValue make_duration(JSContext *ctx, JSValueConst target, const double *d)
{
    Temporal t = { .kind = T_DURATION }; if (!dur_valid(d)) { dur_invalid(ctx); return JS_EXCEPTION; }
    for (int i = 0; i < 10; i++) t.u.dur[i] = d[i] + 0.0;
    return wrap(ctx, target, &t);
}
static int dur_largest(const double *d) { int i = 0; while (i < 9 && !d[i]) i++; return i; }
static Internal dur_internal(const double *d) { Internal r = { { d[0], d[1], d[2], d[3] }, dur_time(d, U_HOUR) }; return r; }
static Internal dur_internal_24(const double *d) { Internal r = { { d[0], d[1], d[2], 0 }, dur_time(d, U_DAY) }; return r; }
static int internal_sign(const Internal *r) { for (int i = 0; i < 4; i++) if (r->d[i]) return r->d[i] < 0 ? -1 : 1; return i_sign(r->time); }
static int check_time(JSContext *ctx, TInt t) { return i_cmp(i_abs(t), dur_max()) < 0 ? 0 : dur_invalid(ctx); }
static void dur_from_internal(const Internal *r, int largest, double *d)   /* TemporalDurationFromInternal; validity is up to the creator */
{
    TInt a = i_abs(r->time), q; int s = i_sign(r->time), i; memset(d, 0, 10 * sizeof *d); memcpy(d, r->d, sizeof r->d);
    for (i = largest <= U_DAY ? U_DAY : largest; i < 10; i++) { q = i_div(a, i_of(unit_ns[i]), &a); d[i] += s * i_double(q); }
}
static JSValue internal_duration(JSContext *ctx, const Internal *r, int largest, int negate)
{
    double d[10]; dur_from_internal(r, largest, d); if (negate) for (int i = 0; i < 10; i++) d[i] = -d[i]; return make_duration(ctx, JS_UNDEFINED, d);
}
static int read_duration(JSContext *ctx, JSValueConst o, double *d)   /* ToTemporalPartialDurationRecord over d */
{
    static const uint8_t order[] = { 3, 4, 8, 7, 5, 1, 9, 6, 2, 0 }; int any = 0;
    if (!JS_IsObject(o)) return type_error(ctx, "duration must be an object");
    for (int i = 0; i < 10; i++) {
        double x; JSValue v = JS_GetPropertyStr(ctx, o, dur_names[order[i]]); int r; if (JS_IsException(v)) return -1; if (JS_IsUndefined(v)) continue;
        any = 1; r = JS_ToFloat64(ctx, &x, v); JS_FreeValue(ctx, v); if (r) return -1;
        if (!isfinite(x) || x != trunc(x)) { JS_ThrowRangeError(ctx, "%s must be an integer", dur_names[order[i]]); return -1; }
        d[order[i]] = x + 0.0;
    }
    return any ? 0 : type_error(ctx, "duration has none of the expected properties");
}
static int to_duration(JSContext *ctx, JSValueConst v, double *d)
{
    Temporal *t = as(v, T_DURATION); const char *s; int ok; memset(d, 0, 10 * sizeof *d);
    if (t) { memcpy(d, t->u.dur, sizeof t->u.dur); return 0; }
    if (JS_IsObject(v)) return read_duration(ctx, v, d) ? -1 : dur_valid(d) ? 0 : dur_invalid(ctx);
    if (!(s = get_text(ctx, v, "duration"))) return -1;
    ok = parse_duration(s, d) && dur_valid(d); if (!ok) return bad_text(ctx, s, "duration");
    JS_FreeCString(ctx, s); return 0;
}

/* ---------- differences and rounding relative to a date ---------- */
typedef struct { TDate d; TTime t; const char *zone; int cal; } Origin;   /* zone NULL: no time zone */
static int origin_epoch(JSContext *ctx, const Origin *o, TDate d, TInt *ns) { if (o->zone) return zone_epoch(ctx, o->zone, d, o->t, D_COMPATIBLE, ns); *ns = utc_ns(d, o->t); return 0; }
static int day_shift(JSContext *ctx, TDate d, int64_t n, TDate *out) { return day_to_iso(ctx, date_days(d) + n, out); }

static int window_side(JSContext *ctx, const Origin *o, const double *d, int zero, TInt origin, TInt *ns)
{
    TDate t; if (zero) { *ns = origin; return 0; } return cal_add(ctx, o->cal, o->d, d, 0, &t) || origin_epoch(ctx, o, t, ns) ? -1 : 0;
}
/* NudgeToCalendarUnit; total: num / den, without loss */
static int nudge_calendar(JSContext *ctx, int sign, Internal *r, TInt origin, TInt dest, const Origin *o, int64_t inc, int unit, int mode, TInt *nudged, int *expand, double *total)
{
    double a[4] = { 0 }, b[4], w; int64_t r1, r2, v; int shift, up, i; TInt s, e, num, den;
    for (i = 0; i < unit; i++) a[i] = r->d[i];
    w = r->d[unit];
    if (unit == U_WEEK) { TDate x, y; double u[4]; if (cal_add(ctx, o->cal, o->d, a, 0, &x) || day_shift(ctx, x, (int64_t)r->d[3], &y) || cal_until(ctx, o->cal, x, y, U_WEEK, u)) return -1; w += u[2]; }
    v = (int64_t)w / inc * inc; *expand = 0;
    for (shift = 0; ; shift++) {
        r1 = v + shift * inc * sign; r2 = r1 + inc * sign; memcpy(b, a, sizeof b); a[unit] = (double)r1; b[unit] = (double)r2;
        for (i = 0, up = 1; i <= unit; i++) if (a[i]) up = 0;
        if (window_side(ctx, o, a, up, origin, &s) || window_side(ctx, o, b, 0, origin, &e)) return -1;
        if (shift || (sign > 0 ? i_cmp(s, dest) <= 0 && i_cmp(dest, e) <= 0 : i_cmp(e, dest) <= 0 && i_cmp(dest, s) <= 0)) break;
    }
    *expand = shift; num = i_abs(i_sub(dest, s)); den = i_abs(i_sub(e, s)); if (!i_sign(den)) return out_of_range(ctx);
    if (total) *total = i_ratio(i_add(i_mul64(den, r1), i_mul64(num, sign * inc)), den);
    up = !i_sign(num) ? 0 : i_cmp(num, den) >= 0 ? 1 : round_away(mode, sign < 0, i_cmp(i_add(num, num), den), (int)(r1 / inc & 1));
    if (up) *expand = 1;
    memcpy(r->d, up ? b : a, sizeof r->d); r->time = i_of(0); *nudged = up ? e : s; return 0;
}
static int nudge_zoned(JSContext *ctx, int sign, Internal *r, const Origin *o, int64_t inc, int unit, int mode, TInt *nudged, int *expand)
{
    TDate a, b; TInt s, e, span, t, beyond, step = i_mul64(i_of(unit_ns[unit]), inc);
    if (cal_add(ctx, o->cal, o->d, r->d, 0, &a) || day_shift(ctx, a, sign, &b) || origin_epoch(ctx, o, a, &s) || origin_epoch(ctx, o, b, &e)) return -1;
    span = i_sub(e, s); t = i_round(r->time, step, mode); beyond = i_sub(t, span); *expand = i_sign(beyond) != -sign;
    if (*expand) { t = i_round(beyond, step, mode); *nudged = i_add(t, e); r->d[3] += sign; } else *nudged = i_add(t, s);
    r->time = t; return 0;
}
static void nudge_time(Internal *r, TInt dest, int largest, int64_t inc, int unit, int mode, TInt *nudged, int *expand)
{
    TInt day = i_of(DAY_NS), t = i_add(r->time, i_mul64(day, (int64_t)r->d[3])), n = i_round(t, i_mul64(i_of(unit_ns[unit]), inc), mode), rest, w = i_div(t, day, NULL), x = i_div(n, day, &rest);
    int delta = i_sign(i_sub(x, w)); *expand = delta && delta == i_sign(t); *nudged = i_add(dest, i_sub(n, t));
    if (largest <= U_DAY) { r->d[3] = i_double(x); r->time = rest; } else { r->d[3] = 0; r->time = n; }
}
static int round_relative(JSContext *ctx, Internal *r, TInt origin, TInt dest, const Origin *o, const Settings *st)   /* RoundRelativeDuration */
{
    int sign = internal_sign(r) < 0 ? -1 : 1, expand, u; TInt nudged, e;
    if (st->smallest < U_DAY || (o->zone && st->smallest == U_DAY)) { if (nudge_calendar(ctx, sign, r, origin, dest, o, st->inc, st->smallest, st->mode, &nudged, &expand, NULL)) return -1; }
    else if (o->zone) { if (nudge_zoned(ctx, sign, r, o, st->inc, st->smallest, st->mode, &nudged, &expand)) return -1; }
    else nudge_time(r, dest, st->largest, st->inc, st->smallest, st->mode, &nudged, &expand);
    if (!expand || st->smallest == U_WEEK) return 0;
    for (u = larger(st->smallest, U_DAY) - 1; u >= st->largest; u--) {   /* BubbleRelativeDuration */
        double b[4] = { 0 }; if (u == U_WEEK && st->largest != U_WEEK) continue;
        for (int i = 0; i <= u; i++) b[i] = r->d[i];
        b[u] += sign; if (window_side(ctx, o, b, 0, origin, &e)) return -1;
        if (i_sign(i_sub(nudged, e)) == -sign) break;
        memcpy(r->d, b, sizeof b); r->time = i_of(0);
    }
    return 0;
}
static int total_relative(JSContext *ctx, Internal *r, TInt origin, TInt dest, const Origin *o, int unit, double *total)
{
    int expand; TInt n; if (unit < U_DAY || (o->zone && unit == U_DAY)) return nudge_calendar(ctx, internal_sign(r) < 0 ? -1 : 1, r, origin, dest, o, 1, unit, R_TRUNC, &n, &expand, total);
    *total = i_ratio(i_add(r->time, i_mul64(i_of(DAY_NS), (int64_t)r->d[3])), i_of(unit_ns[unit])); return 0;
}
static int difference_datetime(JSContext *ctx, const Origin *o, TDate d, TTime t, int largest, Internal *r)   /* DifferenceISODateTime */
{
    int64_t n = time_ns(t) - time_ns(o->t); int s = n < 0 ? -1 : n > 0;
    if (s && s == date_cmp(o->d, d)) { d = days_date(date_days(d) + s); n -= s * DAY_NS; }
    r->time = i_of(n); if (cal_until(ctx, o->cal, o->d, d, larger(U_DAY, largest), r->d)) return -1;
    if (largest > U_DAY) { r->time = i_add(r->time, i_mul64(i_of(DAY_NS), (int64_t)r->d[3])); r->d[3] = 0; }
    return 0;
}
static int difference_datetime_run(JSContext *ctx, const Origin *o, TDate d, TTime t, const Settings *st, int unit, Internal *r, double *total)   /* ...WithRounding, or ...WithTotal */
{
    memset(r, 0, sizeof *r); if (total) *total = 0;
    if (!date_cmp(o->d, d) && !time_cmp(o->t, t)) return 0;
    if (!datetime_valid(o->d, o->t) || !datetime_valid(d, t)) return out_of_range(ctx);
    if (difference_datetime(ctx, o, d, t, total ? unit : st->largest, r)) return -1;
    if (total) return total_relative(ctx, r, utc_ns(o->d, o->t), utc_ns(d, t), o, unit, total);
    return st->smallest == U_NS && st->inc == 1 ? 0 : round_relative(ctx, r, utc_ns(o->d, o->t), utc_ns(d, t), o, st);
}
static int difference_zoned(JSContext *ctx, Origin *o, TInt a, TInt b, int largest, Internal *r)   /* DifferenceZonedDateTime; fills in the date of o */
{
    TDate d, m = { 0 }; TTime t; int sign = i_cmp(b, a), k = 0, max = sign > 0 ? 2 : 1; int64_t n; TInt x;
    memset(r, 0, sizeof *r); if (zone_local(ctx, o->zone, a, &o->d, &o->t)) return -1; if (!sign) return 0;
    if (zone_local(ctx, o->zone, b, &d, &t)) return -1;
    r->time = i_sub(b, a); if (!date_cmp(o->d, d)) return 0;
    n = time_ns(t) - time_ns(o->t); if ((n < 0 ? -1 : n > 0) == -sign) k++;
    for (; k <= max; k++) {
        if (day_shift(ctx, d, -k * sign, &m) || origin_epoch(ctx, o, m, &x)) return -1;
        r->time = i_sub(b, x); if (i_sign(r->time) != -sign) break;
    }
    return cal_until(ctx, o->cal, o->d, m, larger(largest, U_DAY), r->d);
}
static int difference_zoned_run(JSContext *ctx, const char *zone, int cal, TInt a, TInt b, const Settings *st, int unit, Internal *r, double *total)
{
    Origin o = { .zone = zone, .cal = cal }; memset(r, 0, sizeof *r);
    if ((total ? unit : st->largest) > U_DAY) {
        r->time = i_sub(b, a); if (total) *total = i_ratio(r->time, i_of(unit_ns[unit])); else r->time = i_round(r->time, i_mul64(i_of(unit_ns[st->smallest]), st->inc), st->mode);
        return 0;
    }
    if (difference_zoned(ctx, &o, a, b, total ? unit : st->largest, r)) return -1;
    if (total) return total_relative(ctx, r, a, b, &o, unit, total);
    return st->smallest == U_NS && st->inc == 1 ? 0 : round_relative(ctx, r, a, b, &o, st);
}
static int add_zoned(JSContext *ctx, const char *zone, int cal, TInt ns, const Internal *r, int reject, TInt *out)   /* AddZonedDateTime */
{
    if (r->d[0] || r->d[1] || r->d[2] || r->d[3]) {
        TDate d; TTime t; if (zone_local(ctx, zone, ns, &d, &t) || cal_add(ctx, cal, d, r->d, reject, &d)) return -1;
        if (!datetime_valid(d, t)) return out_of_range(ctx);
        if (zone_epoch(ctx, zone, d, t, D_COMPATIBLE, &ns)) return -1;
    }
    *out = i_add(ns, r->time); return check_ns(ctx, *out);
}
static void add_time(TTime t, TInt n, TTime *out, int64_t *days) { TInt r, q = i_floor(i_add(n, i_of(time_ns(t))), i_of(DAY_NS), &r); *out = ns_time((int64_t)r.lo); *days = (int64_t)q.lo; }
static int round_datetime(TDate *d, TTime *t, int64_t inc, int unit, int mode)   /* RoundISODateTime */
{
    TInt n = i_round(i_of(time_ns(*t)), i_mul64(i_of(unit_ns[unit]), inc), mode); int64_t days; add_time(midnight, n, t, &days); *d = days_date(date_days(*d) + days); return datetime_valid(*d, *t);
}

/* relativeTo: 0 not given, 1 a date (out->date, out->cal), 2 a date with a zone */
static int opt_relative(JSContext *ctx, JSValueConst o, Temporal *out)
{
    JSValue v; Temporal *t; Fields f; Parsed r; const char *s; char zone[ZONE_MAX] = ""; TDate d; TTime h = { 0 }; int cal, has_time = 1, behaviour = B_OPTION, minutes = 0, ret = -1; int64_t offset = 0;
    if (JS_IsUndefined(o)) return 0;
    v = JS_GetPropertyStr(ctx, o, "relativeTo"); if (JS_IsException(v)) return -1; if (JS_IsUndefined(v)) return 0;
    memset(out, 0, sizeof *out);
    if (JS_IsObject(v)) {
        if ((t = as_any(v)) && (t->kind == T_ZONED || t->kind == T_DATE || t->kind == T_DATETIME)) { *out = *t; ret = t->kind == T_ZONED ? 2 : 1; goto done; }
        if ((cal = cal_of_object(ctx, v)) < 0 || read_fields(ctx, cal, v, F_DATE | F_TIME | F_OFFSET | F_ZONE, 0, 0, &f) || date_from_fields(ctx, cal, &f, 0, &d) || regulate_time(ctx, f.time, 0, &h)) goto done;
        if (f.has & F_ZONE) strcpy(zone, f.zone);
        if (f.has & F_OFFSET) offset = f.offset; else behaviour = B_WALL;
    } else {
        if (!(s = get_text(ctx, v, "relativeTo"))) goto done;
        if (!parse_datetime(s, &r, P_Z) || (r.z && !r.has_zone)) { bad_text(ctx, s, "relativeTo"); goto done; }
        JS_FreeCString(ctx, s);
        if (r.has_zone) { if (zone_named(ctx, r.zone, zone)) goto done; if (r.z) behaviour = B_EXACT; else if (!r.has_offset) behaviour = B_WALL; minutes = !r.offset_seconds; }
        if ((cal = cal_from_parsed(ctx, &r)) < 0) goto done;
        d = r.date; h = r.time; offset = r.offset; has_time = r.has_time;
    }
    out->cal = (uint8_t)cal; out->date = d;
    if (!*zone) { ret = date_valid(d) ? 1 : out_of_range(ctx); goto done; }
    if (interpret(ctx, d, has_time ? &h : NULL, behaviour, offset, zone, D_COMPATIBLE, O_REJECT, minutes, &out->ns)) goto done;
    strcpy(out->u.zone, zone); ret = 2;
done:
    JS_FreeValue(ctx, v); return ret;
}

/* Temporal (ECMA-262, a stage 4 proposal). See quicktemporal.h. */
#include "quicktemporal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "quicktemporal_math.h"
#include "quicktemporal_text.h"
#include "quicktemporal_calendar.h"
#include "quicktemporal_core.h"

#define ARGS JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv
#define ARG(i) ((i) < argc ? argv[i] : JS_UNDEFINED)
#define THIS(k) Temporal *t = get(ctx, this_val, k); if (!t) return JS_EXCEPTION
#define TRY(e) do { if (e) return JS_EXCEPTION; } while (0)
#define countof(a) (int)(sizeof(a) / sizeof *(a))

static JSValue js_valueof(ARGS) { JS_ThrowTypeError(ctx, "Temporal objects cannot be converted to a primitive; use compare() or equals()"); return JS_EXCEPTION; }
static JSValue show_calendar(JSContext *ctx, const char *text, int cal, int show)
{
    char b[256]; if (show == SHOW_NEVER || (show == SHOW_AUTO && cal == TCAL_ISO)) return JS_NewString(ctx, text);
    snprintf(b, sizeof b, "%s[%su-ca=%s]", text, show == SHOW_CRITICAL ? "!" : "", cal_names[cal]); return JS_NewString(ctx, b);
}
static JSValue zoned_string(JSContext *ctx, const Temporal *t, int precision, int64_t step, int mode, int calendar, int zone, int offset)
{
    TInt ns = i_round_positive(t->ns, i_of(step), mode); TDate d; TTime h; int64_t off; char b[200], *p = b;
    TRY(zone_offset(ctx, t->u.zone, ns, &off)); ns_utc(i_add(ns, i_of(off)), &d, &h); p = put_date(p, d); *p++ = 'T'; p = put_time(p, h, precision);
    if (!offset) p = put_offset(p, off, 0);
    if (zone != 1) p += sprintf(p, "[%s%s]", zone == 2 ? "!" : "", t->u.zone);
    *p = 0; return show_calendar(ctx, b, t->cal, calendar);
}
static JSValue instant_string(JSContext *ctx, TInt ns, const char *zone, int precision)
{
    TDate d; TTime h; int64_t off = 0; char b[100], *p = b; if (zone) TRY(zone_offset(ctx, zone, ns, &off));
    ns_utc(i_add(ns, i_of(off)), &d, &h); p = put_date(p, d); *p++ = 'T'; p = put_time(p, h, precision); if (zone) p = put_offset(p, off, 0); else *p++ = 'Z';
    *p = 0; return JS_NewString(ctx, b);
}
static JSValue duration_string(JSContext *ctx, const double *d, int precision)   /* TemporalDurationToString */
{
    char b[256], *p = b; int s = dur_sign(d), i; TInt rest, sec = i_div(i_abs(dur_time(d, U_SECOND)), i_of(1000000000), &rest);
    if (s < 0) *p++ = '-';
    *p++ = 'P'; for (i = 0; i < 4; i++) if (d[i]) p += sprintf(p, "%.0f%c", fabs(d[i]), "YMWD"[i]);
    if (d[4] || d[5] || i_sign(sec) || i_sign(rest) || precision != P_AUTO || dur_largest(d) >= U_SECOND) {
        *p++ = 'T'; for (i = 4; i < 6; i++) if (d[i]) p += sprintf(p, "%.0f%c", fabs(d[i]), "HM"[i - 4]);
        if (i_sign(sec) || i_sign(rest) || precision != P_AUTO || dur_largest(d) >= U_SECOND) { p += sprintf(p, "%.0f", i_double(sec)); p = put_fraction(p, (int)rest.lo, precision); *p++ = 'S'; }
    }
    *p = 0; return JS_NewString(ctx, b);
}
static JSValue plain_string(JSContext *ctx, const Temporal *t, int precision, int calendar)
{
    char b[100], *p = b; int full = t->cal != TCAL_ISO || calendar == SHOW_ALWAYS || calendar == SHOW_CRITICAL;
    switch (t->kind) {
    case T_TIME: *put_time(p, t->time, precision) = 0; return JS_NewString(ctx, b);
    case T_DATE: p = put_date(p, t->date); break;
    case T_DATETIME: p = put_date(p, t->date); *p++ = 'T'; p = put_time(p, t->time, precision); break;
    case T_YEARMONTH: if (full) p = put_date(p, t->date); else { p = put_year(p, t->date.y); p += sprintf(p, "-%02d", t->date.m); } break;
    case T_MONTHDAY: if (full) p = put_date(p, t->date); else p += sprintf(p, "%02d-%02d", t->date.m, t->date.d); break;
    }
    *p = 0; return show_calendar(ctx, b, t->cal, calendar);
}
static JSValue js_tojson(ARGS, int kind)
{
    THIS(kind);
    if (kind == T_DURATION) return duration_string(ctx, t->u.dur, P_AUTO);
    if (kind == T_INSTANT) return instant_string(ctx, t->ns, NULL, P_AUTO);
    if (kind == T_ZONED) return zoned_string(ctx, t, P_AUTO, 1, R_TRUNC, SHOW_AUTO, 0, 0);
    return plain_string(ctx, t, P_AUTO, SHOW_AUTO);
}
static JSValue js_tolocale(ARGS, int kind)
{
    const JSTemporalHost *h = host_of(ctx); THIS(kind); (void)t;
    return h && h->locale_string ? h->locale_string(ctx, this_val, argc, argv) : js_tojson(ctx, this_val, argc, argv, kind);
}
static JSValue js_tostring(ARGS, int kind)
{
    THIS(kind); JSValueConst o = ARG(0); int cal = SHOW_AUTO, digits = P_AUTO, offset = 0, mode, unit, name = 0, precision; int64_t step, days; char zone[ZONE_MAX]; JSValue v;
    TRY(opt_object(ctx, o));
    if (kind == T_DATE || kind == T_YEARMONTH || kind == T_MONTHDAY) { TRY(opt_calendar_name(ctx, o, &cal)); return plain_string(ctx, t, P_AUTO, cal); }
    if (kind == T_DATETIME || kind == T_ZONED) TRY(opt_calendar_name(ctx, o, &cal));
    TRY(opt_digits(ctx, o, &digits)); if (kind == T_ZONED) TRY(opt_enum(ctx, o, "offset", "auto|never", 0, &offset));
    TRY(opt_mode(ctx, o, R_TRUNC, &mode)); TRY(opt_unit(ctx, o, "smallestUnit", &unit)); if (kind == T_ZONED) TRY(opt_enum(ctx, o, "timeZoneName", "auto|never|critical", 0, &name));
    v = kind == T_INSTANT && JS_IsObject(o) ? JS_GetPropertyStr(ctx, o, "timeZone") : JS_UNDEFINED; if (JS_IsException(v)) return v;
    if (seconds_precision(ctx, unit, digits, &precision, &step)) { JS_FreeValue(ctx, v); return JS_EXCEPTION; }
    if (kind == T_ZONED) return zoned_string(ctx, t, precision, step, mode, cal, name, offset);
    if (kind == T_INSTANT) {
        TInt ns; int has = !JS_IsUndefined(v), r = has ? zone_from_value(ctx, v, zone) : 0; JS_FreeValue(ctx, v); TRY(r);
        ns = i_round_positive(t->ns, i_of(step), mode); TRY(check_ns(ctx, ns)); return instant_string(ctx, ns, has ? zone : NULL, precision);
    }
    if (kind == T_DURATION) {
        double d[10]; Internal r;
        if (precision == P_MINUTE) { range_error(ctx, "invalid smallestUnit"); return JS_EXCEPTION; }
        if (step == 1) return duration_string(ctx, t->u.dur, precision);
        r = dur_internal(t->u.dur); r.time = i_round(r.time, i_of(step), mode); TRY(check_time(ctx, r.time)); dur_from_internal(&r, larger(dur_largest(t->u.dur), U_SECOND), d);
        if (!dur_valid(d)) { dur_invalid(ctx); return JS_EXCEPTION; } return duration_string(ctx, d, precision);
    }
    { Temporal x = *t; add_time(midnight, i_round(i_of(time_ns(t->time)), i_of(step), mode), &x.time, &days);
      if (kind == T_DATETIME) { x.date = days_date(date_days(x.date) + days); if (!datetime_valid(x.date, x.time)) { out_of_range(ctx); return JS_EXCEPTION; } }
      return plain_string(ctx, &x, precision, cal); }
}

/* ---------- properties ---------- */
enum { G_CAL, G_ERA, G_ERA_YEAR, G_YEAR, G_MONTH, G_CODE, G_DAY, G_DOW, G_DOY, G_WEEK, G_WEEK_YEAR, G_DIW, G_DIM, G_DIY, G_MIY, G_LEAP,
    G_HOUR, G_MINUTE, G_SECOND, G_MS, G_US, G_NS, G_EPOCH_MS, G_EPOCH_NS, G_OFFSET, G_OFFSET_NS, G_ZONE, G_HOURS };
#define G(k, id) ((k) << 8 | (id))
static JSValue js_get(JSContext *ctx, JSValueConst this_val, int magic)
{
    int id = magic & 255; THIS(magic >> 8); TDate d = t->date; TTime h = t->time; TCal c; int64_t y; char b[40]; TInt a, e;
    switch (id) {
    case G_CAL: return JS_NewString(ctx, cal_names[t->cal]);
    case G_ZONE: return JS_NewString(ctx, t->u.zone);
    case G_EPOCH_MS: return JS_NewInt64(ctx, floor_ms(t->ns));
    case G_EPOCH_NS: return JS_NewBigInt128(ctx, t->ns.hi, t->ns.lo);
    }
    if (t->kind == T_ZONED) {
        if (id == G_OFFSET || id == G_OFFSET_NS) { TRY(zone_offset(ctx, t->u.zone, t->ns, &y)); if (id == G_OFFSET_NS) return JS_NewInt64(ctx, y); *put_offset(b, y, 1) = 0; return JS_NewString(ctx, b); }
        TRY(zone_local(ctx, t->u.zone, t->ns, &d, &h));
        if (id == G_HOURS) { TRY(zone_day_start(ctx, t->u.zone, d, &a)); TRY(day_shift(ctx, d, 1, &d)); TRY(zone_day_start(ctx, t->u.zone, d, &e)); return JS_NewFloat64(ctx, i_ratio(i_sub(e, a), i_of(unit_ns[U_HOUR]))); }
    }
    switch (id) {
    case G_HOUR: return JS_NewInt32(ctx, h.h); case G_MINUTE: return JS_NewInt32(ctx, h.mi); case G_SECOND: return JS_NewInt32(ctx, h.s);
    case G_MS: return JS_NewInt32(ctx, h.ms); case G_US: return JS_NewInt32(ctx, h.us); case G_NS: return JS_NewInt32(ctx, h.ns);
    case G_DOW: return JS_NewInt32(ctx, day_of_week(date_days(d)));
    case G_DIW: return JS_NewInt32(ctx, 7);
    case G_WEEK: case G_WEEK_YEAR: { int w; if (t->cal != TCAL_ISO) return JS_UNDEFINED; w = week_of_year(d, &y); return id == G_WEEK ? JS_NewInt32(ctx, w) : JS_NewInt64(ctx, y); }
    }
    TRY(cal_from_iso(ctx, t->cal, d, &c));
    switch (id) {
    case G_ERA: return c.era ? JS_NewString(ctx, c.era) : JS_UNDEFINED;
    case G_ERA_YEAR: return c.era ? JS_NewInt64(ctx, c.era_year) : JS_UNDEFINED;
    case G_YEAR: return JS_NewInt64(ctx, c.year);
    case G_MONTH: return JS_NewInt32(ctx, c.month);
    case G_CODE: sprintf(b, "M%02d%s", c.code, c.leap ? "L" : ""); return JS_NewString(ctx, b);
    case G_DAY: return JS_NewInt32(ctx, c.day);
    case G_DOY: return JS_NewInt32(ctx, c.doy);
    case G_DIM: return JS_NewInt32(ctx, c.dim);
    case G_DIY: return JS_NewInt32(ctx, c.diy);
    case G_MIY: return JS_NewInt32(ctx, c.miy);
    default: return JS_NewBool(ctx, c.in_leap);
    }
}
static JSValue js_duration_get(JSContext *ctx, JSValueConst this_val, int id)
{
    THIS(T_DURATION); if (id < 10) return JS_NewFloat64(ctx, t->u.dur[id]); return id == 10 ? JS_NewInt32(ctx, dur_sign(t->u.dur)) : JS_NewBool(ctx, !dur_sign(t->u.dur));
}

/* ---------- constructors ---------- */
static int integers(JSContext *ctx, int argc, JSValueConst *argv, int from, int n, int required, double *out)
{
    for (int i = 0; i < n; i++) { out[i] = 0; if (from + i >= argc || JS_IsUndefined(argv[from + i])) { if (i < required) return range_error(ctx, "missing argument"); } else if (to_integer(ctx, argv[from + i], "argument", &out[i])) return -1; }
    return 0;
}
static int valid_date(JSContext *ctx, double y, double m, double d, TDate *out)
{
    *out = (TDate){ (int64_t)clamp(y, 1e6), (int)clamp(m, 100), (int)clamp(d, 100) }; return date_regulate(out, 1) ? range_error(ctx, "date does not exist") : 0;
}
static JSValue ctor_duration(ARGS)
{
    double d[10] = { 0 };
    for (int i = 0; i < 10 && i < argc; i++) { if (JS_IsUndefined(argv[i])) continue; if (JS_ToFloat64(ctx, &d[i], argv[i])) return JS_EXCEPTION; if (!isfinite(d[i]) || d[i] != trunc(d[i])) { JS_ThrowRangeError(ctx, "%s must be an integer", dur_names[i]); return JS_EXCEPTION; } }
    return make_duration(ctx, this_val, d);
}
static int to_epoch_ns(JSContext *ctx, JSValueConst v, TInt *ns) { int r = JS_ToBigInt128(ctx, &ns->hi, &ns->lo, v); if (r > 0) return out_of_range(ctx); return r < 0 ? -1 : i_cmp(i_abs(*ns), max_ns()) > 0 || ns->hi == INT64_MIN ? out_of_range(ctx) : 0; }
static JSValue ctor_instant(ARGS) { TInt ns; TRY(to_epoch_ns(ctx, ARG(0), &ns)); return make_instant(ctx, this_val, ns); }
static JSValue ctor_date(ARGS)
{
    double v[3]; int cal; TDate d; TRY(integers(ctx, argc, argv, 0, 3, 3, v)); TRY((cal = cal_argument(ctx, ARG(3))) < 0); TRY(valid_date(ctx, v[0], v[1], v[2], &d)); return make_date(ctx, this_val, d, cal);
}
static JSValue ctor_time(ARGS) { double v[6]; TTime h; TRY(integers(ctx, argc, argv, 0, 6, 0, v)); TRY(regulate_time(ctx, v, 1, &h)); return make_time(ctx, this_val, h); }
static JSValue ctor_datetime(ARGS)
{
    double v[9]; int cal; TDate d; TTime h; TRY(integers(ctx, argc, argv, 0, 9, 3, v)); TRY((cal = cal_argument(ctx, ARG(9))) < 0); TRY(valid_date(ctx, v[0], v[1], v[2], &d)); TRY(regulate_time(ctx, v + 3, 1, &h));
    return make_datetime(ctx, this_val, d, h, cal);
}
static JSValue ctor_yearmonth(ARGS)
{
    double v[2], r = 1; int cal; TDate d; TRY(integers(ctx, argc, argv, 0, 2, 2, v)); TRY((cal = cal_argument(ctx, ARG(2))) < 0); if (!JS_IsUndefined(ARG(3))) TRY(to_integer(ctx, argv[3], "day", &r));
    TRY(valid_date(ctx, v[0], v[1], r, &d)); return make_yearmonth(ctx, this_val, d, cal);
}
static JSValue ctor_monthday(ARGS)
{
    double v[2], r = 1972; int cal; TDate d; TRY(integers(ctx, argc, argv, 0, 2, 2, v)); TRY((cal = cal_argument(ctx, ARG(2))) < 0); if (!JS_IsUndefined(ARG(3))) TRY(to_integer(ctx, argv[3], "year", &r));
    TRY(valid_date(ctx, r, v[0], v[1], &d)); return make_monthday(ctx, this_val, d, cal);
}
static JSValue ctor_zoned(ARGS)
{
    TInt ns; const char *s; char zone[ZONE_MAX]; int r, cal; TRY(to_epoch_ns(ctx, ARG(0), &ns)); if (!(s = get_text(ctx, ARG(1), "time zone"))) return JS_EXCEPTION;
    r = zone_from_text(ctx, s, zone, 0); JS_FreeCString(ctx, s); TRY(r); TRY((cal = cal_argument(ctx, ARG(2))) < 0); return make_zoned(ctx, this_val, ns, zone, cal);
}

/* ---------- from and compare ---------- */
static JSValue js_from(ARGS, int kind)
{
    JSValueConst v = ARG(0), o = ARG(1), u = JS_UNDEFINED; TDate d; TTime h; int cal; TInt ns; double x[10]; Temporal z;
    switch (kind) {
    case T_DURATION: TRY(to_duration(ctx, v, x)); return make_duration(ctx, u, x);
    case T_INSTANT: TRY(to_instant(ctx, v, &ns)); return make_instant(ctx, u, ns);
    case T_DATE: TRY(to_date(ctx, v, o, &d, &cal)); return make_date(ctx, u, d, cal);
    case T_TIME: TRY(to_time(ctx, v, o, &h)); return make_time(ctx, u, h);
    case T_DATETIME: TRY(to_datetime(ctx, v, o, &d, &h, &cal)); return make_datetime(ctx, u, d, h, cal);
    case T_YEARMONTH: TRY(to_yearmonth(ctx, v, o, &d, &cal)); return make_yearmonth(ctx, u, d, cal);
    case T_MONTHDAY: TRY(to_monthday(ctx, v, o, &d, &cal)); return make_monthday(ctx, u, d, cal);
    default: TRY(to_zoned(ctx, v, o, &z)); return make_zoned(ctx, u, z.ns, z.u.zone, z.cal);
    }
}
static JSValue js_compare(ARGS, int kind)
{
    JSValueConst a = ARG(0), b = ARG(1), u = JS_UNDEFINED; TDate d, e; TTime h, i; int c, r; TInt n, m; Temporal y, z;
    switch (kind) {
    case T_INSTANT: TRY(to_instant(ctx, a, &n)); TRY(to_instant(ctx, b, &m)); return JS_NewInt32(ctx, i_cmp(n, m));
    case T_DATE: TRY(to_date(ctx, a, u, &d, &c)); TRY(to_date(ctx, b, u, &e, &c)); return JS_NewInt32(ctx, date_cmp(d, e));
    case T_TIME: TRY(to_time(ctx, a, u, &h)); TRY(to_time(ctx, b, u, &i)); return JS_NewInt32(ctx, time_cmp(h, i));
    case T_DATETIME: TRY(to_datetime(ctx, a, u, &d, &h, &c)); TRY(to_datetime(ctx, b, u, &e, &i, &c)); r = date_cmp(d, e); return JS_NewInt32(ctx, r ? r : time_cmp(h, i));
    case T_YEARMONTH: TRY(to_yearmonth(ctx, a, u, &d, &c)); TRY(to_yearmonth(ctx, b, u, &e, &c)); return JS_NewInt32(ctx, date_cmp(d, e));
    default: TRY(to_zoned(ctx, a, u, &y)); TRY(to_zoned(ctx, b, u, &z)); return JS_NewInt32(ctx, i_cmp(y.ns, z.ns));
    }
}
static int relative_days(JSContext *ctx, const Temporal *rel, const Internal *r, TInt *out)   /* DateDurationDays, with the time */
{
    double d[4] = { r->d[0], r->d[1], r->d[2], 0 }, n = r->d[3]; TDate x;
    if (d[0] || d[1] || d[2]) { if (cal_add(ctx, rel->cal, rel->date, d, 0, &x)) return -1; n += (double)(date_days(x) - date_days(rel->date)); }
    *out = i_add(r->time, i_mul64(i_of(DAY_NS), (int64_t)n)); return check_time(ctx, *out);
}
static JSValue duration_compare(ARGS)
{
    double a[10], b[10]; Temporal rel; int k, u; Internal x, y; TInt n, m;
    TRY(to_duration(ctx, ARG(0), a)); TRY(to_duration(ctx, ARG(1), b)); TRY(opt_object(ctx, ARG(2))); TRY((k = opt_relative(ctx, ARG(2), &rel)) < 0);
    if (!memcmp(a, b, sizeof a)) return JS_NewInt32(ctx, 0);
    x = dur_internal(a); y = dur_internal(b); u = larger(dur_largest(a), dur_largest(b));
    if (k == 2 && u <= U_DAY) { TRY(add_zoned(ctx, rel.u.zone, rel.cal, rel.ns, &x, 0, &n)); TRY(add_zoned(ctx, rel.u.zone, rel.cal, rel.ns, &y, 0, &m)); return JS_NewInt32(ctx, i_cmp(n, m)); }
    if (u < U_DAY && k != 1) { range_error(ctx, "a starting point is required to compare years, months or weeks"); return JS_EXCEPTION; }
    TRY(relative_days(ctx, &rel, &x, &n)); TRY(relative_days(ctx, &rel, &y, &m)); return JS_NewInt32(ctx, i_cmp(n, m));
}

/* ---------- add, subtract, until, since, equals ---------- */
#define SUB 16   /* no magic: subtract, ou since */
static JSValue js_add(ARGS, int magic)
{
    int kind = magic & 15, i, reject; THIS(kind); JSValueConst o = ARG(1), u = JS_UNDEFINED; double d[10], e[4]; Internal r; TDate x; TTime h; int64_t days; TInt ns;
    TRY(to_duration(ctx, ARG(0), d)); if (magic & SUB) for (i = 0; i < 10; i++) d[i] = -d[i] + 0.0;
    r = dur_internal_24(d);
    switch (kind) {
    case T_DURATION: {
        int l = larger(dur_largest(d), dur_largest(t->u.dur)); Internal s = dur_internal_24(t->u.dur);
        if (l < U_DAY) { range_error(ctx, "years, months and weeks cannot be added to a duration without a starting point"); return JS_EXCEPTION; }
        r.time = i_add(r.time, s.time); TRY(check_time(ctx, r.time)); return internal_duration(ctx, &r, l, 0); }
    case T_INSTANT:
        if (dur_largest(d) <= U_DAY) { range_error(ctx, "days and larger units cannot be added to an instant"); return JS_EXCEPTION; }
        return make_instant(ctx, u, i_add(t->ns, r.time));
    case T_TIME: add_time(t->time, r.time, &h, &days); return make_time(ctx, u, h);
    case T_ZONED: TRY(opt_overflow(ctx, o, &reject)); r = dur_internal(d); TRY(add_zoned(ctx, t->u.zone, t->cal, t->ns, &r, reject, &ns)); return make_zoned(ctx, u, ns, t->u.zone, t->cal);
    case T_YEARMONTH: {
        Fields f; TRY(opt_overflow(ctx, o, &reject));
        for (i = U_WEEK; i < 10; i++) if (d[i]) { range_error(ctx, "only years and months can be added to a PlainYearMonth"); return JS_EXCEPTION; }
        TRY(fields_from_iso(ctx, t->cal, t->date, K_YEARMONTH, &f)); f.has |= F_DAY; f.day = 1; TRY(date_from_fields(ctx, t->cal, &f, 0, &x)); TRY(cal_add(ctx, t->cal, x, d, reject, &x));
        TRY(fields_from_iso(ctx, t->cal, x, K_YEARMONTH, &f)); TRY(yearmonth_from_fields(ctx, t->cal, &f, 0, &x)); return make_yearmonth(ctx, u, x, t->cal); }
    default:
        TRY(opt_overflow(ctx, o, &reject)); memcpy(e, d, sizeof e);
        if (kind == T_DATE) e[3] = i_double(i_div(r.time, i_of(DAY_NS), NULL)); else { add_time(t->time, r.time, &h, &days); e[3] = (double)days; }
        TRY(cal_add(ctx, t->cal, t->date, e, reject, &x)); return kind == T_DATE ? make_date(ctx, u, x, t->cal) : make_datetime(ctx, u, x, h, t->cal);
    }
}
static int same_calendar(JSContext *ctx, int a, int b) { return a == b ? 0 : range_error(ctx, "the calendars are different"); }
static JSValue js_until(ARGS, int magic)
{
    int kind = magic & 15, since = magic & SUB, cal; THIS(kind); JSValueConst v = ARG(0), o = ARG(1), u = JS_UNDEFINED; TDate d; TTime h; TInt ns; Temporal z; Settings s; Internal r = { { 0 } }; Fields f; Origin g = { t->date, t->time, NULL, t->cal };
    switch (kind) {
    case T_INSTANT:
        TRY(to_instant(ctx, v, &ns)); TRY(difference_settings(ctx, o, since, U_HOUR, U_NS, 0, U_NS, U_SECOND, &s)); r.time = i_round(i_sub(ns, t->ns), i_mul64(i_of(unit_ns[s.smallest]), s.inc), s.mode); break;
    case T_TIME:
        TRY(to_time(ctx, v, u, &h)); TRY(difference_settings(ctx, o, since, U_HOUR, U_NS, 0, U_NS, U_HOUR, &s)); r.time = i_round(i_of(time_ns(h) - time_ns(t->time)), i_mul64(i_of(unit_ns[s.smallest]), s.inc), s.mode); break;
    case T_DATE:
        TRY(to_date(ctx, v, u, &d, &cal)); TRY(same_calendar(ctx, t->cal, cal)); TRY(difference_settings(ctx, o, since, U_YEAR, U_DAY, 0, U_DAY, U_DAY, &s)); if (!date_cmp(t->date, d)) break;
        TRY(cal_until(ctx, cal, t->date, d, s.largest, r.d)); if (s.smallest != U_DAY || s.inc != 1) TRY(round_relative(ctx, &r, utc_ns(t->date, midnight), utc_ns(d, midnight), &g, &s));
        break;
    case T_DATETIME:
        TRY(to_datetime(ctx, v, u, &d, &h, &cal)); TRY(same_calendar(ctx, t->cal, cal)); TRY(difference_settings(ctx, o, since, U_YEAR, U_NS, 0, U_NS, U_DAY, &s)); TRY(difference_datetime_run(ctx, &g, d, h, &s, 0, &r, NULL)); break;
    case T_YEARMONTH:
        TRY(to_yearmonth(ctx, v, u, &d, &cal)); TRY(same_calendar(ctx, t->cal, cal)); TRY(difference_settings(ctx, o, since, U_YEAR, U_DAY, 1 << U_WEEK | 1 << U_DAY, U_MONTH, U_YEAR, &s)); if (!date_cmp(t->date, d)) break;
        TRY(fields_from_iso(ctx, cal, t->date, K_YEARMONTH, &f)); f.has |= F_DAY; f.day = 1; TRY(date_from_fields(ctx, cal, &f, 0, &g.d));
        TRY(fields_from_iso(ctx, cal, d, K_YEARMONTH, &f)); f.has |= F_DAY; f.day = 1; TRY(date_from_fields(ctx, cal, &f, 0, &d));
        TRY(cal_until(ctx, cal, g.d, d, s.largest, r.d)); r.d[2] = r.d[3] = 0; if (s.smallest != U_MONTH || s.inc != 1) TRY(round_relative(ctx, &r, utc_ns(g.d, midnight), utc_ns(d, midnight), &g, &s));
        break;
    default:
        TRY(to_zoned(ctx, v, u, &z)); TRY(same_calendar(ctx, t->cal, z.cal)); TRY(difference_settings(ctx, o, since, U_YEAR, U_NS, 0, U_NS, U_HOUR, &s));
        if (s.largest <= U_DAY) { if (!zone_equal(ctx, t->u.zone, z.u.zone)) { range_error(ctx, "the time zones are different; use a largestUnit of hours or smaller"); return JS_EXCEPTION; } if (!i_cmp(t->ns, z.ns)) break; }
        TRY(difference_zoned_run(ctx, t->u.zone, t->cal, t->ns, z.ns, &s, 0, &r, NULL)); if (s.largest <= U_DAY) s.largest = U_HOUR;
        break;
    }
    return internal_duration(ctx, &r, kind == T_ZONED && (r.d[0] || r.d[1] || r.d[2] || r.d[3]) ? U_HOUR : s.largest, since);
}
static JSValue js_equals(ARGS, int kind)
{
    THIS(kind); JSValueConst v = ARG(0), u = JS_UNDEFINED; TDate d = t->date; TTime h = t->time; int cal = t->cal, eq = 1; TInt ns; Temporal z;
    switch (kind) {
    case T_INSTANT: TRY(to_instant(ctx, v, &ns)); return JS_NewBool(ctx, !i_cmp(t->ns, ns));
    case T_TIME: TRY(to_time(ctx, v, u, &h)); break;
    case T_DATE: TRY(to_date(ctx, v, u, &d, &cal)); break;
    case T_DATETIME: TRY(to_datetime(ctx, v, u, &d, &h, &cal)); break;
    case T_YEARMONTH: TRY(to_yearmonth(ctx, v, u, &d, &cal)); break;
    case T_MONTHDAY: TRY(to_monthday(ctx, v, u, &d, &cal)); break;
    default: TRY(to_zoned(ctx, v, u, &z)); cal = z.cal; eq = !i_cmp(t->ns, z.ns) && zone_equal(ctx, t->u.zone, z.u.zone);
    }
    return JS_NewBool(ctx, eq && cal == t->cal && !date_cmp(d, t->date) && !time_cmp(h, t->time));
}

/* ---------- with ---------- */
static int partial_object(JSContext *ctx, JSValueConst o)   /* RejectTemporalLikeObject */
{
    static const char *const names[] = { "calendar", "timeZone" }; Temporal *t;
    if (!JS_IsObject(o)) return type_error(ctx, "argument must be an object");
    if ((t = as_any(o)) && t->kind != T_DURATION && t->kind != T_INSTANT) return type_error(ctx, "argument must not be a Temporal object");
    for (int i = 0; i < 2; i++) { JSValue v = JS_GetPropertyStr(ctx, o, names[i]); int has = !JS_IsUndefined(v); if (JS_IsException(v)) return -1; JS_FreeValue(ctx, v); if (has) { JS_ThrowTypeError(ctx, "%s is not allowed here", names[i]); return -1; } }
    return 0;
}
static void time_fields(TTime h, Fields *f) { double v[] = { h.h, h.mi, h.s, h.ms, h.us, h.ns }; memcpy(f->time, v, sizeof v); f->has |= F_TIME; }
static JSValue js_with(ARGS, int kind)
{
    THIS(kind); JSValueConst p = ARG(0), o = ARG(1), u = JS_UNDEFINED; Fields f = { 0 }, w; TDate d = t->date; TTime h = t->time; int reject, dis, off; int64_t offset; TInt ns;
    TRY(partial_object(ctx, p));
    switch (kind) {
    case T_TIME: time_fields(h, &f); TRY(read_fields(ctx, TCAL_ISO, p, F_TIME, 0, 1, &w)); merge_fields(TCAL_ISO, &f, &w); TRY(opt_overflow(ctx, o, &reject)); TRY(regulate_time(ctx, f.time, reject, &h)); return make_time(ctx, u, h);
    case T_DATE: case T_DATETIME:
        TRY(fields_from_iso(ctx, t->cal, d, K_DATE, &f)); time_fields(h, &f); TRY(read_fields(ctx, t->cal, p, kind == T_DATE ? F_DATE : F_DATE | F_TIME, 0, 1, &w)); merge_fields(t->cal, &f, &w); TRY(opt_overflow(ctx, o, &reject)); TRY(date_from_fields(ctx, t->cal, &f, reject, &d));
        if (kind == T_DATE) return make_date(ctx, u, d, t->cal);
        TRY(regulate_time(ctx, f.time, reject, &h)); return make_datetime(ctx, u, d, h, t->cal);
    case T_YEARMONTH: TRY(fields_from_iso(ctx, t->cal, d, K_YEARMONTH, &f)); TRY(read_fields(ctx, t->cal, p, F_YEAR | F_MONTH | F_CODE, 0, 1, &w)); merge_fields(t->cal, &f, &w); TRY(opt_overflow(ctx, o, &reject)); TRY(yearmonth_from_fields(ctx, t->cal, &f, reject, &d)); return make_yearmonth(ctx, u, d, t->cal);
    case T_MONTHDAY: TRY(fields_from_iso(ctx, t->cal, d, K_MONTHDAY, &f)); TRY(read_fields(ctx, t->cal, p, F_DATE, 0, 1, &w)); merge_fields(t->cal, &f, &w); TRY(opt_overflow(ctx, o, &reject)); TRY(monthday_from_fields(ctx, t->cal, &f, reject, &d)); return make_monthday(ctx, u, d, t->cal);
    default:
        TRY(zone_offset(ctx, t->u.zone, t->ns, &offset)); ns_utc(i_add(t->ns, i_of(offset)), &d, &h); TRY(fields_from_iso(ctx, t->cal, d, K_DATE, &f)); time_fields(h, &f); f.offset = offset;
        TRY(read_fields(ctx, t->cal, p, F_DATE | F_TIME | F_OFFSET, 0, 1, &w)); merge_fields(t->cal, &f, &w); TRY(zoned_options(ctx, o, O_PREFER, &dis, &off, &reject));
        TRY(date_from_fields(ctx, t->cal, &f, reject, &d)); TRY(regulate_time(ctx, f.time, reject, &h)); TRY(interpret(ctx, d, &h, B_OPTION, f.offset, t->u.zone, dis, off, 0, &ns)); return make_zoned(ctx, u, ns, t->u.zone, t->cal);
    }
}
static JSValue js_with_calendar(ARGS, int kind)
{
    THIS(kind); int cal; if (JS_IsUndefined(ARG(0))) { type_error(ctx, "calendar must be a string"); return JS_EXCEPTION; } TRY((cal = cal_from_value(ctx, argv[0])) < 0);
    return kind == T_DATE ? make_date(ctx, JS_UNDEFINED, t->date, cal) : kind == T_DATETIME ? make_datetime(ctx, JS_UNDEFINED, t->date, t->time, cal) : make_zoned(ctx, JS_UNDEFINED, t->ns, t->u.zone, cal);
}
static JSValue js_with_plain_time(ARGS, int kind)   /* withPlainTime, and PlainDate.toPlainDateTime */
{
    THIS(kind); TTime h = midnight; TDate d = t->date; TInt ns; int start = JS_IsUndefined(ARG(0)); if (!start) TRY(to_time(ctx, argv[0], JS_UNDEFINED, &h));
    if (kind != T_ZONED) return make_datetime(ctx, JS_UNDEFINED, d, h, t->cal);
    { TTime x; TRY(zone_local(ctx, t->u.zone, t->ns, &d, &x)); } if (start) TRY(zone_day_start(ctx, t->u.zone, d, &ns)); else TRY(zone_epoch(ctx, t->u.zone, d, h, D_COMPATIBLE, &ns));
    return make_zoned(ctx, JS_UNDEFINED, ns, t->u.zone, t->cal);
}
static JSValue zoned_with_zone(ARGS) { char zone[ZONE_MAX]; THIS(T_ZONED); TRY(zone_from_value(ctx, ARG(0), zone)); return make_zoned(ctx, JS_UNDEFINED, t->ns, zone, t->cal); }

/* ---------- conversions ---------- */
static JSValue js_convert(ARGS, int magic)   /* to another class, from the same fields */
{
    int to = magic >> 4; THIS(magic & 15); TDate d = t->date; TTime h = t->time; Fields f; JSValueConst u = JS_UNDEFINED;
    if (to == T_INSTANT) return make_instant(ctx, u, t->ns);
    if (t->kind == T_ZONED) TRY(zone_local(ctx, t->u.zone, t->ns, &d, &h));
    switch (to) {
    case T_DATE: return make_date(ctx, u, d, t->cal);
    case T_TIME: return make_time(ctx, u, h);
    case T_DATETIME: return make_datetime(ctx, u, d, h, t->cal);
    case T_YEARMONTH: TRY(fields_from_iso(ctx, t->cal, d, K_YEARMONTH, &f)); TRY(yearmonth_from_fields(ctx, t->cal, &f, 0, &d)); return make_yearmonth(ctx, u, d, t->cal);
    default: TRY(fields_from_iso(ctx, t->cal, d, K_MONTHDAY, &f)); TRY(monthday_from_fields(ctx, t->cal, &f, 0, &d)); return make_monthday(ctx, u, d, t->cal);
    }
}
static JSValue js_to_plain_date(ARGS, int kind)   /* PlainYearMonth and PlainMonthDay */
{
    THIS(kind); Fields f, w; TDate d; if (!JS_IsObject(ARG(0))) { type_error(ctx, "argument must be an object"); return JS_EXCEPTION; }
    TRY(fields_from_iso(ctx, t->cal, t->date, kind == T_YEARMONTH ? K_YEARMONTH : K_MONTHDAY, &f)); TRY(read_fields(ctx, t->cal, argv[0], kind == T_YEARMONTH ? F_DAY : F_YEAR, 0, 0, &w)); w.has &= ~F_TIME; merge_fields(t->cal, &f, &w);
    TRY(date_from_fields(ctx, t->cal, &f, 0, &d)); return make_date(ctx, JS_UNDEFINED, d, t->cal);
}
static JSValue date_to_zoned(ARGS)
{
    THIS(T_DATE); JSValueConst item = ARG(0); JSValue z = JS_UNDEFINED, h = JS_UNDEFINED; char zone[ZONE_MAX]; TTime time; TInt ns; int r;
    if (JS_IsObject(item)) {
        z = JS_GetPropertyStr(ctx, item, "timeZone"); if (JS_IsException(z)) return z;
        if (JS_IsUndefined(z)) r = zone_from_value(ctx, item, zone);
        else { r = zone_from_value(ctx, z, zone); JS_FreeValue(ctx, z); TRY(r); h = JS_GetPropertyStr(ctx, item, "plainTime"); if (JS_IsException(h)) return h; }
    } else r = zone_from_value(ctx, item, zone);
    TRY(r);
    if (JS_IsUndefined(h)) TRY(zone_day_start(ctx, zone, t->date, &ns));
    else { r = to_time(ctx, h, JS_UNDEFINED, &time); JS_FreeValue(ctx, h); TRY(r); if (!datetime_valid(t->date, time)) { out_of_range(ctx); return JS_EXCEPTION; } TRY(zone_epoch(ctx, zone, t->date, time, D_COMPATIBLE, &ns)); }
    return make_zoned(ctx, JS_UNDEFINED, ns, zone, t->cal);
}
static JSValue datetime_to_zoned(ARGS)
{
    THIS(T_DATETIME); char zone[ZONE_MAX]; int dis; TInt ns; TRY(zone_from_value(ctx, ARG(0), zone)); TRY(opt_object(ctx, ARG(1))); TRY(opt_disambiguation(ctx, ARG(1), &dis));
    TRY(zone_epoch(ctx, zone, t->date, t->time, dis, &ns)); return make_zoned(ctx, JS_UNDEFINED, ns, zone, t->cal);
}
static JSValue instant_to_zoned(ARGS) { THIS(T_INSTANT); char zone[ZONE_MAX]; TRY(zone_from_value(ctx, ARG(0), zone)); return make_zoned(ctx, JS_UNDEFINED, t->ns, zone, TCAL_ISO); }

/* ---------- round ---------- */
/* The argument of round and total: the unit as a string, or the options. unit is U_NONE if options were given. */
static int round_argument(JSContext *ctx, JSValueConst v, const char *name, int *unit)
{
    char b[24]; *unit = U_NONE;
    if (JS_IsUndefined(v)) return type_error(ctx, "options are required");
    if (!JS_IsString(v)) return opt_object(ctx, v);
    if (option_text(ctx, v, b)) return -1;
    *unit = unit_find(b); return *unit < 0 ? bad_option(ctx, name, b) : 0;
}
static JSValue js_round(ARGS, int kind)
{
    THIS(kind); JSValueConst o = ARG(0), u = JS_UNDEFINED; int unit, mode = R_HALF_EXPAND, r; int64_t inc = 1, days, offset; TDate d = t->date; TTime h = t->time; TInt ns, a, b;
    TRY(round_argument(ctx, o, "smallestUnit", &unit)); if (unit == U_NONE) { TRY(opt_increment(ctx, o, &inc)); TRY(opt_mode(ctx, o, R_HALF_EXPAND, &mode)); TRY(opt_unit(ctx, o, "smallestUnit", &unit)); }
    if (unit == U_NONE || unit == U_AUTO || unit < (kind == T_TIME || kind == T_INSTANT ? U_HOUR : U_DAY)) { range_error(ctx, "invalid smallestUnit"); return JS_EXCEPTION; }
    if (kind == T_INSTANT) TRY(check_increment(ctx, inc, DAY_NS / unit_ns[unit], 1)); else TRY(unit == U_DAY ? check_increment(ctx, inc, 1, 1) : check_increment(ctx, inc, unit_max[unit], 0));
    if (kind == T_INSTANT) return make_instant(ctx, u, i_round_positive(t->ns, i_mul64(i_of(unit_ns[unit]), inc), mode));
    if (kind == T_TIME) { add_time(midnight, i_round(i_of(time_ns(h)), i_mul64(i_of(unit_ns[unit]), inc), mode), &h, &days); return make_time(ctx, u, h); }
    if (unit == U_NS && inc == 1) return wrap(ctx, u, t);
    if (kind == T_DATETIME) { round_datetime(&d, &h, inc, unit, mode); return make_datetime(ctx, u, d, h, t->cal); }
    TRY(zone_offset(ctx, t->u.zone, t->ns, &offset)); ns_utc(i_add(t->ns, i_of(offset)), &d, &h);
    if (unit == U_DAY) { TRY(zone_day_start(ctx, t->u.zone, d, &a)); TRY(day_shift(ctx, d, 1, &d)); TRY(zone_day_start(ctx, t->u.zone, d, &b)); ns = i_cmp(t->ns, b) < 0 ? i_add(a, i_round(i_sub(t->ns, a), i_sub(b, a), mode)) : mode == R_FLOOR || mode == R_TRUNC ? a : b; }   /* the day can start twice: do not go past the second start */
    else { r = round_datetime(&d, &h, inc, unit, mode); if (!r) { out_of_range(ctx); return JS_EXCEPTION; } TRY(interpret(ctx, d, &h, B_OPTION, offset, t->u.zone, D_COMPATIBLE, O_PREFER, 0, &ns)); }
    return make_zoned(ctx, u, ns, t->u.zone, t->cal);
}
static int relative_target(JSContext *ctx, const double *dur, Temporal *rel, Origin *g, TDate *d, TTime *h)   /* the date on which the duration ends */
{
    Internal r = dur_internal_24(dur); int64_t days; add_time(midnight, r.time, h, &days); r.d[3] = (double)days; *g = (Origin){ rel->date, midnight, NULL, rel->cal }; return cal_add(ctx, rel->cal, rel->date, r.d, 0, d);
}
static JSValue duration_round(ARGS)
{
    THIS(T_DURATION); JSValueConst o = ARG(0); Settings s = { U_NONE, U_NONE, R_HALF_EXPAND, 1 }; Temporal rel; int k = 0, unit, existing = dur_largest(t->u.dur), largest_given; Internal r; TInt ns; Origin g; TDate d; TTime h;
    TRY(round_argument(ctx, o, "smallestUnit", &unit));
    if (unit == U_NONE) { TRY(opt_unit(ctx, o, "largestUnit", &s.largest)); TRY((k = opt_relative(ctx, o, &rel)) < 0); TRY(opt_increment(ctx, o, &s.inc)); TRY(opt_mode(ctx, o, R_HALF_EXPAND, &s.mode)); TRY(opt_unit(ctx, o, "smallestUnit", &s.smallest)); } else s.smallest = unit;
    if (s.smallest == U_AUTO) { range_error(ctx, "invalid smallestUnit"); return JS_EXCEPTION; }
    largest_given = s.largest != U_NONE; if (!largest_given && s.smallest == U_NONE) { range_error(ctx, "smallestUnit or largestUnit is required"); return JS_EXCEPTION; }
    if (s.smallest == U_NONE) s.smallest = U_NS;
    if (s.largest == U_NONE || s.largest == U_AUTO) s.largest = larger(existing, s.smallest);
    if (s.largest > s.smallest) { range_error(ctx, "smallestUnit cannot be larger than largestUnit"); return JS_EXCEPTION; }
    if (unit_max[s.smallest]) TRY(check_increment(ctx, s.inc, unit_max[s.smallest], 0));
    if (s.inc > 1 && s.largest != s.smallest && s.smallest <= U_DAY) { range_error(ctx, "a roundingIncrement needs largestUnit and smallestUnit to be the same here"); return JS_EXCEPTION; }
    if (k == 2) {
        r = dur_internal(t->u.dur); TRY(add_zoned(ctx, rel.u.zone, rel.cal, rel.ns, &r, 0, &ns)); TRY(difference_zoned_run(ctx, rel.u.zone, rel.cal, rel.ns, ns, &s, 0, &r, NULL)); return internal_duration(ctx, &r, s.largest <= U_DAY ? U_HOUR : s.largest, 0);
    }
    if (k == 1) { TRY(relative_target(ctx, t->u.dur, &rel, &g, &d, &h)); TRY(difference_datetime_run(ctx, &g, d, h, &s, 0, &r, NULL)); return internal_duration(ctx, &r, s.largest, 0); }
    if (existing < U_DAY || s.largest < U_DAY) { range_error(ctx, "a starting point is required to balance years, months or weeks"); return JS_EXCEPTION; }
    r = dur_internal_24(t->u.dur); r.time = i_round(r.time, i_mul64(i_of(unit_ns[s.smallest]), s.inc), s.mode); if (s.smallest != U_DAY) TRY(check_time(ctx, r.time)); return internal_duration(ctx, &r, s.largest, 0);
}
static JSValue duration_total(ARGS)
{
    THIS(T_DURATION); JSValueConst o = ARG(0); Temporal rel; int k = 0, unit; double total; Internal r; TInt ns; Origin g; TDate d; TTime h;
    TRY(round_argument(ctx, o, "unit", &unit)); if (unit == U_NONE) { TRY((k = opt_relative(ctx, o, &rel)) < 0); TRY(opt_unit(ctx, o, "unit", &unit)); }
    if (unit == U_NONE || unit == U_AUTO) { range_error(ctx, "unit is required"); return JS_EXCEPTION; }
    if (k == 2) { r = dur_internal(t->u.dur); TRY(add_zoned(ctx, rel.u.zone, rel.cal, rel.ns, &r, 0, &ns)); TRY(difference_zoned_run(ctx, rel.u.zone, rel.cal, rel.ns, ns, NULL, unit, &r, &total)); }
    else if (k == 1) { TRY(relative_target(ctx, t->u.dur, &rel, &g, &d, &h)); TRY(difference_datetime_run(ctx, &g, d, h, NULL, unit, &r, &total)); }
    else {
        if (dur_largest(t->u.dur) < U_DAY || unit < U_DAY) { range_error(ctx, "a starting point is required for years, months or weeks"); return JS_EXCEPTION; }
        r = dur_internal_24(t->u.dur); total = i_ratio(r.time, i_of(unit_ns[unit]));
    }
    return JS_NewFloat64(ctx, total);
}
static JSValue duration_with(ARGS) { double d[10]; THIS(T_DURATION); memcpy(d, t->u.dur, sizeof d); TRY(read_duration(ctx, ARG(0), d)); return make_duration(ctx, JS_UNDEFINED, d); }
static JSValue duration_sign(ARGS, int negate) { double d[10]; THIS(T_DURATION); for (int i = 0; i < 10; i++) d[i] = negate ? -t->u.dur[i] : fabs(t->u.dur[i]); return make_duration(ctx, JS_UNDEFINED, d); }

/* ---------- Instant, ZonedDateTime, Now, Date ---------- */
static JSValue instant_from_ms(ARGS)
{
    double d; if (JS_ToFloat64(ctx, &d, ARG(0))) return JS_EXCEPTION; if (!isfinite(d) || d != trunc(d)) { range_error(ctx, "epoch milliseconds must be an integer"); return JS_EXCEPTION; }
    if (fabs(d) > 8.64e15) { out_of_range(ctx); return JS_EXCEPTION; } return make_instant(ctx, JS_UNDEFINED, i_mul64(i_of((int64_t)d), 1000000));
}
static JSValue instant_from_ns(ARGS) { TInt ns; TRY(to_epoch_ns(ctx, ARG(0), &ns)); return make_instant(ctx, JS_UNDEFINED, ns); }
static JSValue zoned_day_start(ARGS)
{
    THIS(T_ZONED); TDate d; TTime h; TInt ns; TRY(zone_local(ctx, t->u.zone, t->ns, &d, &h)); TRY(zone_day_start(ctx, t->u.zone, d, &ns)); return make_zoned(ctx, JS_UNDEFINED, ns, t->u.zone, t->cal);
}
static JSValue zoned_transition(ARGS)
{
    THIS(T_ZONED); JSValueConst o = ARG(0); int next, r; int64_t ms, x; TInt rest;
    if (JS_IsUndefined(o)) { type_error(ctx, "direction is required"); return JS_EXCEPTION; }
    if (JS_IsString(o)) { char b[24]; TRY(option_text(ctx, o, b)); next = find_name("previous|next", b); if (next < 0) TRY(bad_option(ctx, "direction", b)); }
    else { TRY(opt_object(ctx, o)); TRY(opt_enum(ctx, o, "direction", "previous|next", -1, &next)); if (next < 0) { range_error(ctx, "direction is required"); return JS_EXCEPTION; } }
    if (zone_fixed(t->u.zone, &x)) return JS_NULL;
    ms = (int64_t)i_floor(t->ns, i_of(1000000), &rest).lo; if (!next && i_sign(rest)) ms++;
    r = host_of(ctx)->zone_transition(ctx, t->u.zone, ms, next, &x); if (r < 0) return JS_EXCEPTION;
    return !r || x > INT64_C(8640000000000000) || x < -INT64_C(8640000000000000) ? JS_NULL : make_zoned(ctx, JS_UNDEFINED, i_mul64(i_of(x), 1000000), t->u.zone, t->cal);
}
static void now_zone(JSContext *ctx, char *zone) { const JSTemporalHost *h = host_of(ctx); strcpy(zone, "UTC"); if (h && h->zone_default) h->zone_default(ctx, zone); }
static JSValue js_now(ARGS, int kind)   /* T_COUNT: only the zone name */
{
    char zone[ZONE_MAX]; TDate d; TTime h; TInt ns; JSValueConst u = JS_UNDEFINED;
    if (kind == T_INSTANT) return make_instant(ctx, u, i_of(JS_GetRealTime(JS_GetRuntime(ctx))));
    if (kind == T_COUNT || JS_IsUndefined(ARG(0))) now_zone(ctx, zone); else TRY(zone_from_value(ctx, argv[0], zone));
    if (kind == T_COUNT) return JS_NewString(ctx, zone);
    ns = i_of(JS_GetRealTime(JS_GetRuntime(ctx))); if (kind == T_ZONED) return make_zoned(ctx, u, ns, zone, TCAL_ISO);
    TRY(zone_local(ctx, zone, ns, &d, &h)); return kind == T_DATE ? make_date(ctx, u, d, TCAL_ISO) : kind == T_TIME ? make_time(ctx, u, h) : make_datetime(ctx, u, d, h, TCAL_ISO);
}
static JSValue date_to_instant(ARGS)
{
    JSValue v; double d; if (!JS_IsDate(this_val)) { type_error(ctx, "not a Date"); return JS_EXCEPTION; }
    v = JS_GetPrimitiveValue(ctx, this_val); JS_ToFloat64(ctx, &d, v); JS_FreeValue(ctx, v); if (isnan(d)) { range_error(ctx, "invalid date"); return JS_EXCEPTION; }
    return make_instant(ctx, JS_UNDEFINED, i_mul64(i_of((int64_t)d), 1000000));
}

/* ---------- tables ---------- */
#define M(name, len, fn, magic) JS_CFUNC_MAGIC_DEF(name, len, fn, magic)
#define P(name, k, id) JS_CGETSET_MAGIC_DEF(name, js_get, NULL, G(k, id))
#define TAG(s) JS_PROP_STRING_DEF("[Symbol.toStringTag]", s, JS_PROP_CONFIGURABLE)
#define TEXT3(k) M("toString", 0, js_tostring, k), M("toJSON", 0, js_tojson, k), M("toLocaleString", 0, js_tolocale, k)
#define VALUE JS_CFUNC_DEF("valueOf", 0, js_valueof)
#define TEXT(k) TEXT3(k), VALUE
#define MATH(k) M("add", 1, js_add, k), M("subtract", 1, js_add, k | SUB), M("until", 1, js_until, k), M("since", 1, js_until, k | SUB)
#define HEAD(k) P("calendarId", k, G_CAL), P("year", k, G_YEAR), P("month", k, G_MONTH), P("monthCode", k, G_CODE)
#define WEEK(k) P("dayOfWeek", k, G_DOW), P("dayOfYear", k, G_DOY), P("weekOfYear", k, G_WEEK), P("yearOfWeek", k, G_WEEK_YEAR)
#define TAIL(k) P("daysInMonth", k, G_DIM), P("daysInYear", k, G_DIY), P("monthsInYear", k, G_MIY), P("inLeapYear", k, G_LEAP), P("era", k, G_ERA), P("eraYear", k, G_ERA_YEAR)
#define HOUR(k) P("hour", k, G_HOUR), P("minute", k, G_MINUTE), P("second", k, G_SECOND), P("millisecond", k, G_MS), P("microsecond", k, G_US), P("nanosecond", k, G_NS)
#define EQUALS(k) M("equals", 1, js_equals, k)
#define ROUND(k) M("round", 1, js_round, k)
#define WITH(k) M("with", 1, js_with, k)
#define CALENDAR(k) M("withCalendar", 1, js_with_calendar, k)
#define D(name, id) JS_CGETSET_MAGIC_DEF(name, js_duration_get, NULL, id)
#define TO(name, from, to) M(name, 0, js_convert, (to) << 4 | (from))

/* In Bun's order: the order in which the console shows the properties. */
static const JSCFunctionListEntry duration_proto[] = {
    JS_CFUNC_DEF("with", 1, duration_with), M("negated", 0, duration_sign, 1), M("abs", 0, duration_sign, 0), M("add", 1, js_add, T_DURATION), M("subtract", 1, js_add, T_DURATION | SUB),
    JS_CFUNC_DEF("round", 1, duration_round), JS_CFUNC_DEF("total", 1, duration_total), TEXT(T_DURATION),
    D("years", 0), D("months", 1), D("weeks", 2), D("days", 3), D("hours", 4), D("minutes", 5), D("seconds", 6), D("milliseconds", 7), D("microseconds", 8), D("nanoseconds", 9), D("sign", 10), D("blank", 11), TAG("Temporal.Duration") };
static const JSCFunctionListEntry duration_statics[] = { M("from", 1, js_from, T_DURATION), JS_CFUNC_DEF("compare", 2, duration_compare) };
static const JSCFunctionListEntry instant_proto[] = { MATH(T_INSTANT), ROUND(T_INSTANT), EQUALS(T_INSTANT), JS_CFUNC_DEF("toZonedDateTimeISO", 1, instant_to_zoned), TEXT(T_INSTANT), P("epochMilliseconds", T_INSTANT, G_EPOCH_MS), P("epochNanoseconds", T_INSTANT, G_EPOCH_NS), TAG("Temporal.Instant") };
static const JSCFunctionListEntry instant_statics[] = { M("from", 1, js_from, T_INSTANT), JS_CFUNC_DEF("fromEpochMilliseconds", 1, instant_from_ms), JS_CFUNC_DEF("fromEpochNanoseconds", 1, instant_from_ns), M("compare", 2, js_compare, T_INSTANT) };
static const JSCFunctionListEntry date_proto[] = { TO("toPlainMonthDay", T_DATE, T_MONTHDAY), TO("toPlainYearMonth", T_DATE, T_YEARMONTH), CALENDAR(T_DATE), M("add", 1, js_add, T_DATE), M("subtract", 1, js_add, T_DATE | SUB), WITH(T_DATE), M("until", 1, js_until, T_DATE), M("since", 1, js_until, T_DATE | SUB), EQUALS(T_DATE),
    M("toPlainDateTime", 0, js_with_plain_time, T_DATE), JS_CFUNC_DEF("toZonedDateTime", 1, date_to_zoned), TEXT(T_DATE), HEAD(T_DATE), P("day", T_DATE, G_DAY), WEEK(T_DATE), P("daysInWeek", T_DATE, G_DIW), TAIL(T_DATE), TAG("Temporal.PlainDate") };
static const JSCFunctionListEntry time_proto[] = { M("add", 1, js_add, T_TIME), M("subtract", 1, js_add, T_TIME | SUB), WITH(T_TIME), M("until", 1, js_until, T_TIME), M("since", 1, js_until, T_TIME | SUB), ROUND(T_TIME), EQUALS(T_TIME), TEXT(T_TIME), HOUR(T_TIME), TAG("Temporal.PlainTime") };
static const JSCFunctionListEntry datetime_proto[] = { MATH(T_DATETIME), WITH(T_DATETIME), CALENDAR(T_DATETIME), M("withPlainTime", 0, js_with_plain_time, T_DATETIME), ROUND(T_DATETIME), EQUALS(T_DATETIME), TO("toPlainDate", T_DATETIME, T_DATE), TO("toPlainTime", T_DATETIME, T_TIME),
    JS_CFUNC_DEF("toZonedDateTime", 1, datetime_to_zoned), TEXT(T_DATETIME), HEAD(T_DATETIME), P("day", T_DATETIME, G_DAY), HOUR(T_DATETIME), WEEK(T_DATETIME), P("daysInWeek", T_DATETIME, G_DIW), TAIL(T_DATETIME), TAG("Temporal.PlainDateTime") };
static const JSCFunctionListEntry yearmonth_proto[] = { MATH(T_YEARMONTH), M("toPlainDate", 1, js_to_plain_date, T_YEARMONTH), TEXT3(T_YEARMONTH), WITH(T_YEARMONTH), EQUALS(T_YEARMONTH), VALUE, HEAD(T_YEARMONTH), TAIL(T_YEARMONTH), TAG("Temporal.PlainYearMonth") };
static const JSCFunctionListEntry monthday_proto[] = { M("toPlainDate", 1, js_to_plain_date, T_MONTHDAY), TEXT3(T_MONTHDAY), WITH(T_MONTHDAY), EQUALS(T_MONTHDAY), VALUE, P("calendarId", T_MONTHDAY, G_CAL), P("day", T_MONTHDAY, G_DAY), P("monthCode", T_MONTHDAY, G_CODE), TAG("Temporal.PlainMonthDay") };
static const JSCFunctionListEntry zoned_proto[] = { WITH(T_ZONED), M("withPlainTime", 0, js_with_plain_time, T_ZONED), JS_CFUNC_DEF("withTimeZone", 1, zoned_with_zone), CALENDAR(T_ZONED), MATH(T_ZONED), ROUND(T_ZONED),
    JS_CFUNC_DEF("startOfDay", 0, zoned_day_start), JS_CFUNC_DEF("getTimeZoneTransition", 1, zoned_transition), EQUALS(T_ZONED), TO("toInstant", T_ZONED, T_INSTANT), TO("toPlainDateTime", T_ZONED, T_DATETIME), TO("toPlainDate", T_ZONED, T_DATE), TO("toPlainTime", T_ZONED, T_TIME), TEXT(T_ZONED),
    P("epochNanoseconds", T_ZONED, G_EPOCH_NS), P("timeZoneId", T_ZONED, G_ZONE), HEAD(T_ZONED), P("day", T_ZONED, G_DAY), HOUR(T_ZONED), P("offset", T_ZONED, G_OFFSET), P("offsetNanoseconds", T_ZONED, G_OFFSET_NS), WEEK(T_ZONED), P("hoursInDay", T_ZONED, G_HOURS), P("daysInWeek", T_ZONED, G_DIW), TAIL(T_ZONED),
    P("epochMilliseconds", T_ZONED, G_EPOCH_MS), TAG("Temporal.ZonedDateTime") };
#define STATICS(n, k) static const JSCFunctionListEntry n[] = { M("from", 1, js_from, k), M("compare", 2, js_compare, k) }
STATICS(date_statics, T_DATE); STATICS(time_statics, T_TIME); STATICS(datetime_statics, T_DATETIME); STATICS(yearmonth_statics, T_YEARMONTH); STATICS(zoned_statics, T_ZONED);
static const JSCFunctionListEntry monthday_statics[] = { M("from", 1, js_from, T_MONTHDAY) };
static const JSCFunctionListEntry now_funcs[] = { M("instant", 0, js_now, T_INSTANT), M("timeZoneId", 0, js_now, T_COUNT), M("plainDateISO", 0, js_now, T_DATE), M("plainDateTimeISO", 0, js_now, T_DATETIME), M("plainTimeISO", 0, js_now, T_TIME), M("zonedDateTimeISO", 0, js_now, T_ZONED), TAG("Temporal.Now") };
static const JSCFunctionListEntry temporal_funcs[] = { TAG("Temporal"), JS_OBJECT_DEF("Now", now_funcs, countof(now_funcs), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) };
static const JSCFunctionListEntry date_funcs[] = { JS_CFUNC_DEF("toTemporalInstant", 0, date_to_instant) };

#define L(p, s) p, countof(p), s, countof(s)
static const struct { const char *name, *cls; JSCFunction *ctor; int len; const JSCFunctionListEntry *proto; int nproto; const JSCFunctionListEntry *statics; int nstatics; } classes[T_COUNT] = {
    [T_DURATION] = { "Duration", "Temporal.Duration", ctor_duration, 0, L(duration_proto, duration_statics) }, [T_INSTANT] = { "Instant", "Temporal.Instant", ctor_instant, 1, L(instant_proto, instant_statics) },
    [T_DATE] = { "PlainDate", "Temporal.PlainDate", ctor_date, 3, L(date_proto, date_statics) }, [T_TIME] = { "PlainTime", "Temporal.PlainTime", ctor_time, 0, L(time_proto, time_statics) },
    [T_DATETIME] = { "PlainDateTime", "Temporal.PlainDateTime", ctor_datetime, 3, L(datetime_proto, datetime_statics) }, [T_YEARMONTH] = { "PlainYearMonth", "Temporal.PlainYearMonth", ctor_yearmonth, 2, L(yearmonth_proto, yearmonth_statics) },
    [T_MONTHDAY] = { "PlainMonthDay", "Temporal.PlainMonthDay", ctor_monthday, 2, L(monthday_proto, monthday_statics) }, [T_ZONED] = { "ZonedDateTime", "Temporal.ZonedDateTime", ctor_zoned, 2, L(zoned_proto, zoned_statics) } };
static void finalize(JSRuntime *rt, JSValueConst v) { js_free_rt(rt, as_any(v)); }

/* the Temporal object, its constructors and the prototypes of its classes, for the context:
   made at the first use of the global Temporal (JS_DefinePropertyLazy), since most programs
   never use it and it is a good part of the time that a context takes to start */
static JSValue temporal_make(JSContext *ctx)
{
    JSValue o = JS_NewObject(ctx), p;
    if (JS_IsException(o)) return o;
    JS_SetPropertyFunctionList(ctx, o, temporal_funcs, countof(temporal_funcs));
    for (int i = 0; i < T_COUNT; i++) {
        JSValue f;
        p = JS_NewObject(ctx); f = JS_NewCFunction2(ctx, classes[i].ctor, classes[i].name, classes[i].len, JS_CFUNC_constructor, 0);
        JS_SetPropertyFunctionList(ctx, p, classes[i].proto, classes[i].nproto); JS_SetPropertyFunctionList(ctx, f, classes[i].statics, classes[i].nstatics);
        JS_SetConstructorBit(ctx, f, true); JS_SetConstructor(ctx, f, p); JS_SetClassProto(ctx, class_id(i), p); JS_DefinePropertyValueStr(ctx, o, classes[i].name, f, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    }
    return o;
}

/* before an object of a Temporal class is made without a constructor (as by
   Date.prototype.toTemporalInstant): the prototypes, through the global Temporal if it is
   still there and was never used, or made alone if the program deleted it first */
static int temporal_ready(JSContext *ctx)
{
    JSValue p = JS_GetClassProto(ctx, class_id(0)), g, o;
    bool ready = JS_IsObject(p);
    JS_FreeValue(ctx, p);
    if (ready) return 0;
    g = JS_GetGlobalObject(ctx); o = JS_GetPropertyStr(ctx, g, "Temporal"); JS_FreeValue(ctx, g);
    if (JS_IsException(o)) return -1;
    JS_FreeValue(ctx, o);
    p = JS_GetClassProto(ctx, class_id(0)); ready = JS_IsObject(p); JS_FreeValue(ctx, p);
    if (ready) return 0;
    o = temporal_make(ctx);
    if (JS_IsException(o)) return -1;
    JS_FreeValue(ctx, o);
    return 0;
}

int JS_AddIntrinsicTemporal(JSContext *ctx, const JSTemporalHost *host)
{
    JSRuntime *rt = JS_GetRuntime(ctx); JSValue g, d, p;
    JS_SetTemporalHostOpaque(rt, host);
    for (int i = 0; i < T_COUNT; i++) {
        JSClassDef def = { classes[i].cls, .finalizer = finalize };
        if (!JS_IsRegisteredClass(rt, class_id(i)) && JS_NewClass(rt, class_id(i), &def)) return -1;
    }
    g = JS_GetGlobalObject(ctx);
    if (JS_DefinePropertyLazy(ctx, g, "Temporal", temporal_make, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)) { JS_FreeValue(ctx, g); return -1; }
    d = JS_GetPropertyStr(ctx, g, "Date"); p = JS_GetPropertyStr(ctx, d, "prototype"); if (JS_IsObject(p)) JS_SetPropertyFunctionList(ctx, p, date_funcs, countof(date_funcs));
    JS_FreeValue(ctx, p); JS_FreeValue(ctx, d); JS_FreeValue(ctx, g); return 0;
}

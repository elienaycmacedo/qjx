/* Calendars and the fields read from objects. Every calendar other than ISO is described year by year (TCalYear);
   the date arithmetic is the same for all of them. */

static const JSTemporalHost *host_of(JSContext *ctx) { return JS_GetTemporalHostOpaque(JS_GetRuntime(ctx)); }
static int range_error(JSContext *ctx, const char *m) { JS_ThrowRangeError(ctx, "%s", m); return -1; }
static int type_error(JSContext *ctx, const char *m) { JS_ThrowTypeError(ctx, "%s", m); return -1; }
static int out_of_range(JSContext *ctx) { return range_error(ctx, "date is outside the range that Temporal supports"); }

static int cal_find(JSContext *ctx, const char *s)   /* CanonicalizeCalendar; -1 with an exception */
{
    char b[32]; int i, n = (int)strlen(s);
    if (n < 32) {
        for (i = 0; i <= n; i++) b[i] = (char)lower(s[i]);
        if (!strcmp(b, "islamicc")) strcpy(b, "islamic-civil"); else if (!strcmp(b, "ethiopic-amete-alem")) strcpy(b, "ethioaa");
        for (i = 0; i < (host_of(ctx) ? TCAL_COUNT : 1); i++) if (!strcmp(b, cal_names[i])) return i;
    }
    JS_ThrowRangeError(ctx, "invalid calendar: %s", s); return -1;
}
static int cal_has_eras(int cal) { return cal != TCAL_ISO && cal != TCAL_CHINESE && cal != TCAL_DANGI; }
static int cal_gregorian(int cal) { return cal == TCAL_BUDDHIST || cal == TCAL_GREGORY || cal == TCAL_JAPANESE || cal == TCAL_ROC; }
static int cal_offset(int cal) { return cal == TCAL_BUDDHIST ? 543 : cal == TCAL_ROC ? -1911 : 0; }
static int cal_lunisolar(int cal) { return cal == TCAL_CHINESE || cal == TCAL_DANGI || cal == TCAL_HEBREW; }

/* ---------- one year of each calendar ---------- */
static int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b < 0); }
static int64_t hebrew_start(int64_t y)   /* 1 Tishri, since 1970 */
{
    int64_t m = floor_div(235 * y - 234, 19), p = 12084 + 13753 * m, d = m * 29 + floor_div(p, 25920);
    if ((3 * (d + 1)) % 7 < 0 ? (3 * (d + 1)) % 7 + 7 < 3 : (3 * (d + 1)) % 7 < 3) d++;
    return d;
}
static int64_t hebrew_new_year(int64_t y)
{
    int64_t a = hebrew_start(y - 1), b = hebrew_start(y), c = hebrew_start(y + 1); return -2092590 + b + (c - b == 356 ? 2 : b - a == 382 ? 1 : 0);
}
static int cal_year(JSContext *ctx, int cal, int64_t y, TCalYear *r)
{
    int i, n; const JSTemporalHost *h; memset(r, 0, sizeof *r); r->year = y; r->months = 12;
    for (i = 0; i < 13; i++) r->codes[i] = (uint8_t)(i + 1);
    if (y < -300000 || y > 310000) return out_of_range(ctx);
    switch (cal) {
    case TCAL_ISO: case TCAL_BUDDHIST: case TCAL_GREGORY: case TCAL_JAPANESE: case TCAL_ROC:
        y -= cal_offset(cal); r->start = date_days((TDate){ y, 1, 1 }); r->leap = leap_year(y); for (i = 0; i < 12; i++) r->len[i] = (uint8_t)month_days(y, i + 1); break;
    case TCAL_COPTIC: case TCAL_ETHIOPIC: case TCAL_ETHIOAA:
        if (cal == TCAL_ETHIOAA) y -= 5500;
        r->months = 13; r->leap = y - floor_div(y, 4) * 4 == 3; r->start = (cal == TCAL_COPTIC ? -615558 : -716367) + 365 * (y - 1) + floor_div(y, 4); for (i = 0; i < 12; i++) r->len[i] = 30; r->len[12] = (uint8_t)(5 + r->leap); break;
    case TCAL_INDIAN:
        r->leap = leap_year(y + 78); r->start = date_days((TDate){ y + 78, 3, 22 - r->leap }); for (i = 0; i < 12; i++) r->len[i] = (uint8_t)(i ? i < 6 ? 31 : 30 : 30 + r->leap); break;
    case TCAL_CIVIL: case TCAL_TBLA:
        i = (int)(14 + 11 * y - floor_div(14 + 11 * y, 30) * 30); r->leap = i < 11; r->start = (cal == TCAL_CIVIL ? -492148 : -492149) + 354 * (y - 1) + floor_div(3 + 11 * y, 30); for (i = 0; i < 12; i++) r->len[i] = (uint8_t)(30 - (i & 1)); r->len[11] += r->leap; break;
    case TCAL_HEBREW: {
        static const uint8_t code[13] = { 1, 2, 3, 4, 5, 128 + 5, 6, 7, 8, 9, 10, 11, 12 }, len[13] = { 30, 29, 30, 29, 30, 30, 29, 30, 29, 30, 29, 30, 29 };
        r->start = hebrew_new_year(y); r->days = (int)(hebrew_new_year(y + 1) - r->start); r->leap = 7 * y + 1 - floor_div(7 * y + 1, 19) * 19 < 7;
        for (i = n = 0; i < 13; i++) if (i != 5 || r->leap) { r->codes[n] = code[i]; r->len[n++] = len[i]; }
        r->months = n; n = r->days % 10; if (n == 5) r->len[1] = 30; else if (n == 3) r->len[2] = 29; return 0; }
    default:
        h = host_of(ctx); return h->cal_year(ctx, cal, y, r);
    }
    for (i = 0; i < r->months; i++) r->days += r->len[i];
    return 0;
}
/* the calendar year in which a day falls */
static int cal_year_of(JSContext *ctx, int cal, int64_t day, TCalYear *y)
{
    static const struct { double epoch, length; } about[TCAL_COUNT] = {
        [TCAL_COPTIC] = { -615558, 365.25 }, [TCAL_ETHIOPIC] = { -716367, 365.25 }, [TCAL_ETHIOAA] = { -716367 - 5500 * 365.25, 365.25 }, [TCAL_INDIAN] = { -690600, 365.2425 }, [TCAL_CIVIL] = { -492148, 354.36667 }, [TCAL_TBLA] = { -492149, 354.36667 },
        [TCAL_UMALQURA] = { -492148, 354.36667 }, [TCAL_HEBREW] = { -2092589, 365.2468 }, [TCAL_PERSIAN] = { -492268, 365.2422 }, [TCAL_CHINESE] = { -719497, 365.2425 }, [TCAL_DANGI] = { -719497, 365.2425 } };
    int64_t g = cal == TCAL_ISO || cal_gregorian(cal) ? days_date(day).y + cal_offset(cal) : 1 + (int64_t)floor((day - about[cal].epoch) / about[cal].length);
    for (;;) {
        if (cal_year(ctx, cal, g, y)) return -1;
        if (day < y->start) g--; else if (day >= y->start + y->days) g++; else return 0;
    }
}

/* ---------- eras ---------- */
static const struct { const char *name; TDate start; int first; } japanese_eras[] = { { "reiwa", { 2019, 5, 1 }, 2019 }, { "heisei", { 1989, 1, 8 }, 1989 }, { "showa", { 1926, 12, 25 }, 1926 }, { "taisho", { 1912, 7, 30 }, 1912 }, { "meiji", { 1873, 1, 1 }, 1868 } };
static void cal_era(int cal, TDate iso, TCal *c)
{
    int64_t y = c->year; c->era = NULL; c->era_year = y;
    switch (cal) {
    case TCAL_JAPANESE:
        for (int i = 0; i < 5; i++) if (date_cmp(iso, japanese_eras[i].start) >= 0) { c->era = japanese_eras[i].name; c->era_year = iso.y - japanese_eras[i].first + 1; return; }
        /* fall through */
    case TCAL_GREGORY: c->era = y > 0 ? "ce" : "bce"; if (y <= 0) c->era_year = 1 - y; break;
    case TCAL_ROC: c->era = y > 0 ? "roc" : "broc"; if (y <= 0) c->era_year = 1 - y; break;
    case TCAL_CIVIL: case TCAL_TBLA: case TCAL_UMALQURA: c->era = y > 0 ? "ah" : "bh"; if (y <= 0) c->era_year = 1 - y; break;
    case TCAL_BUDDHIST: c->era = "be"; break;
    case TCAL_COPTIC: case TCAL_HEBREW: c->era = "am"; break;
    case TCAL_ETHIOPIC: c->era = y > 0 ? "am" : "aa"; if (y <= 0) c->era_year = y + 5500; break;
    case TCAL_ETHIOAA: c->era = "aa"; break;
    case TCAL_INDIAN: c->era = "shaka"; break;
    case TCAL_PERSIAN: c->era = "ap"; break;
    }
}
static int era_year(JSContext *ctx, int cal, const char *era, double y, double *out)   /* CalendarDateArithmeticYearForEraYear */
{
#define E(s) !strcmp(era, s)
    switch (cal) {
    case TCAL_JAPANESE:
        for (int i = 0; i < 5; i++) if (E(japanese_eras[i].name)) { *out = y + japanese_eras[i].first - 1; return 0; }
        /* fall through */
    case TCAL_GREGORY: if (E("ce") || E("ad")) { *out = y; return 0; } if (E("bce") || E("bc")) { *out = 1 - y; return 0; } break;
    case TCAL_ROC: if (E("roc") || E("minguo")) { *out = y; return 0; } if (E("broc") || E("before-roc")) { *out = 1 - y; return 0; } break;
    case TCAL_CIVIL: case TCAL_TBLA: case TCAL_UMALQURA: if (E("ah")) { *out = y; return 0; } if (E("bh")) { *out = 1 - y; return 0; } break;
    case TCAL_BUDDHIST: if (E("be")) { *out = y; return 0; } break;
    case TCAL_COPTIC: case TCAL_HEBREW: if (E("am")) { *out = y; return 0; } break;
    case TCAL_ETHIOPIC: if (E("am") || E("incar")) { *out = y; return 0; } if (E("aa") || E("mundi")) { *out = y - 5500; return 0; } break;
    case TCAL_ETHIOAA: if (E("aa") || E("mundi")) { *out = y; return 0; } break;
    case TCAL_INDIAN: if (E("shaka") || E("saka")) { *out = y; return 0; } break;
    case TCAL_PERSIAN: if (E("ap")) { *out = y; return 0; } break;
    }
#undef E
    JS_ThrowRangeError(ctx, "invalid era for calendar %s: %s", cal_names[cal], era); return -1;
}

/* ---------- from ISO to the calendar and back ---------- */
static int cal_from_iso(JSContext *ctx, int cal, TDate d, TCal *c)
{
    TCalYear y; int64_t n = date_days(d); int i;
    if (cal_year_of(ctx, cal, n, &y)) return -1;
    c->year = y.year; n -= y.start; c->doy = (int)n + 1; for (i = 0; n >= y.len[i]; i++) n -= y.len[i];
    c->month = i + 1; c->day = (int)n + 1; c->code = y.codes[i] & 127; c->leap = y.codes[i] >> 7; c->dim = y.len[i]; c->diy = y.days; c->miy = y.months; c->in_leap = y.leap; cal_era(cal, d, c);
    if (cal == TCAL_HEBREW || cal == TCAL_CHINESE || cal == TCAL_DANGI) c->in_leap = y.months == 13;
    return 0;
}
static int64_t year_day(const TCalYear *y, int month, int day) { int64_t n = y->start + day - 1; for (int i = 0; i < month - 1; i++) n += y->len[i]; return n; }
static int day_to_iso(JSContext *ctx, int64_t n, TDate *d)
{
    if (n > MAX_DAYS || n < -MAX_DAYS - 1) return out_of_range(ctx);
    *d = days_date(n); return 0;
}
/* The position of the monthCode in the year; if it does not exist there, -1 (reject) or the neighboring month. */
static int code_month(int cal, const TCalYear *y, int code, int leap, int reject)
{
    int i, near = 1;
    for (i = 0; i < y->months; i++) { if (y->codes[i] == code + (leap ? 128 : 0)) return i + 1; if (y->codes[i] == (cal == TCAL_HEBREW ? code + 1 : code)) near = i + 1; }
    return reject ? -1 : near;
}
static int code_valid(int cal, int code, int leap)
{
    if (leap) return cal == TCAL_HEBREW ? code == 5 : (cal == TCAL_CHINESE || cal == TCAL_DANGI) && code >= 1 && code <= 12;
    return code >= 1 && code <= (cal == TCAL_COPTIC || cal == TCAL_ETHIOPIC || cal == TCAL_ETHIOAA ? 13 : 12);
}

/* ---------- arithmetic ---------- */
/* Moves 'months' months from a month of y. */
static int add_months(JSContext *ctx, int cal, TCalYear *y, int *month, int64_t months)
{
    int64_t m = *month + months;
    if (months > 8000000 || months < -8000000) return out_of_range(ctx);
    if (!cal_lunisolar(cal)) { int64_t k = floor_div(m - 1, y->months); *month = (int)(m - k * y->months); return k ? cal_year(ctx, cal, y->year + k, y) : 0; }
    while (m > y->months) { m -= y->months; if (cal_year(ctx, cal, y->year + 1, y)) return -1; }
    while (m < 1) { if (cal_year(ctx, cal, y->year - 1, y)) return -1; m += y->months; }
    *month = (int)m; return 0;
}
static int cal_add(JSContext *ctx, int cal, TDate d, const double *dur, int reject, TDate *out)   /* CalendarDateAdd; dur: years, months, weeks, days */
{
    int64_t n; double k = dur[2] * 7 + dur[3];
    if (fabs(dur[0]) > 600000 || fabs(dur[1]) > 8000000 || fabs(k) > 3e8) return out_of_range(ctx);
    if (cal == TCAL_ISO || !(dur[0] || dur[1])) {
        TDate t = d; if (dur[0] || dur[1]) { t = month_balance(d.y + (int64_t)dur[0], d.m + (int64_t)dur[1]); t.d = d.d; if (date_regulate(&t, reject)) return range_error(ctx, "day does not exist in the resulting month"); }
        n = date_days(t);
    } else {
        TCal c; TCalYear y; int m, day;
        if (cal_from_iso(ctx, cal, d, &c) || cal_year(ctx, cal, c.year + (int64_t)dur[0], &y)) return -1;
        m = code_month(cal, &y, c.code, c.leap, reject); if (m < 0) return range_error(ctx, "month does not exist in the resulting year");
        if (add_months(ctx, cal, &y, &m, (int64_t)dur[1])) return -1;
        day = c.day; if (day > y.len[m - 1]) { if (reject) return range_error(ctx, "day does not exist in the resulting month"); day = y.len[m - 1]; }
        n = year_day(&y, m, day);
    }
    return day_to_iso(ctx, n + (int64_t)k, out);
}
/* has (year, month, day) gone past date c, moving in the direction of sign? */
static int surpasses(int sign, int64_t y, int code, int leap, int day, const TCal *c)
{
    int64_t a = y != c->year ? y - c->year : code != c->code ? code - c->code : leap != c->leap ? leap - c->leap : day - c->day; return sign > 0 ? a > 0 : a < 0;
}
static int cal_until(JSContext *ctx, int cal, TDate a, TDate b, int largest, double *dur)   /* CalendarDateUntil */
{
    int sign = date_cmp(b, a); int64_t years = 0, months = 0, weeks = 0, days; TDate t;
    dur[0] = dur[1] = dur[2] = dur[3] = 0; if (!sign) return 0;
    if (largest <= U_MONTH) {
        if (cal == TCAL_ISO) {
            months = (b.y - a.y) * 12 + b.m - a.m; if (sign > 0 ? a.d > b.d : a.d < b.d) months -= sign;
            if (largest == U_YEAR) { years = months / 12; months %= 12; }
        } else {
            TCal c, e; TCalYear y, z; int m, k;
            if (cal_from_iso(ctx, cal, a, &c) || cal_from_iso(ctx, cal, b, &e)) return -1;
            if (largest == U_YEAR) { years = e.year - c.year; if (years) { if (cal_year(ctx, cal, e.year, &y)) return -1; k = y.codes[code_month(cal, &y, c.code, c.leap, 0) - 1]; if (surpasses(sign, e.year, c.code, c.leap, c.day, &e) || surpasses(sign, e.year, k & 127, k >> 7, c.day, &e)) years -= sign; }   /* with the requested month and with the one the year has */ }
            if (cal_year(ctx, cal, c.year + years, &y)) return -1;
            m = code_month(cal, &y, c.code, c.leap, 0);
            /* how many months are left, counting by the position in the year, and then the adjustment */
            z = y; k = m; months = e.month - m;
            if (!cal_lunisolar(cal)) months += (e.year - y.year) * y.months;
            else { while (z.year < e.year) { months += z.months; if (cal_year(ctx, cal, z.year + 1, &z)) return -1; } while (z.year > e.year) { if (cal_year(ctx, cal, z.year - 1, &z)) return -1; months -= z.months; } }
            for (; months * sign > 0; months -= sign) { z = y; k = m; if (add_months(ctx, cal, &z, &k, months)) return -1; if (!surpasses(sign, z.year, z.codes[k - 1] & 127, z.codes[k - 1] >> 7, c.day, &e)) break; }
            if (months * sign < 0) months = 0;
        }
    }
    dur[0] = (double)years; dur[1] = (double)months; if (cal_add(ctx, cal, a, dur, 0, &t)) return -1;
    days = date_days(b) - date_days(t); if (largest == U_WEEK) { weeks = days / 7; days %= 7; }
    dur[2] = (double)weeks; dur[3] = (double)days; return 0;
}

/* ---------- fields ---------- */
/* In alphabetical order, which is the order in which they are read. */
enum { F_DAY = 1, F_ERA = 2, F_ERA_YEAR = 4, F_HOUR = 8, F_US = 16, F_MS = 32, F_MINUTE = 64, F_MONTH = 128, F_CODE = 256, F_NS = 512, F_OFFSET = 1024, F_SECOND = 2048, F_ZONE = 4096, F_YEAR = 8192,
    F_DATE = F_DAY | F_MONTH | F_CODE | F_YEAR, F_TIME = F_HOUR | F_MINUTE | F_SECOND | F_MS | F_US | F_NS };
static const char *const field_names[] = { "day", "era", "eraYear", "hour", "microsecond", "millisecond", "minute", "month", "monthCode", "nanosecond", "offset", "second", "timeZone", "year" };
typedef struct { int has; double day, era_year, month, year; double time[6]; int code, leap; char era[24]; int64_t offset; char zone[ZONE_MAX]; } Fields;

static int to_integer(JSContext *ctx, JSValueConst v, const char *name, double *out)   /* ToIntegerWithTruncation */
{
    double d; if (JS_ToFloat64(ctx, &d, v)) return -1;
    if (!isfinite(d)) { JS_ThrowRangeError(ctx, "%s must be a finite number", name); return -1; }
    *out = trunc(d) + 0.0; return 0;
}
static const char *to_text(JSContext *ctx, JSValueConst v, const char *name)   /* ToPrimitiveAndRequireString */
{
    JSValue p = JS_ToPrimitiveString(ctx, v); const char *s = NULL; size_t n;
    if (JS_IsException(p)) return NULL;
    if (!JS_IsString(p)) JS_ThrowTypeError(ctx, "%s must be a string", name);
    else if ((s = JS_ToCStringLen(ctx, &n, p)) && strlen(s) != n) { JS_FreeCString(ctx, s); s = NULL; JS_ThrowRangeError(ctx, "invalid %s", name); }
    JS_FreeValue(ctx, p); return s;
}
static int zone_from_value(JSContext *ctx, JSValueConst v, char *out);
static int read_fields(JSContext *ctx, int cal, JSValueConst o, int mask, int required, int partial, Fields *f)   /* PrepareCalendarFields */
{
    static const uint8_t time_at[] = { 0, 0, 0, 0, 4, 3, 1, 0, 0, 5, 0, 2 }; int any = 0;
    memset(f, 0, sizeof *f); if ((mask & F_YEAR) && cal_has_eras(cal)) mask |= F_ERA | F_ERA_YEAR;
    for (int i = 0; i < 14; i++) {
        int bit = 1 << i, err = 0; const char *name = field_names[i], *s; JSValue v; double d;
        if (!(mask & bit)) continue;
        v = JS_GetPropertyStr(ctx, o, name); if (JS_IsException(v)) return -1;
        if (JS_IsUndefined(v)) {
            if (!partial && (required & bit)) { JS_ThrowTypeError(ctx, "%s is required", name); return -1; }
            if (!partial && (bit & F_TIME)) f->has |= bit;
            continue;
        }
        any = 1; f->has |= bit;
        if (bit == F_ERA) { if ((s = JS_ToCString(ctx, v))) { snprintf(f->era, sizeof f->era, "%s", s); JS_FreeCString(ctx, s); } else err = -1; }
        else if (bit == F_CODE) {
            if (!(s = to_text(ctx, v, name))) err = -1;
            else {
                int n = (int)strlen(s); if (s[0] != 'M' || !digit(s[1]) || !digit(s[2]) || n > 4 || (n == 4 && s[3] != 'L') || (n == 3 && s[1] == '0' && s[2] == '0')) { JS_ThrowRangeError(ctx, "invalid month code: %s", s); err = -1; }
                else { f->code = (s[1] - '0') * 10 + s[2] - '0'; f->leap = n == 4; }
                JS_FreeCString(ctx, s);
            }
        } else if (bit == F_OFFSET) {
            if (!(s = to_text(ctx, v, name))) err = -1;
            else { const char *p = s; int seconds; if (!parse_offset(&p, &f->offset, &seconds) || *p) { JS_ThrowRangeError(ctx, "invalid offset: %s", s); err = -1; } JS_FreeCString(ctx, s); }
        } else if (bit == F_ZONE) err = zone_from_value(ctx, v, f->zone);
        else if (!(err = to_integer(ctx, v, name, &d))) {
            if (bit & (F_DAY | F_MONTH) && d <= 0) { JS_ThrowRangeError(ctx, "%s must be positive", name); err = -1; }
            else if (bit == F_DAY) f->day = d; else if (bit == F_MONTH) f->month = d; else if (bit == F_YEAR) f->year = d; else if (bit == F_ERA_YEAR) f->era_year = d; else f->time[time_at[i]] = d;
        }
        JS_FreeValue(ctx, v); if (err) return -1;
    }
    if (partial && !any) return type_error(ctx, "object has none of the expected properties");
    return 0;
}
static int regulate_time(JSContext *ctx, const double *t, int reject, TTime *out)
{
    static const int max[] = { 23, 59, 59, 999, 999, 999 }; int v[6];
    for (int i = 0; i < 6; i++) {
        if (t[i] < 0 || t[i] > max[i]) { if (reject) return range_error(ctx, "time is out of range"); v[i] = t[i] < 0 ? 0 : max[i]; } else v[i] = (int)t[i];
    }
    *out = (TTime){ v[0], v[1], v[2], v[3], v[4], v[5] }; return 0;
}
static double clamp(double d, double max) { return d > max ? max : d < -max ? -max : d; }
static int64_t clamp_year(double y) { return (int64_t)(fabs(y) > 1e6 ? fmod(y, 400) + (y < 0 ? -1e6 : 1e6) : y); }   /* out of range, but with the same leap years */
enum { K_DATE, K_YEARMONTH, K_MONTHDAY };
static int resolve_fields(JSContext *ctx, int cal, Fields *f, int kind)   /* CalendarResolveFields, except what depends on the year */
{
    if (cal_has_eras(cal) && kind != K_MONTHDAY || (cal_has_eras(cal) && f->has & (F_ERA | F_ERA_YEAR | F_YEAR))) {
        if (!(f->has & F_ERA) != !(f->has & F_ERA_YEAR)) return type_error(ctx, "era and eraYear must be given together");
    }
    if (kind != K_MONTHDAY && !(f->has & (F_YEAR | F_ERA))) return type_error(ctx, "year is required");
    if (kind != K_YEARMONTH && !(f->has & F_DAY)) return type_error(ctx, "day is required");
    if (!(f->has & (F_MONTH | F_CODE))) return type_error(ctx, "month or monthCode is required");
    if (kind == K_MONTHDAY && cal != TCAL_ISO && f->has & F_MONTH && !(f->has & (F_YEAR | F_ERA))) return type_error(ctx, "monthCode alone, without month, is required when there is no year");
    if (f->has & F_ERA) {
        double y; if (era_year(ctx, cal, f->era, f->era_year, &y)) return -1;
        if (f->has & F_YEAR && f->year != y) return range_error(ctx, "year does not match era and eraYear");
        f->year = y; f->has |= F_YEAR;
    }
    if (f->has & F_CODE && !code_valid(cal, f->code, f->leap)) return range_error(ctx, "month code does not exist in this calendar");
    if (cal == TCAL_ISO || !cal_lunisolar(cal)) {
        if (f->has & F_CODE) { if (f->has & F_MONTH && f->month != f->code) return range_error(ctx, "month and monthCode do not match"); f->month = f->code; }
    }
    return 0;
}
static int cal_locate(JSContext *ctx, int cal, Fields *f, int reject, TCalYear *y, int *month, int *day)   /* the requested day, within the calendar year */
{
    int m; double d = f->has & F_DAY ? f->day : 1;
    if (cal_year(ctx, cal, clamp_year(f->year), y)) return -1;
    if (f->has & F_CODE) {
        m = code_month(cal, y, f->code, f->leap, reject); if (m < 0) return range_error(ctx, "month does not exist in this year");
        if (f->has & F_MONTH && f->month != m) return range_error(ctx, "month and monthCode do not match");
    } else { m = (int)clamp(f->month, 100); if (m > y->months) { if (reject) return range_error(ctx, "month is out of range"); m = y->months; } }
    if (d > y->len[m - 1]) { if (reject) return range_error(ctx, "day is out of range"); d = y->len[m - 1]; }
    *month = m; *day = (int)d; return 0;
}
static int date_from_fields(JSContext *ctx, int cal, Fields *f, int reject, TDate *out)
{
    TCalYear y; int m, d;
    if (resolve_fields(ctx, cal, f, K_DATE)) return -1;
    if (cal == TCAL_ISO) {
        TDate t = { clamp_year(f->year), (int)clamp(f->month, 100), (int)clamp(f->day, 100) }; if (date_regulate(&t, reject)) return range_error(ctx, "date does not exist");
        *out = t; return date_valid(t) ? 0 : out_of_range(ctx);
    }
    if (cal_locate(ctx, cal, f, reject, &y, &m, &d)) return -1;
    return day_to_iso(ctx, year_day(&y, m, d), out);
}
static int yearmonth_from_fields(JSContext *ctx, int cal, Fields *f, int reject, TDate *out)
{
    TCalYear y; int m, d;
    if (resolve_fields(ctx, cal, f, K_YEARMONTH)) return -1;
    if (cal == TCAL_ISO) { TDate t = { clamp_year(f->year), (int)clamp(f->month, 100), 1 }; if (date_regulate(&t, reject)) return range_error(ctx, "month does not exist"); *out = t; }
    else { f->has &= ~F_DAY; if (cal_locate(ctx, cal, f, reject, &y, &m, &d)) return -1; *out = days_date(year_day(&y, m, 1)); }
    return yearmonth_valid(*out) ? 0 : out_of_range(ctx);
}
/* CalendarMonthDayToISOReferenceDate: the last year in which the day exists, up to the end of ISO 1972. */
static int monthday_from_fields(JSContext *ctx, int cal, Fields *f, int reject, TDate *out)
{
    TCalYear y; int m, d, i, code, leap; int64_t n, top = date_days((TDate){ 1972, 12, 31 });
    if (resolve_fields(ctx, cal, f, K_MONTHDAY)) return -1;
    if (cal == TCAL_ISO) { TDate t = { f->has & F_YEAR ? clamp_year(f->year) : 1972, (int)clamp(f->month, 100), (int)clamp(f->day, 100) }; if (date_regulate(&t, reject)) return range_error(ctx, "day does not exist"); t.y = 1972; *out = t; return 0; }
    if (f->has & F_YEAR) {
        if (cal_locate(ctx, cal, f, reject, &y, &m, &d) || day_to_iso(ctx, year_day(&y, m, d), out)) return -1;
        code = y.codes[m - 1] & 127; leap = y.codes[m - 1] >> 7;
    } else { code = f->code; leap = f->leap; d = (int)clamp(f->day, 100); }
    if (leap && cal != TCAL_HEBREW) {   /* the ECMA-402 table of reference years: some leap months never occur, or never with 30 days */
        if (code == 1 || code == 12 || (d > 29 && (code < 3 || code > 7))) { if (reject) return range_error(ctx, "day does not exist in this month"); leap = 0; }
        else if (code > 8) top = date_days((TDate){ 2034, 12, 31 });
    }
    if (cal_year_of(ctx, cal, top, &y)) return -1;
    for (int day = d; ; ) {   /* the largest day of the month among the possible years */
        TCalYear z = y; int longest = 0;
        for (i = 0; i < 300; i++) {
            if ((m = code_month(cal, &z, code, leap, 1)) > 0) {
                if (z.len[m - 1] > longest) longest = z.len[m - 1];
                if (day <= z.len[m - 1] && (n = year_day(&z, m, day)) <= top) { *out = days_date(n); return 0; }
            }
            if (longest && i > 30 && !cal_lunisolar(cal)) break;
            if (cal_year(ctx, cal, z.year - 1, &z)) return -1;
        }
        if (reject) return range_error(ctx, "day does not exist in this month");
        if (!longest) { leap = 0; if (cal == TCAL_HEBREW) code++; continue; }
        if (day <= longest) return out_of_range(ctx);
        day = longest;
    }
}
/* ISODateToFields */
static int fields_from_iso(JSContext *ctx, int cal, TDate d, int kind, Fields *f)
{
    TCal c; memset(f, 0, sizeof *f);
    if (cal_from_iso(ctx, cal, d, &c)) return -1;
    f->has = F_CODE; f->code = c.code; f->leap = c.leap; if (kind != K_YEARMONTH) { f->has |= F_DAY; f->day = c.day; } if (kind != K_MONTHDAY) { f->has |= F_YEAR; f->year = (double)c.year; }
    return 0;
}
static void merge_fields(int cal, Fields *f, const Fields *with)   /* CalendarMergeFields */
{
    int h = with->has;
    if (h & (F_MONTH | F_CODE)) f->has &= ~(F_MONTH | F_CODE);
    if (h & (F_YEAR | F_ERA | F_ERA_YEAR)) f->has &= ~(F_YEAR | F_ERA | F_ERA_YEAR);
    f->has |= h;
    if (h & F_DAY) f->day = with->day; if (h & F_MONTH) f->month = with->month; if (h & F_CODE) { f->code = with->code; f->leap = with->leap; }
    if (h & F_YEAR) f->year = with->year; if (h & F_ERA) memcpy(f->era, with->era, sizeof f->era); if (h & F_ERA_YEAR) f->era_year = with->era_year;
    if (h & F_OFFSET) f->offset = with->offset;
    for (int i = 0; i < 6; i++) { static const int bits[] = { F_HOUR, F_MINUTE, F_SECOND, F_MS, F_US, F_NS }; if (h & bits[i]) f->time[i] = with->time[i]; }
}

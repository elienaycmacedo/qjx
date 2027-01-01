// What Temporal asks of ICU: time zones and the calendars that are not plain arithmetic (Chinese, Korean, Persian and Umm al-Qura).
// All kept in the runtime, next to the local time zone.
#include "quicktemporal.h"
#include "quickintl_chinese.h"
#define YEAR_CACHE 512   /* per calendar; finding a Chinese PlainMonthDay goes through many years */
typedef struct {
    struct { char id[64]; UCalendar *c; double from, to; int offset; } zone[4];
    struct { UCalendar *c; TCalYear *years; } cal[TCAL_COUNT];   /* years[year % YEAR_CACHE] */
    struct ZoneName { char *id, *iana; } *names; int count;   /* the zone names, in alphabetical order */
    unsigned next; const char *zoned;   /* zoned: the zone of the ZonedDateTime in toLocaleString */
} TemporalData;
static TemporalData *temporal_data(JSContext *ctx);
static void temporal_free(TemporalData *t)
{
    for (int i = 0; i < 4; i++) if (t->zone[i].c) ucal_close(t->zone[i].c);
    for (int i = 0; i < t->count; i++) { free(t->names[i].id); free(t->names[i].iana); }
    free(t->names); for (int i = 0; i < TCAL_COUNT; i++) { free(t->cal[i].years); if (t->cal[i].c) ucal_close(t->cal[i].c); }
}
static int temporal_error(JSContext *ctx, UErrorCode e) { JS_FreeValue(ctx, icu_error(ctx, e)); return -1; }

static UCalendar *temporal_calendar(const char *zone, const char *id, UErrorCode *e)
{
    UChar u[80]; UCalendar *c; int n = (int)strlen(zone); u_charsToUChars(zone, u, n + 1); c = ucal_open(u, n, id, UCAL_DEFAULT, e); if (c) ucal_setGregorianChange(c, -8.65e15, &(UErrorCode){ U_ZERO_ERROR }); return c;
}
static int temporal_zone(JSContext *ctx, const char *id, double ms)   /* the position of the zone, with the span of ms prepared; -1 with an exception */
{
    TemporalData *t = temporal_data(ctx); UErrorCode e = U_ZERO_ERROR; UDate d; int i;
    for (i = 0; i < 4 && !(t->zone[i].c && !strcmp(t->zone[i].id, id)); i++) ;
    if (i == 4) {
        i = t->next++ % 4; if (t->zone[i].c) ucal_close(t->zone[i].c);
        t->zone[i].from = t->zone[i].to = 0; snprintf(t->zone[i].id, 64, "%s", id); t->zone[i].c = temporal_calendar(id, "en@calendar=gregorian", &e);
    }
    if (U_SUCCESS(e) && !(ms >= t->zone[i].from && ms < t->zone[i].to)) {
        UCalendar *c = t->zone[i].c; ucal_setMillis(c, ms, &e); t->zone[i].offset = ucal_get(c, UCAL_DST_OFFSET, &e) + ucal_get(c, UCAL_ZONE_OFFSET, &e);
        t->zone[i].from = ucal_getTimeZoneTransitionDate(c, UCAL_TZ_TRANSITION_PREVIOUS_INCLUSIVE, &d, &e) ? d : -1e17; t->zone[i].to = ucal_getTimeZoneTransitionDate(c, UCAL_TZ_TRANSITION_NEXT, &d, &e) ? d : 1e17;
    }
    if (U_FAILURE(e)) { t->zone[i].from = t->zone[i].to = 0; return temporal_error(ctx, e); }
    return i;
}
static int temporal_offset(JSContext *ctx, const char *id, int64_t ms, int64_t *offset)
{
    int i = temporal_zone(ctx, id, (double)ms); if (i < 0) return -1; *offset = temporal_data(ctx)->zone[i].offset; return 0;
}
static int temporal_transition(JSContext *ctx, const char *id, int64_t ms, int next, int64_t *out)   /* skips changes of name or rule only */
{
    TemporalData *t = temporal_data(ctx); double at = (double)ms - !next; int64_t before, after;
    for (;;) {
        int i = temporal_zone(ctx, id, at); if (i < 0) return -1;
        at = next ? t->zone[i].to : t->zone[i].from; if (fabs(at) > 8.65e15) return 0;
        if (temporal_offset(ctx, id, (int64_t)at - 1, &before) || temporal_offset(ctx, id, (int64_t)at, &after)) return -1;
        if (before != after) { *out = (int64_t)at; return 1; }
        if (!next) at--;
    }
}
static int zone_order(const void *a, const void *b)
{
    const char *s = ((const struct ZoneName *)a)->id, *t = ((const struct ZoneName *)b)->id; int x, y; do { x = *s++; y = *t++; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; } while (x && x == y); return x - y;
}
static struct ZoneName *zone_entry(JSContext *ctx, const char *name)   /* NULL if it does not exist */
{
    TemporalData *t = temporal_data(ctx); struct ZoneName key = { (char *)name };
    if (!t->names) {
        UErrorCode e = U_ZERO_ERROR; UEnumeration *u = ucal_openTimeZoneIDEnumeration(UCAL_ZONE_TYPE_ANY, NULL, NULL, &e); const char *z; int n = uenum_count(u, &e);
        if (U_SUCCESS(e) && (t->names = calloc(n + 1, sizeof *t->names))) while (t->count < n && (z = uenum_next(u, NULL, &e))) if (zone_listed(z) && (t->names[t->count].id = strdup(z))) t->count++;
        if (u) uenum_close(u); if (t->names) qsort(t->names, t->count, sizeof *t->names, zone_order);
    }
    return t->names ? bsearch(&key, t->names, t->count, sizeof *t->names, zone_order) : NULL;
}
static int temporal_find(JSContext *ctx, const char *name, char *out)
{
    struct ZoneName *z = strlen(name) < 64 ? zone_entry(ctx, name) : NULL; if (z) strcpy(out, z->id); return z != NULL;
}
static const char *temporal_primary(JSContext *ctx, const char *id)
{
    /* Since tzdata 2024b these are links, which CLDR, and so ICU, still keeps as zones of their own.
       (CST6CDT, EST5EDT, MST7MDT and PST8PDT were links too, and are zones again since 2026d.) */
    static const char *const links[][2] = { { "EST", "America/Panama" }, { "MST", "America/Phoenix" }, { "HST", "Pacific/Honolulu" } };
    struct ZoneName *z = zone_entry(ctx, id); char b[64]; if (!z) return id;
    if (!z->iana) {
        zone_name(id, b); for (size_t i = 0; i < sizeof links / sizeof *links; i++) if (!strcmp(b, links[i][0])) { strcpy(b, links[i][1]); break; }
        z->iana = strdup(b);
    }
    return z->iana ? z->iana : id;
}
static int temporal_same(JSContext *ctx, const char *a, const char *b) { return !strcmp(temporal_primary(ctx, a), temporal_primary(ctx, b)); }
static void temporal_default(JSContext *ctx, char *out) { char icu[64]; zone_default(ctx, out, icu); }

/* Far from today no astronomy holds, and ICU gives up: mean months, with the year starting on the first new moon since January 21. */
#define LUNAR_LIMIT 10000
static int64_t lunar_day(int64_t n) { int64_t a = n * 765433 + 19700; return 10962 + (a >= 0 ? a : a - 25919) / 25920; }
static int64_t lunar_first(int64_t year)   /* the number of the first month */
{
    int64_t day = date_days((TDate){ year, 1, 21 }), n = (int64_t)floor((day - 10962) / 29.530594) - 1; while (lunar_day(n) < day) n++; return n;
}
static int temporal_year(JSContext *ctx, int cal, int64_t year, TCalYear *out);
/* A year of chinese_years: its months in order, the leap month coded as the month before it. */
static void chinese_year(int64_t year, TCalYear *y)
{
    uint32_t v = chinese_years[year - CHINESE_FIRST]; int leap = (int)(v >> 13 & 15);
    y->months = 12 + (leap != 0); y->leap = leap != 0; y->start = date_days((TDate){ year, 1, 1 }) + (int64_t)(v >> 17);
    for (int i = 0; i < y->months; i++) {
        y->len[i] = (uint8_t)(29 + (v >> i & 1)); y->days += y->len[i];
        y->codes[i] = (uint8_t)(!leap || i + 1 < leap ? i + 1 : i + 1 == leap ? 128 + leap - 1 : i);
    }
}
static int lunar_year(JSContext *ctx, int cal, int64_t year, TCalYear *y)
{
    int64_t n = lunar_first(year); TCalYear next; y->months = (int)(lunar_first(year + 1) - n); y->start = lunar_day(n); y->leap = y->months == 13;
    for (int i = 0; i < y->months; i++) { y->len[i] = (uint8_t)(lunar_day(n + i + 1) - lunar_day(n + i)); y->codes[i] = (uint8_t)(!y->leap || i < 6 ? i + 1 : i == 6 ? 128 + 6 : i); y->days += y->len[i]; }
    if (year == -LUNAR_LIMIT - 1) { if (temporal_year(ctx, cal, year + 1, &next)) return -1; n = next.start - y->start - y->days; y->len[y->months - 1] += (int)n; y->days += (int)n; }
    return 0;
}
static int temporal_year(JSContext *ctx, int cal, int64_t year, TCalYear *out)
{
    static const char *const ids[TCAL_COUNT] = { [TCAL_CHINESE] = "en@calendar=chinese", [TCAL_DANGI] = "en@calendar=dangi", [TCAL_UMALQURA] = "en@calendar=islamic-umalqura", [TCAL_PERSIAN] = "en@calendar=persian" };
    TemporalData *t = temporal_data(ctx); UCalendar *c = t->cal[cal].c; TCalYear *y; UErrorCode e = U_ZERO_ERROR; int i; int64_t day, first; const int lunar = cal == TCAL_CHINESE || cal == TCAL_DANGI;
    if (!t->cal[cal].years && !(t->cal[cal].years = calloc(YEAR_CACHE, sizeof(TCalYear)))) { JS_ThrowOutOfMemory(ctx); return -1; }
    y = &t->cal[cal].years[year & (YEAR_CACHE - 1)]; if (y->months && y->year == year) { *out = *y; return 0; }
    if (cal == TCAL_CHINESE && year >= CHINESE_FIRST && year <= CHINESE_LAST) { memset(out, 0, sizeof *out); out->year = year; chinese_year(year, out); *y = *out; return 0; }
    if (lunar && (year > LUNAR_LIMIT || year < -LUNAR_LIMIT)) { memset(out, 0, sizeof *out); out->year = year; if (lunar_year(ctx, cal, year, out)) return -1; *y = *out; return 0; }
    if (!c) { c = t->cal[cal].c = temporal_calendar("UTC", ids[cal], &e); if (U_FAILURE(e)) return temporal_error(ctx, e); }
    memset(y, 0, sizeof *y); y->year = year;
    if (lunar) {
        int64_t middle = date_days((TDate){ year, 7, 1 });
        ucal_setMillis(c, middle * 864e5, &e); day = first = middle - ucal_get(c, UCAL_DAY_OF_YEAR, &e) + 1;
        for (i = 0; i < 13; i++) {
            int m, leap, n; ucal_setMillis(c, day * 864e5, &e); m = ucal_get(c, UCAL_MONTH, &e); leap = ucal_get(c, UCAL_IS_LEAP_MONTH, &e); if (U_FAILURE(e) || (i && !m && !leap)) break;
            ucal_setMillis(c, (day + 29) * 864e5, &e); n = 29 + (ucal_get(c, UCAL_DATE, &e) == 30); y->codes[i] = (uint8_t)(m + 1 + (leap ? 128 : 0)); y->len[i] = (uint8_t)n; day += n;
        }
        y->months = i; y->start = first; y->days = (int)(day - first); y->leap = i == 13;
        if (year == LUNAR_LIMIT) { int gap = (int)(lunar_day(lunar_first(year + 1)) - day); y->len[i - 1] += gap; y->days += gap; }
    } else {
        for (i = 0; i < 13; i++) {
            ucal_clear(c); ucal_set(c, UCAL_EXTENDED_YEAR, (int32_t)year + (i == 12)); ucal_set(c, UCAL_MONTH, i % 12); ucal_set(c, UCAL_DATE, 1);
            first = (int64_t)floor(ucal_getMillis(c, &e) / 864e5); if (i) { y->len[i - 1] = (uint8_t)(first - day); y->codes[i - 1] = (uint8_t)i; } else y->start = first;
            day = first;
        }
        y->months = 12; y->days = (int)(day - y->start); y->leap = y->days == (cal == TCAL_PERSIAN ? 366 : 355);
    }
    if (U_FAILURE(e)) { y->months = 0; return temporal_error(ctx, e); }
    *out = *y; return 0;
}
static const Temporal *temporal_of(JSValueConst v) { int id = (int)JS_GetClassID(v) - (int)JS_GetTemporalClassID(); return id >= 0 && id < T_COUNT ? JS_GetOpaque(v, JS_GetTemporalClassID() + id) : NULL; }
static JSValue temporal_locale_string(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a);
static JSValue temporal_locale_lazy(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a);   /* quickintl.c: Intl made first */
static const JSTemporalHost temporal_host = { temporal_find, temporal_same, temporal_offset, temporal_transition, temporal_default, temporal_year, temporal_locale_lazy };
const JSTemporalHost *JS_GetIntlTemporalHost(void) { return &temporal_host; }

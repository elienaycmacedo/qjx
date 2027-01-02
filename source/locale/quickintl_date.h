/* Intl.DateTimeFormat and the toLocale*String methods of Date. */
#include "unicode/udat.h"
#include "unicode/udateintervalformat.h"
#include "unicode/ufieldpositer.h"

/* ---------- time zones ---------- */
/* The name as the IANA writes it, or "+hh:mm"; in icu, as ICU understands it. */
static int zone_listed(const char *s)   /* is the ICU name also an IANA one? */
{
    static const char iana[] = "CET|EET|EST|GMT|HST|MET|MST|PRC|ROC|ROK|UCT|UTC|WET";   /* the other three-letter names are ICU only */
    return !(strlen(s) == 3 && enum_find(iana, s, 3) < 0) && strncmp(s, "SystemV/", 8) && strcmp(s, "Etc/Unknown");
}
static int zone_find(const char *s, char *out, char *icu)   /* both of 64 */
{
    UErrorCode e = U_ZERO_ERROR; UEnumeration *u; const char *z; int found = 0;
    if (*s == '+' || *s == '-') {
        const char *p = s + 1; int n = (int)strlen(p), h, m = 0;
        if ((n != 2 && n != 4 && n != 5) || !digit(p[0]) || !digit(p[1])) return 0;
        h = (p[0] - '0') * 10 + p[1] - '0'; p += 2;
        if (n == 5 && *p++ != ':') return 0;
        if (n > 2) { if (!digit(p[0]) || !digit(p[1])) return 0; m = (p[0] - '0') * 10 + p[1] - '0'; }
        if (h > 23 || m > 59) return 0;
        snprintf(out, 64, "%c%02d:%02d", h + m ? *s : '+', h, m); snprintf(icu, 64, "GMT%s", out); return 1;
    }
    u = ucal_openTimeZoneIDEnumeration(UCAL_ZONE_TYPE_ANY, NULL, NULL, &e);
    while (!found && U_SUCCESS(e) && (z = uenum_next(u, NULL, &e))) if (strlen(z) == strlen(s) && same_text(z, s, (int)strlen(s))) { snprintf(out, 64, "%s", z); strcpy(icu, out); found = 1; }
    if (u) uenum_close(u);
    return found && zone_listed(out);
}
static const char *own_zone(JSContext *ctx);
static void zone_default(JSContext *ctx, char *out, char *icu)
{
    UChar u[64]; UErrorCode e = U_ZERO_ERROR; char s[64]; const char *own = own_zone(ctx); int n = *own ? 0 : ucal_getDefaultTimeZone(u, 64, &e);
    if (*own) strcpy(s, own); else if (U_FAILURE(e) || n >= 64) strcpy(s, "UTC"); else u_UCharsToChars(u, s, n + 1);
    zone_name(s, icu); if (!zone_find(icu, out, icu)) { strcpy(out, "UTC"); strcpy(icu, "UTC"); }
}

#include "quickintl_temporal.h"

/* ---------- the local time zone of Date ---------- */
/* One per runtime. Between two clock changes the offset is the same: the last span is kept. */
typedef struct { void *c; char own[64]; uint32_t seen; double from, to; int offset, dst, failed; struct { char id[TAG_MAX]; UDateTimePatternGenerator *g; } pg[4]; unsigned next; TemporalData temporal; } LocalZone;   /* pg: opening a pattern generator costs hundreds of microseconds */
// The requested zone applies to the whole process, like the TZ variable: empty is the system's. Each runtime keeps a copy
// (own) and renews it when zone_change moves.
static char zone_asked[64]; static _Atomic(uint32_t) zone_change; static _Atomic(int) zone_busy;
static void zone_lock(void) { while (atomic_exchange(&zone_busy, 1)) ; }
static void zone_unlock(void) { atomic_store(&zone_busy, 0); }
int JS_SetLocalZone(const char *name)
{
    static const char old[4][2][20] = { { "EST5EDT", "America/New_York" }, { "CST6CDT", "America/Chicago" }, { "MST7MDT", "America/Denver" }, { "PST8PDT", "America/Los_Angeles" } };
    UChar u[64], v[64]; UErrorCode e = U_ZERO_ERROR; UBool known = 0; int n = 0; char s[64];
    if (!name || !*name) { n = ucal_getHostTimeZone(v, 64, &e); if (U_FAILURE(e) || n >= 64) n = 0; }
    else {
        for (; name[n]; n++) if (n > 62 || (unsigned char)name[n] > 126) return 0;
        u_charsToUChars(name, u, n + 1); n = ucal_getCanonicalTimeZoneID(u, n, v, 64, &known, &e); if (U_FAILURE(e) || n >= 64) return 0;
        if (!known) n = 0;   /* GMT+3 and the like: UTC, as in Bun */
    }
    if (n) u_UCharsToChars(v, s, n); s[n] = 0;
    if (name && *name && (!n || !zone_listed(s) || !strcmp(s, "GMT") || !strcmp(s, "Etc/GMT"))) strcpy(s, "UTC");
    for (n = 0; n < 4; n++) if (!strcmp(s, old[n][0])) strcpy(s, old[n][1]);
    zone_lock(); strcpy(zone_asked, s); atomic_fetch_add(&zone_change, 1); zone_unlock(); return 1;
}
static void zone_ask(LocalZone *z)   /* before using z */
{
    uint32_t now = atomic_load(&zone_change);
    if (!now) {   /* the first use in the process: the TZ variable applies */
        const char *s = getenv("TZ"); if (!s || !*s || !JS_SetLocalZone(s)) { zone_lock(); if (!atomic_load(&zone_change)) atomic_store(&zone_change, 1); zone_unlock(); }
        now = atomic_load(&zone_change);
    }
    if (z->seen == now) return;
    zone_lock(); strcpy(z->own, zone_asked); z->seen = atomic_load(&zone_change); zone_unlock();
    if (z->c) quickintl_zone_close(z->c); z->c = NULL; z->failed = 0; z->from = z->to = 0;
}
static int local_zone(LocalZone *z, double t)   /* prepares the span of t, in UTC */
{
    double d; int32_t raw, dst;
    zone_ask(z); if (t >= z->from && t < z->to) return 1;
    if (!z->c && !z->failed) { UChar u[64]; u_charsToUChars(z->own, u, (int)strlen(z->own) + 1); z->c = quickintl_zone_open(*z->own ? u : NULL); z->failed = !z->c; }
    if (z->failed) return 0;
    if (quickintl_zone_offset(z->c, t, 0, &raw, &dst)) { z->from = z->to = 0; return 0; }
    z->dst = dst; z->offset = raw + dst;
    z->from = quickintl_zone_transition(z->c, t, 0, &d) ? d : -1e17; z->to = quickintl_zone_transition(z->c, t, 1, &d) ? d : 1e17;
    return 1;
}
static int64_t zone_offset(void *p, int64_t ms, bool local)
{
    LocalZone *z = p; double t = ms > 8650000000000000 ? 8.65e15 : ms < -8650000000000000 ? -8.65e15 : (double)ms; int32_t raw, dst;
    if (!local) return local_zone(z, t) ? z->offset : 0;
    zone_ask(z); if (z->to > z->from && t - z->offset >= z->from + 864e5 && t - z->offset < z->to - 864e5) return z->offset;   /* far from the changes */
    if (!local_zone(z, t)) return 0;
    return quickintl_zone_offset(z->c, t, 1, &raw, &dst) ? 0 : raw + dst;
}
static int zone_text(void *p, int64_t ms, uint16_t *out, int size)
{
    LocalZone *z = p; int n;
    if (!local_zone(z, (double)ms)) return 0;
    n = quickintl_zone_name(z->c, z->dst != 0, uloc_getDefault(), (UChar *)out, size); return n < 0 || n >= size ? 0 : n;
}
static void zone_free(void *p) { LocalZone *z = p; if (z->c) quickintl_zone_close(z->c); for (int i = 0; i < 4; i++) if (z->pg[i].g) udatpg_close(z->pg[i].g); temporal_free(&z->temporal); free(z); }
static UDateTimePatternGenerator *patterns(JSContext *ctx, const char *id, UErrorCode *e)   /* belongs to the runtime */
{
    LocalZone *z = JS_GetTimeZoneOpaque(JS_GetRuntime(ctx)); int i;
    for (i = 0; i < 4; i++) if (z->pg[i].g && !strcmp(z->pg[i].id, id)) return z->pg[i].g;
    i = z->next++ % 4; if (z->pg[i].g) udatpg_close(z->pg[i].g);
    snprintf(z->pg[i].id, TAG_MAX, "%s", id); z->pg[i].g = udatpg_open(id, e); if (U_FAILURE(*e)) { if (z->pg[i].g) udatpg_close(z->pg[i].g); z->pg[i].g = NULL; }
    return z->pg[i].g;
}
static TemporalData *temporal_data(JSContext *ctx) { return &((LocalZone *)JS_GetTimeZoneOpaque(JS_GetRuntime(ctx)))->temporal; }
static const char *own_zone(JSContext *ctx) { LocalZone *z = JS_GetTimeZoneOpaque(JS_GetRuntime(ctx)); if (!z) return ""; zone_ask(z); return z->own; }
static const JSTimeZone local_time = { zone_offset, zone_text, zone_free };
static void use_local_zone(JSRuntime *rt) { LocalZone *z = calloc(1, sizeof *z); if (z && !JS_SetTimeZone(rt, &local_time, z)) free(z); }

/* ---------- components ---------- */
/* The ICU name of a locale with its calendar and numbering system: what uloc_forLanguageTag gives
   for "<base>-u-ca-<cal>-nu-<nu>", made here because its first call with a -u- extension reads every
   key and type of CLDR (uloc_keytype.cpp), tens of millions of instructions. Only the names of
   gregory and ethioaa differ between BCP 47 and ICU; numbering systems have the same names. */
static void date_icu_id(const char *locale, const char *cal, const char *nu, char *id, int size)
{
    char b[LOC_MAX + 96]; int n = tag_base(locale); const char *legacy = !strcmp(cal, "gregory") ? "gregorian" : !strcmp(cal, "ethioaa") ? "ethiopic-amete-alem" : cal;
    snprintf(b, sizeof b, "%.*s", n, locale); tag_to_icu(b, id, size);
    if (*id && !strchr(id, '@') && (int)(strlen(id) + strlen(legacy) + strlen(nu) + 20) < size) { strcat(id, "@calendar="); strcat(id, legacy); strcat(id, ";numbers="); strcat(id, nu); }
    else { snprintf(b, sizeof b, "%.*s-u-ca-%s-nu-%s", n, locale, cal, nu); tag_to_icu(b, id, size); }
}
static const char hour_cycles[] = "h11|h12|h23|h24", date_styles[] = "full|long|medium|short";
enum { D_WEEKDAY, D_ERA, D_YEAR, D_MONTH, D_DAY, D_PERIOD, D_HOUR, D_MINUTE, D_SECOND, D_FRACTION, D_ZONE, D_COUNT };
static const struct { const char *name, *list, *skeleton; } comps[D_COUNT] = {
    { "weekday", "narrow|short|long", "EEEEE|EEE|EEEE" }, { "era", "narrow|short|long", "GGGGG|G|GGGG" }, { "year", "2-digit|numeric", "yy|y" },
    { "month", "2-digit|numeric|narrow|short|long", "MM|M|MMMMM|MMM|MMMM" }, { "day", "2-digit|numeric", "dd|d" }, { "dayPeriod", "narrow|short|long", "BBBBB|B|BBBB" },
    { "hour", "2-digit|numeric", "jj|j" }, { "minute", "2-digit|numeric", "mm|m" }, { "second", "2-digit|numeric", "ss|s" }, { "fractionalSecondDigits", NULL, "S|SS|SSS" },
    { "timeZoneName", "short|long|shortOffset|longOffset|shortGeneric|longGeneric", "z|zzzz|O|OOOO|v|vvvv" },
};
#define PATTERN 512
typedef struct {
    char locale[LOC_MAX], id[TAG_MAX], cal[40], nu[40], zone[64], tz[64]; int comp[D_COUNT], want[D_COUNT], hc, date, time, islamic, h12, cycle;   /* islamic: shows the era of a Hijri calendar; want, h12 and cycle: what was requested */
    UChar pattern[PATTERN]; UDateFormat *f; UDateIntervalFormat *rf; UFormattedDateInterval *rr; JSValue bound; void *temporal[T_COUNT];   /* the formats for each Temporal class */
} DateFormat;
static void date_clear(JSRuntime *rt, DateFormat *f)
{
    if (!f) return;
    for (int i = 0; i < T_COUNT; i++) date_clear(rt, f->temporal[i]);
    if (f->f) udat_close(f->f); if (f->rf) udtitvfmt_close(f->rf); if (f->rr) udtitvfmt_closeResult(f->rr);
    JS_FreeValueRT(rt, f->bound); js_free_rt(rt, f);
}
static void date_free(JSRuntime *rt, JSValueConst v) { date_clear(rt, JS_GetOpaque(v, intl_id(I_DATE))); }
static void date_mark(JSRuntime *rt, JSValueConst v, JS_MarkFunc *mark) { DateFormat *f = JS_GetOpaque(v, intl_id(I_DATE)); if (f) JS_MarkValue(rt, f->bound, mark); }
static int hour_cycle(int c) { return c == 'K' ? 0 : c == 'h' ? 1 : c == 'H' ? 2 : c == 'k' ? 3 : NONE; }
/* Walks the letters of the pattern, outside quotes; hc >= 0 replaces the hour letter. Returns the cycle found. */
static int pattern_hours(UChar *p, int hc)
{
    int quoted = 0, found = NONE;
    for (; *p; p++) if (*p == '\'') quoted = !quoted; else if (!quoted && hour_cycle(*p) >= 0) { if (hc >= 0) *p = "KhHk"[hc]; found = hour_cycle(*p); }
    return found;
}
static void pattern_read(DateFormat *f)   /* what the pattern actually shows */
{
    static const char same[] = "LMcEeEHhkhKhbB"; const UChar *p = f->pattern; int quoted = 0, n, i, era = f->comp[D_ERA], period = f->comp[D_PERIOD]; char run[8]; const char *q;
    for (i = 0; i < D_COUNT; i++) f->comp[i] = NONE;
    for (; *p; p += n) {
        int c = *p; for (n = 1; p[n] == c; n++) ;
        if (c == '\'') { quoted ^= n & 1; continue; }
        if (quoted || c >= 128 || !alpha(c)) continue;
        for (q = same; *q; q += 2) if (*q == c) c = q[1];
        if (c == 'r' || c == 'U') { if (f->comp[D_YEAR] == NONE) f->comp[D_YEAR] = 1; continue; }
        i = n > 5 ? 5 : n; if (c == 'h') { c = 'j'; if (i > 2) i = 2; } if ((c == 'y' || c == 'd' || c == 'm' || c == 's') && i > 2) i = 1; if ((c == 'G' || c == 'B' || c == 'z') && i < 4) i = 1; if (c == 'E' && i < 3) i = 3;
        memset(run, c, i); for (int k = 0; k < D_COUNT; k++) { int at = enum_find(comps[k].skeleton, run, i); if (at >= 0) f->comp[k] = at; }
    }
    if (era >= 0 && f->comp[D_ERA] >= 0) f->comp[D_ERA] = era;   /* the requested width, as in Bun: some locales' patterns only have the narrow one */
    if (f->comp[D_PERIOD] < 0) f->comp[D_PERIOD] = period;   /* requested, but with no place in 24 hours: test262 wants to see it in resolvedOptions */
}
/* Resolves the options into fields and the pattern. need and def: DATE, TIME or both (any/all). */
enum { DATE = 1, TIME = 2 };
static int date_build(JSContext *ctx, DateFormat *f, const char *keep)
{
    int i, n, hour12 = f->h12, hc = f->cycle; char b[TAG_MAX], *k = b; UChar u[PATTERN]; UErrorCode e = U_ZERO_ERROR; UDateTimePatternGenerator *g = NULL;
    if (f->date >= 0 || f->time >= 0) {
        f->f = udat_open(f->time, f->date, f->id, NULL, 0, NULL, 0, &e); if (U_SUCCESS(e)) udat_toPattern(f->f, 0, f->pattern, PATTERN, &e);
        if (f->f) { udat_close(f->f); f->f = NULL; }
        i = pattern_hours(f->pattern, NONE); n = hour12 >= 0 ? hour12 : hc >= 0 ? hc < 2 : NONE;
        if (i >= 0 && n >= 0 && n != (i < 2)) {   /* 12 vs 24 hours changes more than the letter: rebuilds from the skeleton */
            udatpg_getSkeleton(NULL, f->pattern, -1, u, PATTERN, &e); pattern_hours(u, n ? 1 : 2);
            g = patterns(ctx, f->id, &e); udatpg_getBestPatternWithOptions(g, u, -1, UDATPG_MATCH_HOUR_FIELD_LENGTH, f->pattern, PATTERN, &e);
        }
        if (keep) {   /* only the fields the class has */
            int m = 0; n = udatpg_getSkeleton(NULL, f->pattern, -1, u, PATTERN, &e); for (i = 0; i < n; i++) if (u[i] < 128 && strchr(keep, u[i])) u[m++] = u[i];
            if (m < n && U_SUCCESS(e)) { g = patterns(ctx, f->id, &e); udatpg_getBestPatternWithOptions(g, u, m, UDATPG_MATCH_HOUR_FIELD_LENGTH, f->pattern, PATTERN, &e); }
        }
    } else {
        g = patterns(ctx, f->id, &e);
        if (f->comp[D_PERIOD] >= 0 && hc < 0 && hour12 < 0) { u[0] = 'j'; udatpg_getBestPattern(g, u, 1, f->pattern, PATTERN, &e); hc = pattern_hours(f->pattern, NONE); }   /* j would already bring its own AM/PM */
        for (i = 0; i < D_COUNT; i++) if (f->comp[i] >= 0) {
            enum_name(comps[i].skeleton, f->comp[i], k); n = (int)strlen(k);
            if (i == D_HOUR && (hour12 >= 0 || hc >= 0)) memset(k, hour12 >= 0 ? hour12 ? 'h' : 'H' : "KhHk"[hc], n);
            k += n;
        }
        u_charsToUChars(b, u, (int)(k - b) + 1);
        udatpg_getBestPatternWithOptions(g, u, -1, UDATPG_MATCH_HOUR_FIELD_LENGTH, f->pattern, PATTERN, &e);
    }
    if (U_SUCCESS(e)) {
        f->hc = pattern_hours(f->pattern, hc); pattern_read(f); n = (int)strlen(f->tz); u_charsToUChars(f->tz, u, n + 1);
        f->f = udat_open(UDAT_PATTERN, UDAT_PATTERN, f->id, u, n, f->pattern, -1, &e);
    }
    if (U_FAILURE(e)) { icu_error(ctx, e); return -1; }
    if (!strcmp(f->cal, "chinese")) quickintl_chinese_format(f->f);
    f->islamic = f->comp[D_ERA] >= 0 && !strncmp(f->cal, "islamic", 7);
    if (!strcmp(f->cal, "coptic")) for (i = 0; i < 2; i++) { UDateFormatSymbolType type = i ? UDAT_ERA_NAMES : UDAT_ERAS; n = udat_getSymbols(f->f, type, 1, u, PATTERN, &e); if (U_SUCCESS(e)) udat_setSymbols(f->f, type, 0, u, n, &e); e = U_ZERO_ERROR; }   /* a single era; CLDR leaves the other one unnamed */
    ucal_setGregorianChange((UCalendar *)udat_getCalendar(f->f), -8.65e15, &e);   /* only exists in the Gregorian calendar */
    return 0;
}
static int date_options(JSContext *ctx, DateFormat *f, JSValueConst locales, JSValueConst options, int need, int def)
{
    Texts t; JSValue o; Key key[3] = { { "ca" }, { "nu" }, { "hc" } }; const char *s; int err, i, hour12, hc, any = 0; char b[TAG_MAX], zoned[64];
    strcpy(zoned, f->zone);   /* already filled in: the zone of a ZonedDateTime */
    f->bound = JS_UNDEFINED;
    if (locale_list(ctx, locales, &t)) return -1;
    o = options_object(ctx, options, 1); if (JS_IsException(o)) { texts_free(&t); return -1; }
    if (opt_enum(ctx, o, "localeMatcher", "lookup|best fit", 1) == FAIL || opt_type(ctx, o, "calendar", key[0].opt, 40) == FAIL || opt_type(ctx, o, "numberingSystem", key[1].opt, 40) == FAIL
        || (hour12 = opt_bool(ctx, o, "hour12", NONE)) == FAIL || (hc = opt_enum(ctx, o, "hourCycle", hour_cycles, NONE)) == FAIL) { texts_free(&t); goto fail; }
    if (hc >= 0) enum_name(hour_cycles, hc, key[2].opt);
    if (resolve_locale(ctx, I_DATE, &t, key, hour12 >= 0 ? 2 : 3, f->locale, f->id)) goto fail;
    hc = hour12 < 0 && *key[2].val ? enum_find(hour_cycles, key[2].val, 3) : NONE;
    if (*key[0].val) strcpy(f->cal, key[0].val); else { Texts c = { 0 }; keyword_values(&c, "ca", f->id, 1); snprintf(f->cal, sizeof f->cal, "%s", c.n ? c.s[0] : "gregory"); texts_free(&c); }
    if (*key[1].val) strcpy(f->nu, key[1].val); else default_numbering(f->id, f->nu);
    date_icu_id(f->locale, f->cal, f->nu, f->id, sizeof f->id);
    s = opt_text(ctx, o, "timeZone", &err); if (err) goto fail;
    if (s && *zoned) { JS_FreeCString(ctx, s); JS_ThrowTypeError(ctx, "timeZone cannot be used with a Temporal.ZonedDateTime"); goto fail; }
    if (s) { if (!zone_find(s, f->zone, f->tz)) { JS_ThrowRangeError(ctx, "invalid time zone: %s", s); JS_FreeCString(ctx, s); goto fail; } JS_FreeCString(ctx, s); } else if (*zoned) zone_find(zoned, f->zone, f->tz); else zone_default(ctx, f->zone, f->tz);
    for (i = 0; i < D_COUNT; i++) {
        if (i == D_FRACTION) { if ((f->comp[i] = opt_num(ctx, o, comps[i].name, 1, 3, 0)) == FAIL) goto fail; f->comp[i]--; }
        else if ((f->comp[i] = opt_enum(ctx, o, comps[i].name, comps[i].list, NONE)) == FAIL) goto fail;
        if (f->comp[i] >= 0) any |= i == D_WEEKDAY || i == D_YEAR || i == D_MONTH || i == D_DAY ? DATE : i == D_ERA || i == D_ZONE ? 4 : TIME;
    }
    if (opt_enum(ctx, o, "formatMatcher", "basic|best fit", 1) == FAIL || (f->date = opt_enum(ctx, o, "dateStyle", date_styles, NONE)) == FAIL || (f->time = opt_enum(ctx, o, "timeStyle", date_styles, NONE)) == FAIL) goto fail;
    JS_FreeValue(ctx, o); o = JS_UNDEFINED; memcpy(f->want, f->comp, sizeof f->want); f->h12 = hour12; f->cycle = hc;
    if (f->date >= 0 || f->time >= 0) {
        if (any) { JS_ThrowTypeError(ctx, "dateStyle and timeStyle may not be used with other DateTimeFormat options"); goto fail; }
        if (need == DATE && f->time >= 0) { JS_ThrowTypeError(ctx, "timeStyle is specified while formatting date is requested"); goto fail; }
        if (need == TIME && f->date >= 0) { JS_ThrowTypeError(ctx, "dateStyle is specified while formatting time is requested"); goto fail; }
        return date_build(ctx, f, NULL);
    }
    if (*zoned && !(any & need) && f->comp[D_ZONE] < 0) f->comp[D_ZONE] = 0;
    if (!(any & need)) for (i = D_YEAR; i <= D_SECOND; i++) if (i != D_PERIOD && (def & (i <= D_DAY ? DATE : TIME))) f->comp[i] = 1;
    return date_build(ctx, f, NULL);
fail:
    JS_FreeValue(ctx, o); return -1;
}
static int date_init(JSContext *ctx, DateFormat *f, JSValueConst l, JSValueConst o) { return date_options(ctx, f, l, o, DATE | TIME, DATE); }
static JSValue date_make(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_DATE, DateFormat, date_init); }
static JSValue date_new(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return legacy_new(ctx, target, I_DATE, date_make, argc, a); }

/* ---------- formatting ---------- */
static const char *date_part(const Span *s, const UChar *t, void *arg)
{
    switch (s->field) {
    case UDAT_ERA_FIELD: return "era";
    case UDAT_YEAR_FIELD: case UDAT_YEAR_WOY_FIELD: case UDAT_EXTENDED_YEAR_FIELD: return "year";
    case UDAT_RELATED_YEAR_FIELD: return "relatedYear";
    case UDAT_YEAR_NAME_FIELD: return "yearName";
    case UDAT_MONTH_FIELD: case UDAT_STANDALONE_MONTH_FIELD: return "month";
    case UDAT_DATE_FIELD: return "day";
    case UDAT_HOUR_OF_DAY1_FIELD: case UDAT_HOUR_OF_DAY0_FIELD: case UDAT_HOUR1_FIELD: case UDAT_HOUR0_FIELD: return "hour";
    case UDAT_MINUTE_FIELD: return "minute";
    case UDAT_SECOND_FIELD: return "second";
    case UDAT_FRACTIONAL_SECOND_FIELD: return "fractionalSecond";
    case UDAT_DAY_OF_WEEK_FIELD: case UDAT_DOW_LOCAL_FIELD: case UDAT_STANDALONE_DAY_FIELD: return "weekday";
    case UDAT_AM_PM_FIELD: case UDAT_AM_PM_MIDNIGHT_NOON_FIELD: case UDAT_FLEXIBLE_DAY_PERIOD_FIELD: return "dayPeriod";
    case UDAT_TIMEZONE_FIELD: case UDAT_TIMEZONE_RFC_FIELD: case UDAT_TIMEZONE_GENERIC_FIELD: case UDAT_TIMEZONE_SPECIAL_FIELD: case UDAT_TIMEZONE_LOCALIZED_GMT_OFFSET_FIELD: case UDAT_TIMEZONE_ISO_FIELD: case UDAT_TIMEZONE_ISO_LOCAL_FIELD: return "timeZoneName";
    default: return "literal";
    }
}
static int to_date(JSContext *ctx, JSValueConst v, double *d, const char *where)   /* ToNumber and TimeClip */
{
    if (JS_ToFloat64(ctx, d, v)) return -1;
    if (!(fabs(*d) <= 8.64e15)) {
        if (strstr(where, "Range")) { JS_ThrowRangeError(ctx, "Passed date is out of range"); return -1; }
        JS_ThrowRangeError(ctx, "date value is not finite in DateTimeFormat %s()", where); return -1; }
    *d = trunc(*d) + 0.0; return 0;
}
static JSValue date_before(JSContext *ctx, DateFormat *f, double d, int parts, int ranges, int year);
static JSValue date_run(JSContext *ctx, DateFormat *f, double d, int parts, int ranges)
{
    UChar small[256], *t = small; UErrorCode e = U_ZERO_ERROR; UFieldPositionIterator *it = parts ? ufieldpositer_open(&e) : NULL; int n, k = 0, max = 0; Span *s = NULL; JSValue r;
    if (f->islamic) { UCalendar *c = (UCalendar *)udat_getCalendar(f->f); ucal_setMillis(c, d, &e); if ((n = ucal_get(c, UCAL_EXTENDED_YEAR, &e)) <= 0 && U_SUCCESS(e)) { if (it) ufieldpositer_close(it); return date_before(ctx, f, d, parts, ranges, 1 - n); } }
    n = parts ? udat_formatForFields(f->f, d, t, 256, it, &e) : udat_format(f->f, d, t, 256, NULL, &e);
    if (e == U_BUFFER_OVERFLOW_ERROR && (t = malloc((n + 1) * sizeof *t))) { e = U_ZERO_ERROR; n = parts ? udat_formatForFields(f->f, d, t, n + 1, it, &e) : udat_format(f->f, d, t, n + 1, NULL, &e); }
    if (U_FAILURE(e)) r = icu_error(ctx, e);
    else if (!parts) r = date_text(ctx, t, n);
    else {
        Span x = { .category = UFIELD_CATEGORY_DATE };
        while ((x.field = ufieldpositer_next(it, &x.start, &x.end)) >= 0) { if (k == max) { Span *p = realloc(s, (max += 32) * sizeof *s); if (!p) break; s = p; } x.order = k; s[k++] = x; }
        r = spans_parts(ctx, t, n, s, k, date_part, NULL, ranges);
    }
    free(s); if (it) ufieldpositer_close(it); if (t != small) free(t);
    return r;
}
/* ICU counts the years before the Hijra as negative years of the same era; here they become 1, 2, 3... of the previous era, which CLDR already names. */
static JSValue date_before(JSContext *ctx, DateFormat *f, double d, int parts, int ranges, int year)
{
    UErrorCode e = U_ZERO_ERROR; UDateFormat *g = udat_clone(f->f, &e); UFieldPositionIterator *it = ufieldpositer_open(&e); UChar t[1024], y[64]; int n, m, field, a, b, k = 0; Span s[32]; JSValue r; UNumberFormat *nf;
    for (int i = 0; i < 2; i++) { UDateFormatSymbolType type = i ? UDAT_ERA_NAMES : UDAT_ERAS; n = udat_getSymbols(g, type, 1, y, 64, &e); if (U_SUCCESS(e)) udat_setSymbols(g, type, 0, y, n, &e); }
    n = udat_formatForFields(g, d, t, 1024 - 64, it, &e); nf = unum_clone(udat_getNumberFormat(g), &e);
    if (U_SUCCESS(e) && f->comp[D_YEAR] == 0) { unum_setAttribute(nf, UNUM_MIN_INTEGER_DIGITS, 2); year %= 100; }
    if (U_SUCCESS(e)) while (k < 32 && (field = ufieldpositer_next(it, &a, &b)) >= 0) s[k++] = (Span){ a, b, UFIELD_CATEGORY_DATE, field, k };
    for (int i = 0; i < k; i++) if (s[i].field == UDAT_YEAR_FIELD || (s[i].field == UDAT_ERA_FIELD && !f->comp[D_ERA])) {   /* ICU does not let the narrow era's name be replaced: the short one is used */
        m = s[i].field == UDAT_YEAR_FIELD ? unum_format(nf, year, y, 64, NULL, &e) : udat_getSymbols(g, UDAT_ERAS, 1, y, 64, &e); if (U_FAILURE(e)) break;
        a = s[i].start; b = s[i].end; memmove(t + a + m, t + b, (n - b) * sizeof *t); memcpy(t + a, y, m * sizeof *t); n += m - (b - a);
        for (int j = 0; j < k; j++) { if (s[j].start >= b) s[j].start += m - (b - a); if (s[j].end >= b) s[j].end += m - (b - a); }
    }
    r = U_FAILURE(e) ? icu_error(ctx, e) : parts ? spans_parts(ctx, t, n, s, k, date_part, NULL, ranges) : date_text(ctx, t, n);
    if (nf) unum_close(nf); if (it) ufieldpositer_close(it); if (g) udat_close(g);
    return r;
}
/* ---------- Temporal objects ---------- */
/* The format for a class: only with the fields it has, and in UTC, except Instant. NULL with an exception. */
static DateFormat *date_temporal(JSContext *ctx, DateFormat *f, int kind)
{
    enum { DAY = 1 << D_WEEKDAY | 1 << D_YEAR | 1 << D_MONTH | 1 << D_DAY, HOUR = 1 << D_PERIOD | 1 << D_HOUR | 1 << D_MINUTE | 1 << D_SECOND | 1 << D_FRACTION, ERA = 1 << D_ERA, HMS = 1 << D_HOUR | 1 << D_MINUTE | 1 << D_SECOND, YMD = 1 << D_YEAR | 1 << D_MONTH | 1 << D_DAY };
    static const struct { int need, more, def; const char *keep; } kinds[T_COUNT] = { [T_INSTANT] = { DAY | HOUR, ERA | 1 << D_ZONE, YMD | HMS }, [T_DATE] = { DAY, ERA, YMD }, [T_TIME] = { HOUR, 0, HMS }, [T_DATETIME] = { DAY | HOUR, ERA, YMD | HMS },
        [T_YEARMONTH] = { 1 << D_YEAR | 1 << D_MONTH, ERA, 1 << D_YEAR | 1 << D_MONTH, "GyYuUrML" }, [T_MONTHDAY] = { 1 << D_MONTH | 1 << D_DAY, 0, 1 << D_MONTH | 1 << D_DAY, "MLd" } };
    int style = f->date >= 0 || f->time >= 0, given = 0, i; DateFormat *g = f->temporal[kind];
    if (g) return g;
    for (i = 0; i < D_COUNT; i++) if (f->want[i] >= 0) given |= 1 << i;
    if (kind == T_INSTANT && (style || given & kinds[kind].need)) return f;
    if (style ? (kind == T_TIME ? f->time : kind == T_DATETIME ? 0 : f->date) < 0 : !(given & kinds[kind].need) && given & (DAY | HOUR) && kind != T_INSTANT) { JS_ThrowTypeError(ctx, "this format has no field in common with the Temporal object"); return NULL; }
    if (!(g = js_mallocz(ctx, sizeof *g))) return NULL;
    memcpy(g, f, offsetof(DateFormat, comp)); g->bound = JS_UNDEFINED; g->h12 = f->h12; g->cycle = f->cycle; g->date = kind == T_TIME ? NONE : f->date; g->time = (kind != T_TIME && kind != T_DATETIME) || f->time < 0 ? NONE : f->time < UDAT_MEDIUM ? UDAT_MEDIUM : f->time;
    if (kind != T_INSTANT) strcpy(g->tz, "GMT");
    for (i = 0; i < D_COUNT; i++) g->comp[i] = style ? NONE : (kinds[kind].need | kinds[kind].more) >> i & 1 && f->want[i] >= 0 ? f->want[i] : !(given & kinds[kind].need) && kinds[kind].def >> i & 1 ? 1 : NONE;
    if (date_build(ctx, g, kinds[kind].keep)) { date_clear(JS_GetRuntime(ctx), g); return NULL; }
    return f->temporal[kind] = g;
}
static int date_moment(JSContext *ctx, DateFormat **f, const Temporal *t, double *ms)   /* the format and the instant, in ms, of a Temporal object */
{
    int same;
    if (t->kind == T_ZONED) { JS_ThrowTypeError(ctx, "Temporal.ZonedDateTime is not supported here; use its toLocaleString()"); return -1; }
    if (t->kind == T_DURATION) { JS_ThrowTypeError(ctx, "Temporal.Duration is not a date"); return -1; }
    same = t->kind == T_INSTANT || t->kind == T_TIME || !strcmp(cal_names[t->cal], (*f)->cal) || (t->cal == TCAL_ISO && (t->kind == T_DATE || t->kind == T_DATETIME));
    if (!same) { JS_ThrowRangeError(ctx, "calendar %s does not match the calendar of the format, %s", cal_names[t->cal], (*f)->cal); return -1; }
    if (!(*f = date_temporal(ctx, *f, t->kind))) return -1;
    if (t->kind == T_INSTANT) *ms = (double)temporal_ms(t->ns);
    else {
        TTime h = t->time; if (t->kind != T_TIME && t->kind != T_DATETIME) h = (TTime){ 12 };
        *ms = (t->kind == T_TIME ? 0 : date_days(t->date) * 864e5) + ((h.h * 60 + h.mi) * 60 + h.s) * 1000.0 + h.ms;
    }
    return 0;
}
static JSValue date_one(JSContext *ctx, DateFormat *f, JSValueConst v, int parts)
{
    double d; const Temporal *t = temporal_of(v);
    if (t && t->kind != T_DURATION) { if (date_moment(ctx, &f, t, &d)) return JS_EXCEPTION; }
    else if (JS_IsUndefined(v)) d = floor(ucal_getNow()); else if (to_date(ctx, v, &d, parts ? "formatToParts" : "format")) return JS_EXCEPTION;
    return date_run(ctx, f, d, parts, 0);
}
static JSValue date_bound(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int magic, JSValue *data) { return date_one(ctx, JS_GetOpaque(data[0], intl_id(I_DATE)), argc ? a[0] : JS_UNDEFINED, 0); }
static JSValue date_get_format(JSContext *ctx, JSValueConst this_)
{
    JSValue hold; DateFormat *f = legacy_this(ctx, this_, I_DATE, &hold); JSValue r = JS_EXCEPTION;
    if (f) { if (JS_IsUndefined(f->bound)) f->bound = JS_NewCFunctionData2(ctx, date_bound, "", 1, 0, 1, (JSValueConst *)&hold); r = JS_DupValue(ctx, f->bound); }
    JS_FreeValue(ctx, hold); return r;
}
static JSValue date_parts(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { DateFormat *f = intl_this(ctx, this_, I_DATE); return f ? date_one(ctx, f, a[0], 1) : JS_EXCEPTION; }
static void open_interval(DateFormat *f, UErrorCode *e)
{
    UChar s[PATTERN], z[64]; char id[TAG_MAX]; int n = (int)strlen(f->tz), k;
    if (f->rf) return;
    k = udatpg_getSkeleton(NULL, f->pattern, -1, s, PATTERN, e); u_charsToUChars(f->tz, z, n + 1); snprintf(id, sizeof id, "%s", f->id);
    if (f->hc >= 0) { char b[32]; pattern_hours(s, f->hc < 2 ? 1 : 2); uloc_setKeywordValue("hours", enum_name(hour_cycles, f->hc, b), id, sizeof id, e); }
    f->rf = udtitvfmt_open(id, s, k, z, n, e); f->rr = udtitvfmt_openResult(e);
}
static JSValue date_range(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int parts)
{
    DateFormat *f = intl_this(ctx, this_, I_DATE); double x, y; UErrorCode e = U_ZERO_ERROR; UCalendar *c, *d; const UFormattedValue *u; JSValue r; const char *where = parts ? "formatRangeToParts" : "formatRange"; UConstrainedFieldPosition *p; int two; const Temporal *s = temporal_of(a[0]), *t = temporal_of(a[1]);
    if (!f) return JS_EXCEPTION;
    if (JS_IsUndefined(a[0]) || JS_IsUndefined(a[1])) return JS_ThrowTypeError(ctx, "startDate or endDate is undefined");
    if (s || t) {   /* both of the same class */
        DateFormat *g = f; if ((!s && JS_ToFloat64(ctx, &x, a[0])) || (!t && JS_ToFloat64(ctx, &y, a[1]))) return JS_EXCEPTION;
        if (!s || !t || s->kind != t->kind) return JS_ThrowTypeError(ctx, "%s needs two values of the same type", where);
        if (has_calendar(s) && s->cal != t->cal) return JS_ThrowRangeError(ctx, "%s needs two dates in the same calendar", where);
        if (date_moment(ctx, &g, t, &y) || date_moment(ctx, &f, s, &x)) return JS_EXCEPTION;
    } else if (to_date(ctx, a[0], &x, where) || to_date(ctx, a[1], &y, where)) return JS_EXCEPTION;
    open_interval(f, &e); c = ucal_clone(udat_getCalendar(f->f), &e); d = ucal_clone(udat_getCalendar(f->f), &e);
    ucal_setMillis(c, x, &e); ucal_setMillis(d, y, &e); udtitvfmt_formatCalendarToResult(f->rf, c, d, f->rr, &e); u = udtitvfmt_resultAsValue(f->rr, &e);
    p = ucfpos_open(&e); ucfpos_constrainCategory(p, UFIELD_CATEGORY_DATE_INTERVAL_SPAN, &e); two = U_SUCCESS(e) && ufmtval_nextPosition(u, p, &e);
    r = U_FAILURE(e) ? icu_error(ctx, e) : !two ? date_run(ctx, f, x, parts, 1) : parts ? value_parts(ctx, u, date_part, NULL, 1) : value_text(ctx, u, 1);   /* without both sides, the dates are equal in what is shown */
    if (p) ucfpos_close(p); if (c) ucal_close(c); if (d) ucal_close(d);
    return r;
}
static JSValue date_resolved(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    JSValue hold, o = JS_EXCEPTION; DateFormat *f = legacy_this(ctx, this_, I_DATE, &hold);
    if (f) {
        o = JS_NewObject(ctx); put_str(ctx, o, "locale", f->locale); put_str(ctx, o, "calendar", f->cal); put_str(ctx, o, "numberingSystem", f->nu); put_str(ctx, o, "timeZone", f->zone);
        if (f->hc >= 0) { put_enum(ctx, o, "hourCycle", hour_cycles, f->hc); put(ctx, o, "hour12", JS_NewBool(ctx, f->hc < 2)); }
        if (f->date < 0 && f->time < 0) for (int i = 0; i < D_COUNT; i++) if (f->comp[i] >= 0) { if (i == D_FRACTION) put(ctx, o, comps[i].name, JS_NewInt32(ctx, f->comp[i] + 1)); else put_enum(ctx, o, comps[i].name, comps[i].list, f->comp[i]); }
        put_enum(ctx, o, "dateStyle", date_styles, f->date); put_enum(ctx, o, "timeStyle", date_styles, f->time);
    }
    JS_FreeValue(ctx, hold); return o;
}
static const JSCFunctionListEntry date_proto[] = {
    JS_CGETSET_DEF("format", date_get_format, NULL), JS_CFUNC_MAGIC_DEF("formatRange", 2, date_range, 0), JS_CFUNC_MAGIC_DEF("formatRangeToParts", 2, date_range, 1),
    JS_CFUNC_DEF("formatToParts", 1, date_parts), JS_CFUNC_DEF("resolvedOptions", 0, date_resolved), TAG("Intl.DateTimeFormat"),
};
static int date_init_day(JSContext *ctx, DateFormat *f, JSValueConst l, JSValueConst o) { return date_options(ctx, f, l, o, DATE, DATE); }
static int date_init_time(JSContext *ctx, DateFormat *f, JSValueConst l, JSValueConst o) { return date_options(ctx, f, l, o, TIME, TIME); }
static int date_init_all(JSContext *ctx, DateFormat *f, JSValueConst l, JSValueConst o) { return date_options(ctx, f, l, o, DATE | TIME, DATE | TIME); }
static JSValue date_make_all(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_DATE, DateFormat, date_init_all); }
static JSValue date_make_day(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_DATE, DateFormat, date_init_day); }
static JSValue date_make_time(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_DATE, DateFormat, date_init_time); }
static JSValue date_locale_string(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int what)   /* 0: everything; 1: date; 2: time */
{
    JSValue v = JS_IsDate(this_) ? JS_GetPrimitiveValue(ctx, this_) : JS_UNDEFINED, o, r; double d;
    if (!JS_IsNumber(v)) { JS_FreeValue(ctx, v); return JS_ThrowTypeError(ctx, "not a Date object"); }
    JS_ToFloat64(ctx, &d, v); if (isnan(d)) return JS_NewString(ctx, "Invalid Date");
    o = cached(ctx, what, what == 0 ? date_make_all : what == 1 ? date_make_day : date_make_time, argc, a);
    if (JS_IsException(o)) return o;
    r = date_run(ctx, JS_GetOpaque(o, intl_id(I_DATE)), d, 0, 0); JS_FreeValue(ctx, o); return r;
}
static int date_init_zoned(JSContext *ctx, DateFormat *f, JSValueConst l, JSValueConst o) { strcpy(f->zone, temporal_data(ctx)->zoned); return date_options(ctx, f, l, o, DATE | TIME, DATE | TIME); }
static JSValue date_make_zoned(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a) { return NEW(I_DATE, DateFormat, date_init_zoned); }
static JSValue duration_new(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a);
static JSValue duration_run(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int parts);
static JSValue temporal_locale_string(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    const Temporal *t = temporal_of(this_); JSValue o, r; DateFormat *f;
    if (t->kind == T_DURATION) { o = duration_new(ctx, JS_UNDEFINED, argc, a); if (JS_IsException(o)) return o; r = duration_run(ctx, o, 1, &this_, 0); JS_FreeValue(ctx, o); return r; }
    if (t->kind == T_ZONED) {
        temporal_data(ctx)->zoned = t->u.zone; o = date_make_zoned(ctx, JS_UNDEFINED, argc, a); if (JS_IsException(o)) return o;
        f = JS_GetOpaque(o, intl_id(I_DATE)); r = t->cal != TCAL_ISO && strcmp(cal_names[t->cal], f->cal) ? JS_ThrowRangeError(ctx, "calendar %s does not match the calendar of the format, %s", cal_names[t->cal], f->cal) : date_run(ctx, f, (double)temporal_ms(t->ns), 0, 0);
        JS_FreeValue(ctx, o); return r;
    }
    if (t->kind == T_DATETIME || t->kind == T_INSTANT) o = cached(ctx, 0, date_make_all, argc, a); else if (t->kind == T_TIME) o = cached(ctx, 2, date_make_time, argc, a); else o = cached(ctx, 1, date_make_day, argc, a);
    if (JS_IsException(o)) return o;
    r = date_one(ctx, JS_GetOpaque(o, intl_id(I_DATE)), this_, 0); JS_FreeValue(ctx, o); return r;
}

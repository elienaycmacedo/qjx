/* The ISO 8601 / RFC 9557 strings that Temporal reads and writes. */

typedef struct {
    int has_date, has_year, has_time, z, has_offset, offset_seconds, has_zone, has_cal;
    TDate date; TTime time; int64_t offset; char zone[ZONE_MAX], cal[32];
} Parsed;

static int digit(int c) { return c >= '0' && c <= '9'; }
static int alpha(int c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int digits(const char **p, int n, int *out)
{
    int v = 0; const char *s = *p; for (int i = 0; i < n; i++) { if (!digit(s[i])) return 0; v = v * 10 + s[i] - '0'; } *p = s + n; *out = v; return 1;
}
static int range2(const char **p, int min, int max, int *out) { const char *s = *p; if (!digits(&s, 2, out) || *out < min || *out > max) return 0; *p = s; return 1; }
static int fraction(const char **p, int *ns)   /* .123 or ,123: 1 to 9 digits */
{
    const char *s = *p; int n = 0, v = 0; *ns = 0;
    if (*s != '.' && *s != ',') return 1;
    for (s++; digit(*s); s++, n++) { if (n == 9) return 0; v = v * 10 + *s - '0'; }
    if (!n) return 0;
    for (; n < 9; n++) v *= 10;
    *ns = v; *p = s; return 1;
}
static int parse_year(const char **p, int64_t *year)
{
    const char *s = *p; int y;
    if (*s == '+' || *s == '-') { int neg = *s++ == '-'; if (!digits(&s, 6, &y) || (neg && !y)) return 0; *year = neg ? -y : y; }
    else { if (!digits(&s, 4, &y)) return 0; *year = y; }
    *p = s; return 1;
}
static int parse_date(const char **p, Parsed *r)
{
    const char *s = *p; int sep; TDate t;
    if (!parse_year(&s, &t.y)) return 0;
    sep = *s == '-'; s += sep; if (!range2(&s, 1, 12, &t.m)) return 0;
    if ((*s == '-') != sep) return 0;
    s += sep; if (!range2(&s, 1, 31, &t.d) || t.d > month_days(t.y, t.m)) return 0;
    r->date = t; r->has_date = r->has_year = 1; *p = s; return 1;
}
static int parse_year_month(const char **p, Parsed *r)
{
    const char *s = *p; TDate t = { 0, 0, 1 };
    if (!parse_year(&s, &t.y)) return 0;
    if (*s == '-') s++;
    if (!range2(&s, 1, 12, &t.m)) return 0;
    r->date = t; r->has_date = r->has_year = 1; *p = s; return 1;
}
static int parse_month_day(const char **p, Parsed *r)
{
    const char *s = *p; TDate t = { 1972, 0, 0 };
    if (s[0] == '-' && s[1] == '-') s += 2;
    if (!range2(&s, 1, 12, &t.m)) return 0;
    if (*s == '-') s++;
    if (!range2(&s, 1, 31, &t.d) || t.d > month_days(1972, t.m)) return 0;
    r->date = t; r->has_date = 1; *p = s; return 1;
}
static int parse_time(const char **p, TTime *t)
{
    const char *s = *p; int sep, ns = 0; TTime x = { 0 };
    if (!range2(&s, 0, 23, &x.h)) return 0;
    sep = *s == ':';
    if (sep || digit(*s)) {
        s += sep; if (!range2(&s, 0, 59, &x.mi)) return 0;
        if (sep ? *s == ':' : digit(*s)) {
            s += sep; if (!range2(&s, 0, 60, &x.s) || !fraction(&s, &ns)) return 0;
            if (x.s == 60) x.s = 59;
            x.ms = ns / 1000000; x.us = ns / 1000 % 1000; x.ns = ns % 1000;
        }
    }
    *t = x; *p = s; return 1;
}
static int parse_offset(const char **p, int64_t *ns, int *seconds)   /* seconds NULL: only up to the minutes */
{
    const char *s = *p; int h, m = 0, c = 0, f = 0, sep, neg = *s == '-';
    if (*s != '+' && *s != '-') return 0;
    s++; if (!range2(&s, 0, 23, &h)) return 0;
    sep = *s == ':';
    if (sep || digit(*s)) {
        s += sep; if (!range2(&s, 0, 59, &m)) return 0;
        if (seconds) { *seconds = 0; if (sep ? *s == ':' : digit(*s)) { s += sep; if (!range2(&s, 0, 59, &c) || !fraction(&s, &f)) return 0; *seconds = 1; } }
    } else if (seconds) *seconds = 0;
    *ns = ((h * INT64_C(3600) + m * 60 + c) * 1000000000 + f) * (neg ? -1 : 1); *p = s; return 1;
}
/* The name of a time zone: parts of letters, digits and ._+- separated by '/', or +hh:mm */
static int parse_zone_name(const char **p, char *out)
{
    const char *s = *p, *b = s; int64_t ns; int first = 1;
    if (*s == '+' || *s == '-') { if (!parse_offset(&s, &ns, NULL)) return 0; }
    else for (;; s++) {
        if (first ? alpha(*s) || *s == '.' || *s == '_' : alpha(*s) || digit(*s) || (*s && strchr("._+-", *s))) first = 0;
        else if (*s == '/' && !first) first = 1;
        else break;
    }
    if (s == b || first && *b != '+' && *b != '-' || s - b >= ZONE_MAX) return 0;
    memcpy(out, b, s - b); out[s - b] = 0; *p = s; return 1;
}
static int parse_annotations(const char **p, Parsed *r)
{
    const char *s = *p; int calendars = 0, critical_cal = 0;
    if (*s == '[') {   /* the zone, if any, comes first */
        const char *q = s + 1; if (*q == '!') q++;
        if (parse_zone_name(&q, r->zone) && *q == ']') { r->has_zone = 1; s = q + 1; }
    }
    while (*s == '[') {
        const char *k = ++s, *v; int critical = *s == '!', n, m = 0; k = s += critical;
        if (!(*s >= 'a' && *s <= 'z') && *s != '_') return 0;
        while ((*s >= 'a' && *s <= 'z') || digit(*s) || *s == '_' || *s == '-') s++;
        n = (int)(s - k); if (*s++ != '=') return 0;
        for (v = s; ; s++) { if (alpha(*s) || digit(*s)) m = 1; else if (*s == '-' && m) m = 0; else break; }
        if (!m || *s != ']') return 0;
        if (n == 4 && !memcmp(k, "u-ca", 4)) {
            critical_cal |= critical; if (!calendars++) { n = (int)(s - v); if (n > 31) n = 31; memcpy(r->cal, v, n); r->cal[n] = 0; r->has_cal = 1; }
        } else if (critical) return 0;
        s++;
    }
    if (calendars > 1 && critical_cal) return 0;
    *p = s; return 1;
}
enum { P_ZONED = 1, P_Z = 2, P_TIME = 4 };   /* requires the zone in brackets; accepts Z; requires the time */
static int parse_datetime(const char *s, Parsed *r, int flags)
{
    memset(r, 0, sizeof *r);
    if (!parse_date(&s, r)) return 0;
    if (*s == 'T' || *s == 't' || *s == ' ') {
        s++; if (!parse_time(&s, &r->time)) return 0;
        r->has_time = 1;
        if (*s == 'Z' || *s == 'z') { if (!(flags & P_Z)) return 0; r->z = 1; s++; }
        else if (*s == '+' || *s == '-') { if (!parse_offset(&s, &r->offset, &r->offset_seconds)) return 0; r->has_offset = 1; }
    } else if (flags & P_TIME) return 0;
    return parse_annotations(&s, r) && !*s && (!(flags & P_ZONED) || r->has_zone);
}
static int parse_instant(const char *s, Parsed *r) { return parse_datetime(s, r, P_Z | P_TIME) && (r->z || r->has_offset); }
static int parse_plain_time(const char *s, Parsed *r)
{
    const char *b = s, *q; Parsed x;
    memset(r, 0, sizeof *r);
    if (*s == 'T' || *s == 't') s++;
    if (parse_time(&s, &r->time)) {
        r->has_time = 1; if (*s == '+' || *s == '-') { if (!parse_offset(&s, &r->offset, &r->offset_seconds)) goto other; r->has_offset = 1; }
        q = s;
        if (parse_annotations(&s, r) && !*s) {
            if (digit(*b)) {   /* without T, it must not look like a month and day or a year and month */
                const char *p = b; memset(&x, 0, sizeof x);
                if (parse_month_day(&p, &x) && p == q) return 0;
                p = b; if (parse_year_month(&p, &x) && p == q) return 0;
            }
            return 1;
        }
    }
other:
    return parse_datetime(b, r, P_TIME);
}
static int iso_calendar(const Parsed *r) { static const char id[] = "iso8601"; if (!r->has_cal) return 1; for (int i = 0; i < 8; i++) if (lower(r->cal[i]) != id[i]) return 0; return 1; }
static int parse_plain_year_month(const char *s, Parsed *r)
{
    const char *p = s; memset(r, 0, sizeof *r);
    if (parse_year_month(&p, r) && parse_annotations(&p, r) && !*p) return iso_calendar(r);
    return parse_datetime(s, r, 0);
}
static int parse_plain_month_day(const char *s, Parsed *r)
{
    const char *p = s; memset(r, 0, sizeof *r);
    if (parse_month_day(&p, r) && parse_annotations(&p, r) && !*p) { r->has_year = 0; return iso_calendar(r); }
    return parse_datetime(s, r, 0);
}
/* P1Y2M3W4DT5H6M7.5S. dur: from years to nanoseconds. */
static int parse_duration(const char *s, double *dur)
{
    static const char names[] = "ymwdhms"; int neg = 0, next = 0, any = 0, time = 0, i; memset(dur, 0, 10 * sizeof *dur);
    if (*s == '+' || *s == '-') neg = *s++ == '-';
    if (lower(*s++) != 'p') return 0;
    while (*s) {
        const char *b = s; double v; int ns = 0, has_fraction;
        if (!time && lower(*s) == 't') { time = 1; next = 4; any = 0; s++; continue; }
        while (digit(*s)) s++;
        if (s == b) return 0;
        has_fraction = *s == '.' || *s == ',';
        if (!has_fraction) v = strtod(b, NULL);
        else { for (v = 0; b < s; b++) v = v * 10 + (*b - '0'); if (!time || !fraction(&s, &ns)) return 0; }
        for (i = next; i < (time ? 7 : 4) && names[i] != lower(*s); i++) ;
        if (i == (time ? 7 : 4)) return 0;
        dur[i] = v; next = i + 1; s++; any = 1;
        if (has_fraction) {
            int64_t n = ns; if (*s) return 0;
            if (i == 4) { n *= 3600; dur[5] = (double)(n / 60000000000); n %= 60000000000; }
            if (i == 5) n *= 60;
            if (i < 6) dur[6] = (double)(n / 1000000000), n %= 1000000000;
            dur[7] = (double)(n / 1000000); dur[8] = (double)(n / 1000 % 1000); dur[9] = (double)(n % 1000);
        }
    }
    if (!any) return 0;
    if (neg) for (i = 0; i < 10; i++) if (dur[i]) dur[i] = -dur[i];
    return 1;
}

/* ---------- writing ---------- */
enum { P_AUTO = -1, P_MINUTE = -2 };   /* the precision of the seconds: 0 to 9 digits, as many as needed, or no seconds at all */
static char *put_year(char *o, int64_t y) { return o + (y < 0 || y > 9999 ? sprintf(o, "%c%06d", y < 0 ? '-' : '+', (int)(y < 0 ? -y : y)) : sprintf(o, "%04d", (int)y)); }
static char *put_date(char *o, TDate d) { o = put_year(o, d.y); return o + sprintf(o, "-%02d-%02d", d.m, d.d); }
static char *put_fraction(char *o, int ns, int precision)
{
    char b[16]; int n = precision;
    if (precision == 0 || (precision == P_AUTO && !ns)) return o;
    sprintf(b, "%09d", ns); if (precision == P_AUTO) for (n = 9; b[n - 1] == '0'; n--) ;
    return o + sprintf(o, ".%.*s", n, b);
}
static char *put_time(char *o, TTime t, int precision)
{
    o += sprintf(o, "%02d:%02d", t.h, t.mi); if (precision == P_MINUTE) return o;
    o += sprintf(o, ":%02d", t.s); return put_fraction(o, t.ms * 1000000 + t.us * 1000 + t.ns, precision);
}
static char *put_offset(char *o, int64_t ns, int seconds)   /* without seconds, rounds to the minute */
{
    int neg = ns < 0; int64_t a = neg ? -ns : ns; if (!seconds) a = (a + 30000000000) / 60000000000 * 60000000000;
    o += sprintf(o, "%c%02d:%02d", neg ? '-' : '+', (int)(a / 3600000000000), (int)(a / 60000000000 % 60));
    if (a % 60000000000) { o += sprintf(o, ":%02d", (int)(a / 1000000000 % 60)); o = put_fraction(o, (int)(a % 1000000000), P_AUTO); }
    return o;
}

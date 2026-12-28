/* 128-bit integers, rounding and the ISO calendar. Nothing here touches JavaScript. */

/* ---------- 128 bits ---------- */
static TInt i_of(int64_t v) { return (TInt){ v < 0 ? -1 : 0, (uint64_t)v }; }
static TInt i_add(TInt a, TInt b) { TInt r; r.lo = a.lo + b.lo; r.hi = (int64_t)((uint64_t)a.hi + (uint64_t)b.hi + (r.lo < a.lo)); return r; }
static TInt i_neg(TInt a) { TInt r; r.lo = 0 - a.lo; r.hi = (int64_t)(~(uint64_t)a.hi + (a.lo == 0)); return r; }
static TInt i_sub(TInt a, TInt b) { return i_add(a, i_neg(b)); }
static int i_sign(TInt a) { return a.hi < 0 ? -1 : (a.hi | a.lo) != 0; }
static int i_cmp(TInt a, TInt b) { return a.hi != b.hi ? (a.hi < b.hi ? -1 : 1) : a.lo != b.lo ? (a.lo < b.lo ? -1 : 1) : 0; }
static TInt i_abs(TInt a) { return a.hi < 0 ? i_neg(a) : a; }
static TInt i_mul(TInt a, TInt b)   /* the low 128 bits */
{
    uint64_t x = a.lo, y = b.lo, x0 = (uint32_t)x, x1 = x >> 32, y0 = (uint32_t)y, y1 = y >> 32, p = x0 * y0, q = x1 * y0 + (p >> 32), s = x0 * y1 + (uint32_t)q;
    TInt r; r.lo = (s << 32) | (uint32_t)p; r.hi = (int64_t)(x1 * y1 + (q >> 32) + (s >> 32) + x * (uint64_t)b.hi + (uint64_t)a.hi * y); return r;
}
static TInt i_mul64(TInt a, int64_t b) { return i_mul(a, i_of(b)); }
static TInt i_shl(TInt a) { return (TInt){ (int64_t)(((uint64_t)a.hi << 1) | (a.lo >> 63)), a.lo << 1 }; }
/* truncated quotient and remainder with the sign of a; b > 0 */
static TInt i_div(TInt a, TInt b, TInt *rem)
{
    int neg = a.hi < 0; TInt q = { 0, 0 }, r = { 0, 0 }; a = i_abs(a);
    if (!a.hi && !b.hi) { q.lo = a.lo / b.lo; r.lo = a.lo % b.lo; }
    else for (int i = a.hi ? 127 : 63; i >= 0; i--) {
        r = i_shl(r); r.lo |= (i >= 64 ? (uint64_t)a.hi >> (i - 64) : a.lo >> i) & 1; q = i_shl(q);
        if (i_cmp(r, b) >= 0) { r = i_sub(r, b); q.lo |= 1; }
    }
    if (rem) *rem = neg ? i_neg(r) : r;
    return neg ? i_neg(q) : q;
}
static TInt i_floor(TInt a, TInt b, TInt *rem)
{
    TInt r, q = i_div(a, b, &r);
    if (i_sign(r) < 0) { r = i_add(r, b); q = i_sub(q, i_of(1)); }
    if (rem) *rem = r;
    return q;
}
static TInt i_of_double(double d)   /* d integral, |d| < 2^126 */
{
    double a = fabs(d), h = floor(a / 18446744073709551616.0); TInt r = { (int64_t)h, (uint64_t)(a - h * 18446744073709551616.0) };
    return d < 0 ? i_neg(r) : r;
}
/* n / d with a single rounding, to the nearest double; d > 0 */
static double i_ratio(TInt n, TInt d)
{
    int neg = n.hi < 0, e = 0; TInt q, r; uint64_t sticky; n = i_abs(n);
    if (!i_sign(n)) return 0;
    q = i_div(n, d, &r);
    while (!q.hi && q.lo < ((uint64_t)1 << 56)) {   /* one more bit of the quotient */
        r = i_shl(r); q = i_shl(q); e--; if (i_cmp(r, d) >= 0) { r = i_sub(r, d); q.lo |= 1; }
    }
    sticky = i_sign(r) != 0;
    while (q.hi) { sticky |= q.lo & 1; q.lo = (q.lo >> 1) | ((uint64_t)q.hi << 63); q.hi = (int64_t)((uint64_t)q.hi >> 1); e++; }
    if (q.lo >> 62) { sticky |= q.lo & 3; q.lo >>= 2; e += 2; }
    q.lo |= sticky; return ldexp(neg ? -(double)q.lo : (double)q.lo, e);
}
static double i_double(TInt a) { return i_ratio(a, i_of(1)); }
static double i_double_z(TInt a) { return i_double(a) + 0.0; }

/* ---------- rounding ---------- */
enum { R_CEIL, R_FLOOR, R_EXPAND, R_TRUNC, R_HALF_CEIL, R_HALF_FLOOR, R_HALF_EXPAND, R_HALF_TRUNC, R_HALF_EVEN };
static int round_negate(int m) { static const uint8_t t[] = { R_FLOOR, R_CEIL, R_EXPAND, R_TRUNC, R_HALF_FLOOR, R_HALF_CEIL, R_HALF_EXPAND, R_HALF_TRUNC, R_HALF_EVEN }; return t[m]; }
/* A value between two multiples, not equal to the one nearer zero: does it go to the farther one? half: the side relative to the midpoint. */
static int round_away(int mode, int neg, int half, int odd)
{
    if (mode >= R_HALF_CEIL && half) return half > 0;
    switch (mode) {
    case R_CEIL: case R_HALF_CEIL: return !neg;
    case R_FLOOR: case R_HALF_FLOOR: return neg;
    case R_EXPAND: case R_HALF_EXPAND: return 1;
    case R_HALF_EVEN: return odd;
    default: return 0;
    }
}
static TInt i_round(TInt x, TInt inc, int mode)
{
    TInt r, q = i_div(x, inc, &r), a = i_abs(r); int neg = x.hi < 0;
    if (i_sign(r) && round_away(mode, neg, i_cmp(i_add(a, a), inc), (int)(q.lo & 1))) q = i_add(q, i_of(neg ? -1 : 1));
    return i_mul(q, inc);
}
static TInt i_round_positive(TInt x, TInt inc, int mode)   /* as if x were positive: the instants before 1970 */
{
    TInt r, q = i_floor(x, inc, &r);
    if (i_sign(r) && round_away(mode, 0, i_cmp(i_add(r, r), inc), (int)(q.lo & 1))) q = i_add(q, i_of(1));
    return i_mul(q, inc);
}

/* ---------- units ---------- */
enum { U_YEAR, U_MONTH, U_WEEK, U_DAY, U_HOUR, U_MINUTE, U_SECOND, U_MS, U_US, U_NS, U_AUTO, U_NONE = -1 };
#define DAY_NS INT64_C(86400000000000)
static const int64_t unit_ns[] = { 0, 0, 0, DAY_NS, INT64_C(3600000000000), INT64_C(60000000000), 1000000000, 1000000, 1000, 1 };
static const int unit_max[] = { 0, 0, 0, 0, 24, 60, 60, 1000, 1000, 1000 };   /* MaximumTemporalDurationRoundingIncrement */
#define larger(a, b) ((a) < (b) ? (a) : (b))

/* ---------- the ISO calendar ---------- */
static int leap_year(int64_t y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }
static int month_days(int64_t y, int m) { return m == 2 ? 28 + leap_year(y) : 30 + ((m + (m > 7)) & 1); }
static TDate days_date(int64_t z)
{
    TDate t; int64_t era, doe, yoe, doy, mp; z += 719468; era = (z >= 0 ? z : z - 146096) / 146097; doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365; doy = doe - (365 * yoe + yoe / 4 - yoe / 100); mp = (5 * doy + 2) / 153;
    t.d = (int)(doy - (153 * mp + 2) / 5 + 1); t.m = (int)(mp < 10 ? mp + 3 : mp - 9); t.y = yoe + era * 400 + (t.m <= 2); return t;
}
static int date_cmp(TDate a, TDate b) { return a.y != b.y ? (a.y < b.y ? -1 : 1) : a.m != b.m ? (a.m < b.m ? -1 : 1) : a.d != b.d ? (a.d < b.d ? -1 : 1) : 0; }
static int day_of_week(int64_t days) { return (int)((days % 7 + 10) % 7) + 1; }   /* 1970-01-01 was a Thursday */
static int day_of_year(TDate t) { return (int)(date_days(t) - date_days((TDate){ t.y, 1, 1 })) + 1; }
static int weeks_in_year(int64_t y) { int d = day_of_week(date_days((TDate){ y, 1, 1 })); return 52 + (d == 4 || (d == 3 && leap_year(y))); }
static int week_of_year(TDate t, int64_t *year)
{
    int w = (day_of_year(t) - day_of_week(date_days(t)) + 10) / 7; *year = t.y;
    if (w < 1) { --*year; return weeks_in_year(*year); }
    if (w > weeks_in_year(t.y)) { ++*year; return 1; }
    return w;
}
static TDate month_balance(int64_t y, int64_t m)   /* m is 1-based and unbounded */
{
    m--; y += m / 12; m %= 12; if (m < 0) { m += 12; y--; } return (TDate){ y, (int)m + 1, 1 };
}
static int date_regulate(TDate *t, int reject)
{
    int n; if (t->m < 1 || t->m > 12) { if (reject) return -1; t->m = t->m < 1 ? 1 : 12; }
    n = month_days(t->y, t->m); if (t->d < 1 || t->d > n) { if (reject) return -1; t->d = t->d < 1 ? 1 : n; }
    return 0;
}

/* ---------- times of day ---------- */
static const TTime midnight = { 0 };
static int64_t time_ns(TTime t) { return ((t.h * INT64_C(3600) + t.mi * 60 + t.s) * 1000 + t.ms) * 1000000 + t.us * 1000 + t.ns; }
static TTime ns_time(int64_t n)   /* 0 <= n < one day */
{
    TTime t; t.ns = (int)(n % 1000); n /= 1000; t.us = (int)(n % 1000); n /= 1000; t.ms = (int)(n % 1000); n /= 1000; t.s = (int)(n % 60); n /= 60; t.mi = (int)(n % 60); t.h = (int)(n / 60); return t;
}
static int time_cmp(TTime a, TTime b) { int64_t x = time_ns(a), y = time_ns(b); return x < y ? -1 : x > y; }
static TInt utc_ns(TDate d, TTime t) { return i_add(i_mul64(i_of(DAY_NS), date_days(d)), i_of(time_ns(t))); }
static void ns_utc(TInt n, TDate *d, TTime *t) { TInt r, q = i_floor(n, i_of(DAY_NS), &r); *d = days_date((int64_t)q.lo); *t = ns_time((int64_t)r.lo); }

/* ---------- limits ---------- */
#define MAX_DAYS INT64_C(100000000)
static TInt max_ns(void) { return i_mul64(i_of(DAY_NS), MAX_DAYS); }
static int ns_valid(TInt n) { return i_cmp(i_abs(n), max_ns()) <= 0; }
static int datetime_valid(TDate d, TTime t)   /* one day more than the instants, without the ends */
{
    int64_t n; if (d.y < -271821 || d.y > 275760) return 0;
    n = date_days(d); return n <= MAX_DAYS && (n > -MAX_DAYS - 1 || (n == -MAX_DAYS - 1 && time_ns(t) > 0));
}
static int date_valid(TDate d) { return datetime_valid(d, (TTime){ 12 }); }
static int yearmonth_valid(TDate d) { return d.y >= -271821 && d.y <= 275760 && !(d.y == -271821 && d.m < 4) && !(d.y == 275760 && d.m > 9); }

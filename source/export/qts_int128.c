/*
 * quickts static linking: 128-bit division helpers.
 *
 * clang lowers division of __int128 to calls to these compiler-rt functions
 * (QuickJS's BigInt divides a 128-bit value by a 64-bit limb). The copies in
 * clang_rt.builtins come in associative COMDAT sections, which the Free
 * Pascal linker does not accept, so they are written here with 64-bit
 * arithmetic only (a 128-bit division here would call itself).
 *
 * Built by the same clang as the QuickJS objects, so the definitions follow
 * the same calling convention as the calls (on Win64: arguments by
 * reference, result in xmm0).
 */

#ifndef QTS_I128_NAME
#define QTS_I128_NAME(n) n
#endif

typedef unsigned long long qts_u64;
typedef unsigned __int128 qts_u128;
typedef __int128 qts_i128;

#define QTS_HI(x) ((qts_u64)((x) >> 64))
#define QTS_LO(x) ((qts_u64)(x))
#define QTS_MK(hi, lo) (((qts_u128)(hi) << 64) | (qts_u128)(qts_u64)(lo))

/* (u1:u0) / v for u1 < v, with the remainder in *r (Hacker's Delight,
   divlu, on 32-bit digits). */
static qts_u64 qts_divlu(qts_u64 u1, qts_u64 u0, qts_u64 v, qts_u64 *r)
{
    const qts_u64 b = 1ULL << 32;
    qts_u64 vn1, vn0, un32, un21, un10, un1, un0, q1, q0, rhat;
    int s;

    s = __builtin_clzll(v);
    v <<= s;
    vn1 = v >> 32;
    vn0 = v & 0xFFFFFFFFULL;
    un32 = s ? (u1 << s) | (u0 >> (64 - s)) : u1;
    un10 = u0 << s;
    un1 = un10 >> 32;
    un0 = un10 & 0xFFFFFFFFULL;

    q1 = un32 / vn1;
    rhat = un32 - q1 * vn1;
    while (q1 >= b || q1 * vn0 > b * rhat + un1) {
        q1--;
        rhat += vn1;
        if (rhat >= b)
            break;
    }
    un21 = un32 * b + un1 - q1 * v;

    q0 = un21 / vn1;
    rhat = un21 - q0 * vn1;
    while (q0 >= b || q0 * vn0 > b * rhat + un0) {
        q0--;
        rhat += vn1;
        if (rhat >= b)
            break;
    }
    *r = (un21 * b + un0 - q0 * v) >> s;
    return q1 * b + q0;
}

/* 64 x 64 -> 128 multiplication without a 128-bit multiply call. */
static qts_u128 qts_mul64(qts_u64 a, qts_u64 b)
{
    qts_u64 a0 = a & 0xFFFFFFFFULL, a1 = a >> 32;
    qts_u64 b0 = b & 0xFFFFFFFFULL, b1 = b >> 32;
    qts_u64 p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    qts_u64 mid = (p00 >> 32) + (p01 & 0xFFFFFFFFULL) + (p10 & 0xFFFFFFFFULL);
    qts_u64 lo = (mid << 32) | (p00 & 0xFFFFFFFFULL);
    qts_u64 hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    return QTS_MK(hi, lo);
}

static qts_u128 qts_udivmod(qts_u128 a, qts_u128 b, qts_u128 *rem)
{
    qts_u64 ah = QTS_HI(a), al = QTS_LO(a), bh = QTS_HI(b), bl = QTS_LO(b);
    qts_u64 qh, ql, r;
    qts_u128 q, t;
    int n;

    if (bh == 0) {
        if (bl == 0) {
            /* division by zero: same as the hardware, stop */
            __builtin_trap();
        }
        if (ah < bl) {
            qh = 0;
            ql = qts_divlu(ah, al, bl, &r);
        } else {
            qh = ah / bl;
            ql = qts_divlu(ah % bl, al, bl, &r);
        }
        *rem = r;
        return QTS_MK(qh, ql);
    }
    if (a < b) {
        *rem = a;
        return 0;
    }
    /* b >= 2^64, so the quotient fits in 64 bits (Hacker's Delight, divlu2) */
    n = __builtin_clzll(bh);
    t = b << n;
    ql = qts_divlu(QTS_HI(a >> 1), QTS_LO(a >> 1), QTS_HI(t), &r);
    ql = (qts_u64)(((qts_u128)ql << n) >> 63);
    if (ql != 0)
        ql--;
    /* t = ql * b, which is <= a, so its high part fits */
    t = qts_mul64(ql, bl);
    t += (qts_u128)(ql * bh) << 64;
    if (a - t >= b) {
        ql++;
        t += b;
    }
    *rem = a - t;
    q = ql;
    return q;
}

qts_u128 QTS_I128_NAME(__udivti3)(qts_u128 a, qts_u128 b)
{
    qts_u128 r;
    return qts_udivmod(a, b, &r);
}

qts_u128 QTS_I128_NAME(__umodti3)(qts_u128 a, qts_u128 b)
{
    qts_u128 r;
    qts_udivmod(a, b, &r);
    return r;
}

qts_i128 QTS_I128_NAME(__divti3)(qts_i128 a, qts_i128 b)
{
    qts_u128 ua = a < 0 ? -(qts_u128)a : (qts_u128)a;
    qts_u128 ub = b < 0 ? -(qts_u128)b : (qts_u128)b;
    qts_u128 r, q = qts_udivmod(ua, ub, &r);
    return (qts_i128)(((a < 0) != (b < 0)) ? -q : q);
}

qts_i128 QTS_I128_NAME(__modti3)(qts_i128 a, qts_i128 b)
{
    qts_u128 ua = a < 0 ? -(qts_u128)a : (qts_u128)a;
    qts_u128 ub = b < 0 ? -(qts_u128)b : (qts_u128)b;
    qts_u128 r;
    qts_udivmod(ua, ub, &r);
    return (qts_i128)(a < 0 ? -r : r);
}

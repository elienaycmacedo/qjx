/* Temporal. O motor compila sem este arquivo; quem quer Temporal liga quicktemporal.c e chama
   JS_AddIntrinsicTemporal em cada contexto. Sem 'host' ha so o fuso UTC, os fusos de deslocamento fixo
   e o calendario ISO; com JS_GetIntlTemporalHost (quickintl.h), os fusos e calendarios do ICU. */
#ifndef QUICKTEMPORAL_H
#define QUICKTEMPORAL_H
#include "quickjs.h"
#ifdef __cplusplus
extern "C" {
#endif

/* inteiro de 128 bits com sinal: os nanossegundos nao cabem em 64, e nem todo alvo tem __int128 */
typedef struct { int64_t hi; uint64_t lo; } TInt;

enum { T_DURATION, T_INSTANT, T_DATE, T_TIME, T_DATETIME, T_YEARMONTH, T_MONTHDAY, T_ZONED, T_COUNT };
enum { TCAL_ISO, TCAL_BUDDHIST, TCAL_CHINESE, TCAL_COPTIC, TCAL_DANGI, TCAL_ETHIOAA, TCAL_ETHIOPIC, TCAL_GREGORY, TCAL_HEBREW, TCAL_INDIAN,
       TCAL_CIVIL, TCAL_TBLA, TCAL_UMALQURA, TCAL_JAPANESE, TCAL_PERSIAN, TCAL_ROC, TCAL_COUNT };
#define ZONE_MAX 64
typedef struct { int64_t y; int m, d; } TDate;
typedef struct { int h, mi, s, ms, us, ns; } TTime;
/* O que cada objeto Temporal guarda. */
typedef struct {
    uint8_t kind, cal;
    TDate date;            /* T_DATE, T_DATETIME, T_YEARMONTH, T_MONTHDAY */
    TTime time;            /* T_TIME, T_DATETIME */
    TInt ns;               /* T_INSTANT, T_ZONED: desde 1970 */
    union { char zone[ZONE_MAX]; double dur[10]; } u;   /* T_ZONED; T_DURATION, de anos a nanossegundos */
} Temporal;

static const char *const cal_names[TCAL_COUNT] = { "iso8601", "buddhist", "chinese", "coptic", "dangi", "ethioaa", "ethiopic", "gregory", "hebrew", "indian",
    "islamic-civil", "islamic-tbla", "islamic-umalqura", "japanese", "persian", "roc" };
/* ns -> ms, para baixo */
static inline int64_t temporal_ms(TInt a)
{
    int neg = a.hi < 0; uint64_t hi = (uint64_t)a.hi, lo = a.lo, q = 0, r = 0; if (neg) { lo = 0 - lo; hi = ~hi + !lo; }
    for (int i = 0; i < 4; i++) { r = r << 32 | (uint32_t)((i < 2 ? hi : lo) >> (i & 1 ? 0 : 32)); q = q << 32 | r / 1000000; r %= 1000000; }
    return neg ? -(int64_t)q - (r != 0) : (int64_t)q;
}
static inline int64_t date_days(TDate t)   /* dias desde 1970 */
{
    int64_t y = t.y - (t.m <= 2), era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400, doy = (153 * (t.m + (t.m > 2 ? -3 : 9)) + 2) / 5 + t.d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static inline int has_calendar(const Temporal *t) { return t && t->kind != T_DURATION && t->kind != T_INSTANT && t->kind != T_TIME; }

/* Um ano de um calendario: o primeiro dia (desde 1970) e os meses. codes: o numero do monthCode, com 128 se bissexto. */
typedef struct { int64_t year, start; int months, days, leap; uint8_t len[13], codes[13]; } TCalYear;
/* um dia num calendario */
typedef struct {
    int64_t year; int month, code, leap, day;     /* code e leap: o monthCode */
    const char *era; int64_t era_year;            /* era NULL: o calendario nao tem */
    int doy, dim, diy, miy, in_leap;
} TCal;

typedef struct JSTemporalHost {
    int (*zone_find)(JSContext *ctx, const char *name, char *out);          /* 1 e o nome como a IANA o escreve */
    int (*zone_same)(JSContext *ctx, const char *a, const char *b);         /* os dois nomes sao do mesmo fuso */
    int (*zone_offset)(JSContext *ctx, const char *zone, int64_t ms, int64_t *offset);   /* em ms; 0, ou -1 com excecao */
    int (*zone_transition)(JSContext *ctx, const char *zone, int64_t ms, int next, int64_t *out);   /* 1, 0 se nao ha, -1 com excecao */
    void (*zone_default)(JSContext *ctx, char *out);
    int (*cal_year)(JSContext *ctx, int cal, int64_t year, TCalYear *out);  /* chinese, dangi, islamic-umalqura e persian; 0, ou -1 com excecao */
    JSValue (*locale_string)(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
} JSTemporalHost;

JS_EXTERN int JS_AddIntrinsicTemporal(JSContext *ctx, const JSTemporalHost *host);   /* 0, ou -1 com excecao */
#ifdef __cplusplus
}
#endif
#endif

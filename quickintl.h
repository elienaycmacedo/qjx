/* Intl (ECMA-402) over ICU. The engine builds without this file; to get Intl, link quickintl.c,
   quickintl_icu.cpp and ICU, and call the function below on each context. Nothing from ICU is loaded here:
   only on first use. */
#ifndef QUICKINTL_H
#define QUICKINTL_H
#include "quickjs.h"
#ifdef __cplusplus
extern "C" {
#endif
JS_EXTERN int JS_AddIntrinsicIntl(JSContext *ctx);   /* 0, or -1 with an exception */
/* The process's local time zone, in every runtime, for Date, Intl and Temporal: an IANA name; NULL or "" goes back to the system's. An unknown name
   changes nothing, and the result is 0. Without this call, the process's TZ variable applies. */
JS_EXTERN int JS_SetLocalZone(const char *name);
struct JSTemporalHost;
JS_EXTERN const struct JSTemporalHost *JS_GetIntlTemporalHost(void);   /* time zones and calendars for JS_AddIntrinsicTemporal */
#ifdef __cplusplus
}
#endif
#endif

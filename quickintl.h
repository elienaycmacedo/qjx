/* Intl (ECMA-402) sobre o ICU. O motor compila sem este arquivo; quem quer Intl liga quickintl.c,
   quickintl_icu.cpp e o ICU, e chama a funcao abaixo em cada contexto. Nada do ICU e carregado aqui:
   so no primeiro uso. */
#ifndef QUICKINTL_H
#define QUICKINTL_H
#include "quickjs.h"
#ifdef __cplusplus
extern "C" {
#endif
JS_EXTERN int JS_AddIntrinsicIntl(JSContext *ctx);   /* 0, ou -1 com excecao */
/* Fuso local do processo, em todos os runtimes, para Date, Intl e Temporal: um nome da IANA; NULL ou "" volta ao do sistema. Um nome desconhecido
   nao muda nada, e a volta e 0. Sem esta chamada vale a variavel TZ do processo. */
JS_EXTERN int JS_SetLocalZone(const char *name);
struct JSTemporalHost;
JS_EXTERN const struct JSTemporalHost *JS_GetIntlTemporalHost(void);   /* fusos e calendarios para JS_AddIntrinsicTemporal */
#ifdef __cplusplus
}
#endif
#endif

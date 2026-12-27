/* O que o ICU so oferece em C++: trocar apelidos de idioma, escrita, regiao, variante e extensoes (UTS 35). */
#include "unicode/locid.h"
#include "unicode/bytestream.h"
/* tag BCP 47 ja validada -> tag canonica. Devolve o tamanho, ou -1. */
extern "C" int quickintl_canonicalize(const char *tag, char *out, int size)
{
    UErrorCode e = U_ZERO_ERROR; icu::Locale l = icu::Locale::forLanguageTag(tag, e); icu::CheckedArrayByteSink sink(out, size - 1);
    l.canonicalize(e); l.toLanguageTag(sink, e);
    if (U_FAILURE(e) || sink.Overflowed() || l.isBogus()) return -1;
    out[sink.NumberOfBytesWritten()] = 0; return sink.NumberOfBytesWritten();
}

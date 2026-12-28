/* What ICU only offers in C++: replacing aliases of language, script, region, variant and extensions (UTS 35). */
#include "unicode/locid.h"
#include "unicode/bytestream.h"
/* an already validated BCP 47 tag -> the canonical tag. Returns the length, or -1. */
extern "C" int quickintl_canonicalize(const char *tag, char *out, int size)
{
    UErrorCode e = U_ZERO_ERROR; icu::Locale l = icu::Locale::forLanguageTag(tag, e); icu::CheckedArrayByteSink sink(out, size - 1);
    l.canonicalize(e); l.toLanguageTag(sink, e);
    if (U_FAILURE(e) || sink.Overflowed() || l.isBogus()) return -1;
    out[sink.NumberOfBytesWritten()] = 0; return sink.NumberOfBytesWritten();
}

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

/* A Chinese calendar whose fields come from chinese_years in the years it covers, so that
   DateTimeFormat agrees with Temporal. ICU's own calendar computes those years by astronomy. */
#include <stdint.h>
#include <string.h>
#include "unicode/udat.h"
#include "unicode/datefmt.h"
#include "chnsecal.h"
#include "quickintl_chinese.h"
namespace {
int64_t civil_days(int64_t y, int m, int d)   /* days from 1970-01-01 */
{
    y -= m <= 2; int64_t era = (y >= 0 ? y : y - 399) / 400; int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
int64_t civil_year(int64_t days)
{
    days += 719468; int64_t era = (days >= 0 ? days : days - 146096) / 146097, doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    return yoe + era * 400 + (mp >= 10);
}
int64_t new_year(int64_t y) { return civil_days(y, 1, 1) + (int64_t)(chinese_years[y - CHINESE_FIRST] >> 17); }
class TableChinese : public icu::ChineseCalendar {
public:
    TableChinese(const icu::Locale &l, UErrorCode &e) : ChineseCalendar(l, e) {}
    TableChinese(const TableChinese &o) = default;
    TableChinese *clone() const override { return new TableChinese(*this); }
protected:
    void handleComputeFields(int32_t jd, UErrorCode &e) override
    {
        ChineseCalendar::handleComputeFields(jd, e); if (U_FAILURE(e)) return;
        int64_t d = (int64_t)jd - 2440588, g = civil_year(d), year = g, at, icu_year; uint32_t v; int leap, i, n, month;
        if (g < CHINESE_FIRST || (g <= CHINESE_LAST && d < new_year(g))) year = g - 1;
        if (year < CHINESE_FIRST || year > CHINESE_LAST) return;
        v = chinese_years[year - CHINESE_FIRST]; leap = (int)(v >> 13 & 15); at = d - new_year(year);
        for (i = 0, n = 12 + (leap != 0); i < n; i++) { int len = 29 + (int)(v >> i & 1); if (at < len) break; at -= len; }
        if (i == n) return;   /* past the year: cannot happen, the next year starts there */
        icu_year = civil_year(d - internalGet(UCAL_DAY_OF_YEAR) + 1);
        month = !leap || i + 1 < leap ? i + 1 : i + 1 == leap ? leap - 1 : i;
        internalSet(UCAL_MONTH, month - 1); internalSet(UCAL_ORDINAL_MONTH, i); internalSet(UCAL_IS_LEAP_MONTH, leap && i + 1 == leap);
        internalSet(UCAL_DAY_OF_MONTH, (int32_t)at + 1); internalSet(UCAL_DAY_OF_YEAR, (int32_t)(d - new_year(year)) + 1);
        if (year != icu_year) {   /* the new year falls on another day than ICU's */
            int32_t shift = (int32_t)(year - icu_year), cycle = (internalGet(UCAL_ERA) - 1) * 60 + internalGet(UCAL_YEAR) - 1 + shift;
            internalSet(UCAL_EXTENDED_YEAR, internalGet(UCAL_EXTENDED_YEAR) + shift);
            internalSet(UCAL_ERA, (cycle >= 0 ? cycle : cycle - 59) / 60 + 1); internalSet(UCAL_YEAR, cycle - ((cycle >= 0 ? cycle : cycle - 59) / 60) * 60 + 1);
        }
    }
};
}
/* Gives a formatter of the Chinese calendar the table's calendar, in the same zone. */
extern "C" void quickintl_chinese_format(UDateFormat *f)
{
    icu::DateFormat *df = reinterpret_cast<icu::DateFormat *>(f); const icu::Calendar *old = df->getCalendar(); UErrorCode e = U_ZERO_ERROR;
    if (!old || strcmp(old->getType(), "chinese")) return;
    TableChinese c(icu::Locale::getRoot(), e); if (U_FAILURE(e)) return;
    c.setTimeZone(old->getTimeZone()); c.setLenient(old->isLenient()); c.setFirstDayOfWeek(old->getFirstDayOfWeek(e)); c.setMinimalDaysInFirstWeek(old->getMinimalDaysInFirstWeek());
    if (U_SUCCESS(e)) df->setCalendar(c);
}

/* The local time zone of Date, as an ICU time zone alone: through a UCalendar, the first offset
   also loaded the week data of the default locale and ICU's likely subtags, tens of millions of
   instructions that a program using Date pays for nothing. */
#include "unicode/basictz.h"
#include "unicode/tztrans.h"
#include "unicode/ucal.h"
extern "C" void *quickintl_zone_open(const UChar *id)   /* NULL: the system's zone */
{
    return id ? icu::TimeZone::createTimeZone(icu::UnicodeString(id)) : icu::TimeZone::createDefault();
}
extern "C" void quickintl_zone_close(void *z) { delete (icu::TimeZone *)z; }
/* raw and DST offsets at the UTC time t, or at the local time t with both options UCAL_TZ_LOCAL_FORMER; 0, or -1 */
extern "C" int quickintl_zone_offset(void *z, double t, int local, int32_t *raw, int32_t *dst)
{
    UErrorCode e = U_ZERO_ERROR; const icu::TimeZone *tz = (const icu::TimeZone *)z;
    if (!local) { tz->getOffset(t, false, *raw, *dst, e); return U_FAILURE(e) ? -1 : 0; }
    const icu::BasicTimeZone *b = dynamic_cast<const icu::BasicTimeZone *>(tz);
    if (!b) return -1;
    b->getOffsetFromLocal(t, UCAL_TZ_LOCAL_FORMER, UCAL_TZ_LOCAL_FORMER, *raw, *dst, e); return U_FAILURE(e) ? -1 : 0;
}
/* the change of offset at or before t (next 0), or after t (next 1); 1 with *out, or 0 */
extern "C" int quickintl_zone_transition(void *z, double t, int next, double *out)
{
    const icu::BasicTimeZone *b = dynamic_cast<const icu::BasicTimeZone *>((const icu::TimeZone *)z); icu::TimeZoneTransition tzt;
    if (!b || !(next ? b->getNextTransition(t, false, tzt) : b->getPreviousTransition(t, true, tzt))) return 0;
    *out = tzt.getTime(); return 1;
}
/* the long name of the zone, standard or daylight, in the locale; its length, or -1 */
extern "C" int quickintl_zone_name(void *z, int daylight, const char *locale, UChar *out, int size)
{
    UErrorCode e = U_ZERO_ERROR; icu::UnicodeString s;
    ((const icu::TimeZone *)z)->getDisplayName(daylight != 0, icu::TimeZone::LONG, icu::Locale(locale), s);
    return s.extract(out, size, e) >= size || U_FAILURE(e) ? -1 : s.length();
}

/* The Chinese calendar of 1900 to 2102, as China publishes it: the Purple Mountain Observatory
   to 2025, the Hong Kong Observatory to 2100, and China's rules (GB/T 33661-2017) after that.
   ICU computes these years by astronomy and differs in a few, such as the leap month of 1987
   and the months of 2026 to 2030.
   The table comes from ICU4X (china_data.rs and qing_data.rs), under its license, below.
   Each entry: bit i of the low 13 bits is set when month i (from 0) has 30 days; bits 13 to 16
   are the ordinal of the leap month, from 1, or 0; bits 17 to 22 are the day of the new year,
   counted from January 1 (0) of that year. */
/* ICU4X's license:

   UNICODE LICENSE V3

   COPYRIGHT AND PERMISSION NOTICE

   Copyright © 2020-2024 Unicode, Inc.

   NOTICE TO USER: Carefully read the following legal agreement. BY
   DOWNLOADING, INSTALLING, COPYING OR OTHERWISE USING DATA FILES, AND/OR
   SOFTWARE, YOU UNEQUIVOCALLY ACCEPT, AND AGREE TO BE BOUND BY, ALL OF THE
   TERMS AND CONDITIONS OF THIS AGREEMENT. IF YOU DO NOT AGREE, DO NOT
   DOWNLOAD, INSTALL, COPY, DISTRIBUTE OR USE THE DATA FILES OR SOFTWARE.

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of data files and any associated documentation (the "Data Files") or
   software and any associated documentation (the "Software") to deal in the
   Data Files or Software without restriction, including without limitation
   the rights to use, copy, modify, merge, publish, distribute, and/or sell
   copies of the Data Files or Software, and to permit persons to whom the
   Data Files or Software are furnished to do so, provided that either (a)
   this copyright and permission notice appear with all copies of the Data
   Files or Software, or (b) this copyright and permission notice appear in
   associated Documentation.

   THE DATA FILES AND SOFTWARE ARE PROVIDED "AS IS", WITHOUT WARRANTY OF ANY
   KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
   MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT OF
   THIRD PARTY RIGHTS.

   IN NO EVENT SHALL THE COPYRIGHT HOLDER OR HOLDERS INCLUDED IN THIS NOTICE
   BE LIABLE FOR ANY CLAIM, OR ANY SPECIAL INDIRECT OR CONSEQUENTIAL DAMAGES,
   OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
   WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION,
   ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THE DATA
   FILES OR SOFTWARE.

   Except as contained in this notice, the name of a copyright holder shall
   not be used in advertising or otherwise to promote the sale, use or other
   dealings in these Data Files or Software without prior written
   authorization of the copyright holder.

   SPDX-License-Identifier: Unicode-3.0
*/
#define CHINESE_FIRST 1900
#define CHINESE_LAST 2102
static const uint32_t chinese_years[CHINESE_LAST - CHINESE_FIRST + 1] = {
    0x3d36d2, 0x620752, 0x4c0ea5, 0x38d64a, 0x5c064b, 0x440a9b, 0x30b556, 0x56056a, 0x400b59,
    0x2a7752, 0x500752, 0x3afb25, 0x600b25, 0x480a4b, 0x32d4ab, 0x5802ad, 0x42056b, 0x2c6b69,
    0x520da9, 0x3f1d92, 0x640e92, 0x4c0d25, 0x36da4d, 0x5c0a56, 0x4602b6, 0x2eb5b5, 0x5606d4,
    0x400ea9, 0x2c7e92, 0x500e92, 0x3aed26, 0x5e052b, 0x480a57, 0x32d2b6, 0x580b5a, 0x4406d4,
    0x2e8ec9, 0x520749, 0x3d1693, 0x620a93, 0x4c052b, 0x34ea5b, 0x5a0aad, 0x46056a, 0x30bb55,
    0x560ba4, 0x400b49, 0x2a7a93, 0x500a95, 0x39152d, 0x5e0536, 0x480aad, 0x34d5aa, 0x5805b2,
    0x420da5, 0x2e9d4a, 0x540d4a, 0x3d2a95, 0x600a97, 0x4c0556, 0x36eab5, 0x5a0ad5, 0x4606d2,
    0x30aea5, 0x560ea5, 0x40064a, 0x288c97, 0x4e0a9b, 0x3b155a, 0x5e056a, 0x480b69, 0x34d752,
    0x5a0b52, 0x420b25, 0x2cb64b, 0x520a4b, 0x3d34ab, 0x6002ad, 0x4a056d, 0x36eb69, 0x5c0da9,
    0x460d92, 0x30bd25, 0x560d25, 0x417a4d, 0x640a56, 0x4e02b6, 0x38e5b5, 0x5e06d5, 0x480ea9,
    0x34de92, 0x5a0e92, 0x440d26, 0x2c8a56, 0x500a57, 0x3d34d6, 0x62035a, 0x4a06d5, 0x36d6c9,
    0x5c0749, 0x460693, 0x2eb52b, 0x54052b, 0x3e0a5b, 0x2a755a, 0x4e056a, 0x391b55, 0x600ba4,
    0x4a0b49, 0x32da93, 0x580a95, 0x42052d, 0x2caaad, 0x500ab5, 0x3d55aa, 0x6205d2, 0x4c0da5,
    0x36fd4a, 0x5c0d4a, 0x460c95, 0x30b52e, 0x540556, 0x3e0ab5, 0x2a75b2, 0x5006d2, 0x38eea5,
    0x5e0725, 0x48064b, 0x32cc97, 0x560cab, 0x42055a, 0x2c8ad6, 0x520b69, 0x3d9752, 0x620b52,
    0x4c0b25, 0x36fa4b, 0x5a0a4b, 0x4404ab, 0x2ec55b, 0x5405ad, 0x3e0b6a, 0x2a7b52, 0x500d92,
    0x3b1d25, 0x5e0d25, 0x480a55, 0x32d4ad, 0x5804b6, 0x4005b5, 0x2c8daa, 0x520ec9, 0x3f3e92,
    0x620e92, 0x4c0d26, 0x36ea56, 0x5a0a57, 0x440556, 0x2ea6d5, 0x540755, 0x400749, 0x288e93,
    0x4e0693, 0x39152b, 0x5e052b, 0x460a5b, 0x32d55a, 0x58056a, 0x420b65, 0x2cb74a, 0x520b4a,
    0x3d3a95, 0x620a95, 0x4a052d, 0x34eaad, 0x5a0ab5, 0x4605aa, 0x2eaba5, 0x540da5, 0x400d4a,
    0x2a9c95, 0x4e0c96, 0x39194e, 0x5e0556, 0x480ab5, 0x32d5b2, 0x5806d2, 0x420ea5, 0x2eae4a,
    0x50068b, 0x3b2c97, 0x6004ab, 0x4a055b, 0x34ead6, 0x5a0b6a, 0x460752, 0x30b725, 0x540b45,
    0x3e0a8b, 0x28749b, 0x4e04ab, 0x39095b, 0x5e05ad,
};

/* BCP 47 tags, locale lists, resolution, Intl.Locale and supportedValuesOf. */

/* ---------- the shape of a tag (UTS 35, unicode_bcp47_locale_id) ---------- */
static int alpha(int c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }
static int digit(int c) { return c >= '0' && c <= '9'; }
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int all(const char *s, int n, int letters, int digits) { for (int i = 0; i < n; i++) if (!(letters && alpha(s[i])) && !(digits && digit(s[i]))) return 0; return 1; }
static int is_language(const char *s, int n) { return (n == 2 || n == 3 || (n >= 5 && n <= 8)) && all(s, n, 1, 0); }
static int is_script(const char *s, int n) { return n == 4 && all(s, n, 1, 0); }
static int is_region(const char *s, int n) { return (n == 2 && all(s, n, 1, 0)) || (n == 3 && all(s, n, 0, 1)); }
static int is_variant(const char *s, int n) { return (n >= 5 && n <= 8 && all(s, n, 1, 1)) || (n == 4 && digit(*s) && all(s, n, 1, 1)); }
/* the type of a -u- key: groups of 3 to 8 letters or digits separated by '-' */
static int is_type(const char *s)
{
    for (;;) { int n = (int)strcspn(s, "-"); if (n < 3 || n > 8 || !all(s, n, 1, 1)) return 0; if (!s[n]) return 1; s += n + 1; }
}
static int same_text(const char *a, const char *b, int n) { for (; n; n--, a++, b++) if (lower(*a) != lower(*b)) return 0; return 1; }
/* Reads language, script, region and variants from *p; *p is left at what remains (the start of a subtag, or the end). */
static int scan_language(const char **p)
{
    const char *s = *p, *first = NULL; int n = (int)strcspn(s, "-");
#define NEXT (s += n, s += *s == '-', n = (int)strcspn(s, "-"))
    if (!is_language(s, n)) return 0;
    NEXT; if (is_script(s, n)) NEXT;
    if (is_region(s, n)) NEXT;
    for (; is_variant(s, n); NEXT) {
        if (!first) first = s;
        for (const char *v = first; v < s; v += strcspn(v, "-") + 1) if ((int)strcspn(v, "-") == n && same_text(v, s, n)) return 0;
    }
    *p = s; return 1;
}
static int tag_valid(const char *s)
{
    int n; uint64_t seen = 0; const char *t;
    for (t = s; *t; t++) if (!alpha(*t) && !digit(*t) && *t != '-') return 0;
    if (t == s || t[-1] == '-' || strstr(s, "--") || t - s >= TAG_MAX - 32 || !scan_language(&s)) return 0;
    while (*s) {
        int c = lower(*s), any = 0; n = (int)strcspn(s, "-");
        if (n != 1) return 0;
        if (c != 'x') { uint64_t bit = 1ull << (digit(c) ? c - '0' : c - 'a' + 10); if (seen & bit) return 0; seen |= bit; }
        NEXT;
        if (c == 'x') { for (; *s; NEXT, any = 1) if (n > 8 || !n) return 0; return any; }
        if (c == 'u') {
            for (; n > 2; NEXT, any = 1) if (n > 8) return 0;
            while (n == 2) { if (!alpha(s[1])) return 0; any = 1; NEXT; for (; n > 2; NEXT) if (n > 8) return 0; }
        } else if (c == 't') {
            if (alpha(*s) && n > 1 && !(n == 2 && digit(s[1]))) { if (!scan_language(&s)) return 0; n = (int)strcspn(s, "-"); any = 1; }
            while (n == 2 && alpha(*s) && digit(s[1])) { int k = 0; NEXT; for (; n > 2; NEXT, k++) if (n > 8) return 0; if (!k) return 0; any = 1; }
        } else for (; n > 1; NEXT, any = 1) if (n > 8) return 0;
        if (!any || (*s && n != 1)) return 0;
    }
#undef NEXT
    return 1;
}
static int tag_error(JSContext *ctx, const char *s) { JS_ThrowRangeError(ctx, "invalid language tag: %s", s); return -1; }
static const char *tag_ext(const char *s, char c, int *n);
static void tag_set_key(char *s, const char *key, const char *val);
/* ICU replaces "yes" with "true" in every -u- key; by UTS 35, that only applies to five. */
static void keep_yes(const char *low, char *out)
{
    int n, k; const char *u = tag_ext(low, 'u', &n), *e; char key[3] = "", old[TAG_MAX];
    if (!u) return;
    for (e = u + n; u < e; u += k + 1) {
        k = (int)strcspn(u, "-");
        if (k == 2) memcpy(key, u, 2);
        else if (k == 3 && !memcmp(u, "yes", 3) && u[-3] == key[0] && u[-2] == key[1] && u[-4] == '-' && (u + 3 >= e || strcspn(u + 4, "-") == 2) && enum_find("kb|kc|kh|kk|kn", key, 2) < 0) {
            strcpy(old, out); tag_set_key(old, key, NULL); if (strcmp(old, out)) tag_set_key(out, key, "yes");
        }
    }
}
static int tag_canonical(JSContext *ctx, const char *s, char *out)   /* out[TAG_MAX] */
{
    char low[TAG_MAX]; int i;
    if (!tag_valid(s)) return tag_error(ctx, s);
    for (i = 0; s[i]; i++) low[i] = lower(s[i]);
    low[i] = 0; if (quickintl_canonicalize(low, out, TAG_MAX) < 0) return tag_error(ctx, s);
    keep_yes(low, out); return 0;
}

/* ---------- pieces of a canonical tag ---------- */
static const char *tag_ext(const char *s, char c, int *n)   /* the content after "-c-" */
{
    const char *p = NULL; int k;
    for (;; s += k + 1) {
        k = (int)strcspn(s, "-");
        if (k == 1) { if (p) { *n = (int)(s - 1 - p); return p; } if (*s == c && s[1]) { p = s + 2; if (c == 'x') { *n = (int)strlen(p); return p; } } else if (*s == 'x') return NULL; }
        if (!s[k]) { if (p) *n = (int)(s + k - p); return p; }
    }
}
static int tag_base(const char *s) { const char *t = s; for (;;) { int k = (int)strcspn(t, "-"); if (k == 1) return (int)(t - 1 - s); if (!t[k]) return (int)(t + k - s); t += k + 1; } }   /* the length without the extensions */
static int tag_key(const char *s, const char *key, char *out, int size)   /* 1 if the -u- key exists; out may be left empty */
{
    int n, k; const char *p = tag_ext(s, 'u', &n), *e, *v = NULL;
    if (!p) return 0;
    for (e = p + n; p < e; p += k + 1) {
        k = (int)strcspn(p, "-");
        if (k == 2) { if (v) break; if (!memcmp(p, key, 2)) v = p + 3; }
    }
    if (!v) return 0;
    n = v < p ? (int)(p - 1 - v) : 0; snprintf(out, size, "%.*s", n, v); return 1;
}
static void tag_set_key(char *s, const char *key, const char *val)   /* replaces or adds the key; a NULL val only removes it. The final order is ICU's */
{
    char out[TAG_MAX], rest[TAG_MAX]; int n, k, base, len = 0; const char *u = tag_ext(s, 'u', &n), *p, *e, *key0 = NULL, *key1 = NULL;
    if (u) {
        for (p = u, e = u + n; p < e; p += k + 1) { k = (int)strcspn(p, "-"); if (k == 2) { if (key0 && !key1) key1 = p; if (!memcmp(p, key, 2)) key0 = p; } }
        if (key0 && !key1) key1 = e + 1;
        if (!key0) { key0 = key1 = e + 1; }
        len = snprintf(rest, sizeof rest, "%.*s", (int)(key0 - u), u); if (len && rest[len - 1] == '-') len--;
        if (key1 < e) len += snprintf(rest + len, sizeof rest - len, "%s%.*s", len ? "-" : "", (int)(e - key1), key1);
        rest[len] = 0; base = (int)(u - s) - 3; e = u + n;
    } else { base = tag_base(s); e = s + base; *rest = 0; }
    if (val) len += snprintf(rest + len, sizeof rest - len, "%s%s%s%s", len ? "-" : "", key, *val ? "-" : "", val);
    snprintf(out, sizeof out, "%.*s%s%s%s", base, s, len ? "-u-" : "", rest, e); strcpy(s, out);
}
static void tag_to_icu(const char *tag, char *id, int size) { UErrorCode e = U_ZERO_ERROR; uloc_forLanguageTag(tag, id, size, NULL, &e); if (U_FAILURE(e) || e == U_STRING_NOT_TERMINATED_WARNING) *id = 0; }
static void icu_to_tag(const char *id, char *tag, int size) { UErrorCode e = U_ZERO_ERROR; uloc_toLanguageTag(id, tag, size, 0, &e); if (U_FAILURE(e) || e == U_STRING_NOT_TERMINATED_WARNING) *tag = 0; }

/* ---------- available locales ---------- */
static int listed(int kind, const char *id)
{
    int lo = 0, hi = kind == I_COLLATOR ? ucol_countAvailable() : uloc_countAvailable();
    while (lo < hi) { int m = (lo + hi) / 2, c = strcmp(id, kind == I_COLLATOR ? ucol_getAvailable(m) : uloc_getAvailable(m)); if (!c) return 1; if (c < 0) hi = m; else lo = m + 1; }
    return 0;
}
static int available(int kind, const char *tag, int n)   /* tag[0..n): language, script and region */
{
    char t[LOC_MAX], id[LOC_MAX], full[LOC_MAX], script[8], region[8]; UErrorCode e = U_ZERO_ERROR;
    if (n >= LOC_MAX) return 0;
    memcpy(t, tag, n); t[n] = 0; tag_to_icu(t, id, sizeof id);
    if (!*id) return 0;
    if (listed(kind, id)) return 1;
    if (kind == I_COLLATOR && !strcmp(id, uloc_getDefault()) && listed(I_NUMBER, id)) return 1;   /* the default locale is valid in every service */
    /* zh-TW exists as zh_Hant_TW */
    if (!uloc_getCountry(id, region, sizeof region, &e) || uloc_getScript(id, script, sizeof script, &e)) return 0;
    uloc_addLikelySubtags(id, full, sizeof full, &e); return U_SUCCESS(e) && listed(kind, full);
}
static int best_available(int kind, const char *tag)   /* the length of the longest available prefix, or 0 */
{
    int n = tag_base(tag);
    while (n > 0) { if (available(kind, tag, n)) return n; while (n > 0 && tag[n - 1] != '-') n--; if (n > 2 && tag[n - 3] == '-') n -= 2; n--; }
    return 0;
}
static void default_locale(char *out, int size)
{
    char tag[LOC_MAX]; int n; icu_to_tag(uloc_getDefault(), tag, sizeof tag); n = *tag ? best_available(I_NUMBER, tag) : 0;
    if (n) snprintf(out, size, "%.*s", n, tag); else snprintf(out, size, "en-US");
}

/* ---------- CanonicalizeLocaleList ---------- */
typedef struct { char tag[TAG_MAX]; } Locale;
static JSValue locale_text(JSContext *ctx, JSValueConst v) { Locale *l = JS_GetOpaque(v, intl_id(I_LOCALE)); return l ? JS_NewString(ctx, l->tag) : JS_ToString(ctx, v); }
static int list_add(JSContext *ctx, Texts *t, JSValue v)   /* consumes v, a string */
{
    char tag[TAG_MAX]; size_t n; const char *s = JS_IsException(v) ? NULL : JS_ToCStringLen(ctx, &n, v); int k;
    JS_FreeValue(ctx, v); if (!s) return -1;
    k = strlen(s) != n ? tag_error(ctx, s) : tag_canonical(ctx, s, tag); JS_FreeCString(ctx, s);
    if (k) return -1;
    for (int i = 0; i < t->n; i++) if (!strcmp(t->s[i], tag)) return 0;
    texts_add(t, tag); return 0;
}
static int locale_list(JSContext *ctx, JSValueConst v, Texts *t)
{
    JSValue o; int64_t n; memset(t, 0, sizeof *t);
    if (JS_IsUndefined(v)) return 0;
    if (JS_IsString(v) || JS_GetOpaque(v, intl_id(I_LOCALE))) { if (!list_add(ctx, t, locale_text(ctx, v))) return 0; goto fail; }
    o = JS_ToObject(ctx, v); if (JS_IsException(o)) return -1;
    if (JS_GetLength(ctx, o, &n)) goto bad;
    for (int64_t i = 0; i < n; i++) {
        JSValue num = JS_NewInt64(ctx, i), e, s; JSAtom a = JS_ValueToAtom(ctx, num); int has = JS_HasProperty(ctx, o, a); JS_FreeValue(ctx, num);
        if (has <= 0) { JS_FreeAtom(ctx, a); if (has < 0) goto bad; continue; }
        e = JS_GetProperty(ctx, o, a); JS_FreeAtom(ctx, a); if (JS_IsException(e)) goto bad;
        if (!JS_IsString(e) && !JS_IsObject(e)) { JS_FreeValue(ctx, e); JS_ThrowTypeError(ctx, "locale value must be a string or object"); goto bad; }
        s = locale_text(ctx, e); JS_FreeValue(ctx, e); if (list_add(ctx, t, s)) goto bad;
    }
    JS_FreeValue(ctx, o); return 0;
bad: JS_FreeValue(ctx, o);
fail: texts_free(t); return -1;
}
static JSValue get_canonical_locales(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a) { Texts t; return locale_list(ctx, a[0], &t) ? JS_EXCEPTION : texts_array(ctx, &t, 0); }
static JSValue supported_locales_of(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int kind)
{
    Texts t, r = { 0 }; JSValue o;
    if (locale_list(ctx, a[0], &t)) return JS_EXCEPTION;
    o = argc > 1 ? options_object(ctx, a[1], 1) : JS_UNDEFINED;
    if (JS_IsException(o) || (JS_IsObject(o) && opt_enum(ctx, o, "localeMatcher", "lookup|best fit", 1) == FAIL)) { JS_FreeValue(ctx, o); texts_free(&t); return JS_EXCEPTION; }
    JS_FreeValue(ctx, o);
    for (int i = 0; i < t.n; i++) if (best_available(kind, t.s[i])) texts_add(&r, t.s[i]);
    texts_free(&t); return texts_array(ctx, &r, 0);
}
#define SUPPORTED(name, kind) static const JSCFunctionListEntry supported_of_##name[] = { JS_CFUNC_MAGIC_DEF("supportedLocalesOf", 1, supported_locales_of, kind) }

/* ---------- ResolveLocale ---------- */
/* A -u- key that the service uses. opt: the requested option ("" if none); val: what applied ("" = none). */
typedef struct { char key[3], opt[40], val[40]; } Key;
static int numbering_ok(const char *s)
{
    UErrorCode e = U_ZERO_ERROR; UNumberingSystem *n = unumsys_openByName(s, &e); int ok = U_SUCCESS(e) && !unumsys_isAlgorithmic(n) && strcmp(s, "native") && strcmp(s, "traditio") && strcmp(s, "traditional") && strcmp(s, "finance");
    if (n) unumsys_close(n);
    return ok;
}
/* The values of a key in ICU, already with BCP 47 names. common: only those used in the locale. */
/* The BCP 47 name of an ICU calendar or collation (the types of "ca" and "co" in CLDR's bcp47
   data), for the names that ICU gives. uloc_toUnicodeLocaleType gives the same, but its first call
   reads every key and type of CLDR, time zones included: tens of millions of instructions at the
   first DateTimeFormat. It is left for a name that is not here. */
static const char *unicode_type(const char *key, const char *s)
{
    static const char calendars[] = "buddhist|chinese|coptic|dangi|ethiopic|hebrew|indian|islamic|islamic-civil|islamic-rgsa|islamic-tbla|islamic-umalqura|iso8601|japanese|persian|roc";
    static const char collations[] = "big5han|compat|direct|ducet|emoji|eor|phonetic|pinyin|reformed|search|searchjl|standard|stroke|unihan|zhuyin";
    static const char *const renamed[][3] = { { "ca", "gregorian", "gregory" }, { "ca", "ethiopic-amete-alem", "ethioaa" }, { "co", "dictionary", "dict" },
        { "co", "gb2312han", "gb2312" }, { "co", "phonebook", "phonebk" }, { "co", "traditional", "trad" } };
    const char *r = NULL;
    for (size_t i = 0; i < countof(renamed); i++) if (!strcmp(key, renamed[i][0]) && !strcmp(s, renamed[i][1])) r = renamed[i][2];
    if (!r && enum_find(!strcmp(key, "ca") ? calendars : collations, s, strlen(s)) >= 0) r = s;
    return r ? r : uloc_toUnicodeLocaleType(key, s);
}
static void keyword_values(Texts *t, const char *key, const char *id, int common)
{
    UErrorCode e = U_ZERO_ERROR; const char *s; UEnumeration *u;
    u = !strcmp(key, "ca") ? ucal_getKeywordValuesForLocale("calendar", id, common, &e) : ucol_getKeywordValuesForLocale("collation", id, common, &e);
    while (U_SUCCESS(e) && (s = uenum_next(u, NULL, &e))) {
        const char *b = unicode_type(key, s);
        if (b && strcmp(b, "standard") && strcmp(b, "search") && strcmp(b, "unknown") && (common || (strcmp(b, "islamic") && strcmp(b, "islamic-rgsa")))) texts_add(t, b);
    }
    if (u) uenum_close(u);
}
static int key_ok(const char *id, const char *key, const char *v)
{
    if (!strcmp(key, "nu")) return numbering_ok(v);
    if (!strcmp(key, "hc")) return enum_find("h11|h12|h23|h24", v, strlen(v)) >= 0;
    if (!strcmp(key, "kn")) return !strcmp(v, "true") || !strcmp(v, "false");
    if (!strcmp(key, "kf")) return enum_find("upper|lower|false", v, strlen(v)) >= 0;
    Texts t = { 0 }; int ok = 0; keyword_values(&t, key, !strcmp(key, "ca") ? "und" : id, 0);
    for (int i = 0; i < t.n; i++) ok |= !strcmp(t.s[i], v);
    texts_free(&t); return ok;
}
/* Consumes t. locale gets the tag that resolvedOptions shows; id, the ICU name without the keys. */
static int resolve_locale(JSContext *ctx, int kind, Texts *t, Key *keys, int nkeys, char *locale, char *id)
{
    const char *tag = NULL; int n = 0;
    if (t->oom) { texts_free(t); JS_ThrowOutOfMemory(ctx); return -1; }
    for (int i = 0; i < t->n && !n; i++) if ((n = best_available(kind, t->s[i]))) tag = t->s[i];
    if (n) snprintf(locale, LOC_MAX, "%.*s", n, tag); else default_locale(locale, LOC_MAX);
    tag_to_icu(locale, id, LOC_MAX);
    for (Key *k = keys; k < keys + nkeys; k++) {
        char v[40]; int from = 0; const char *b; *k->val = 0;
        if (tag && tag_key(tag, k->key, v, sizeof v)) {
            if (!*v) strcpy(v, "true");
            if (!strcmp(k->key, "ca") && !strcmp(v, "islamic")) strcat(v, "-tbla");
            if (key_ok(id, k->key, v)) { strcpy(k->val, v); from = 1; }
        }
        if (*k->opt) {
            for (char *p = k->opt; *p; p++) *p = lower(*p);
            b = uloc_toUnicodeLocaleType(k->key, k->opt); snprintf(v, sizeof v, "%s", b && strcmp(b, "yes") ? b : k->opt);
            if (!strcmp(k->key, "ca") && !strcmp(v, "islamic")) strcat(v, "-tbla");
            if (key_ok(id, k->key, v) && strcmp(v, k->val)) { strcpy(k->val, v); from = 0; }
        }
        if (from) tag_set_key(locale, k->key, strcmp(k->val, "true") ? k->val : "");
    }
    if (strchr(locale, '-') && nkeys > 1) { char c[TAG_MAX]; if (quickintl_canonicalize(locale, c, sizeof c) > 0) snprintf(locale, LOC_MAX, "%s", c); }   /* the order of the keys */
    texts_free(t); return 0;
}
/* An option that must have the shape of a -u- type (calendar, numberingSystem, collation). */
static int opt_type(JSContext *ctx, JSValueConst o, const char *name, char *out, int size)
{
    int err; const char *s = opt_text(ctx, o, name, &err); *out = 0;
    if (!s) return err ? FAIL : NONE;
    if (!is_type(s)) { JS_ThrowRangeError(ctx, "%s is not a well-formed %s value", name, !strcmp(name, "numberingSystem") ? "numbering system" : name); JS_FreeCString(ctx, s); return FAIL; }
    snprintf(out, size, "%s", s); JS_FreeCString(ctx, s); return 0;
}
static void default_numbering(const char *id, char *out)
{
    UErrorCode e = U_ZERO_ERROR; UNumberingSystem *n = unumsys_open(id, &e);
    snprintf(out, 40, "%s", U_SUCCESS(e) ? unumsys_getName(n) : "latn"); if (n) unumsys_close(n);
}

/* ---------- Intl.Locale ---------- */
SUPPORTED(collator, I_COLLATOR); SUPPORTED(number, I_NUMBER); SUPPORTED(plural, I_PLURAL); SUPPORTED(date, I_DATE); SUPPORTED(relative, I_RELATIVE);
SUPPORTED(list, I_LIST); SUPPORTED(names, I_NAMES); SUPPORTED(segmenter, I_SEGMENTER); SUPPORTED(duration, I_DURATION);
static void locale_free(JSRuntime *rt, JSValueConst v) { js_free_rt(rt, JS_GetOpaque(v, intl_id(I_LOCALE))); }
static void *intl_this(JSContext *ctx, JSValueConst v, int kind) { return JS_GetOpaque2(ctx, v, intl_id(kind)); }
static JSValue locale_wrap(JSContext *ctx, JSValueConst target, const char *tag)
{
    JSValue o = intl_object(ctx, target, intl_id(I_LOCALE)); Locale *l;
    if (JS_IsException(o)) return o;
    if (!(l = js_malloc(ctx, sizeof *l))) { JS_FreeValue(ctx, o); return JS_EXCEPTION; }
    strcpy(l->tag, tag); JS_SetOpaque(o, l); return o;
}
static int part_error(JSContext *ctx, const char *name) { JS_ThrowRangeError(ctx, "%s is not a well-formed %s value", name, name); return -1; }
/* UpdateLanguageId: replaces language, script, region and variants. */
static int locale_parts(JSContext *ctx, JSValueConst o, char *tag)
{
    static const char *const names[] = { "language", "script", "region", "variants" };
    char part[4][TAG_MAX] = { "" }, out[TAG_MAX]; const char *s = tag, *v; int n = (int)strcspn(s, "-"), base = tag_base(tag), err, any = 0;
    snprintf(part[0], TAG_MAX, "%.*s", n, s); s += n; if (*s && s < tag + base) s++; n = (int)strcspn(s, "-");
    if (s < tag + base && is_script(s, n)) { snprintf(part[1], TAG_MAX, "%.*s", n, s); s += n; if (*s && s < tag + base) s++; n = (int)strcspn(s, "-"); }
    if (s < tag + base && is_region(s, n)) { snprintf(part[2], TAG_MAX, "%.*s", n, s); s += n; if (*s && s < tag + base) s++; }
    if (s < tag + base) snprintf(part[3], TAG_MAX, "%.*s", (int)(tag + base - s), s);
    for (int i = 0; i < 4; i++) {
        if (!(v = opt_text(ctx, o, names[i], &err))) { if (err) return -1; continue; }
        n = (int)strlen(v); err = n >= TAG_MAX / 4 || !(i == 0 ? is_language(v, n) : i == 1 ? is_script(v, n) : i == 2 ? is_region(v, n) : 1);
        if (i == 3 && !err) { char t[TAG_MAX]; snprintf(t, sizeof t, "en-%s", v); s = t; err = !n || !scan_language(&s) || *s || !is_variant(v, (int)strcspn(v, "-")) || strstr(v, "--") || v[n - 1] == '-'; }
        if (!err) { strcpy(part[i], v); any = 1; }
        JS_FreeCString(ctx, v); if (err) return part_error(ctx, names[i]);
    }
    if (!any) return 0;
    n = snprintf(out, sizeof out, "%s", part[0]); for (int i = 1; i < 4; i++) if (*part[i] && n < TAG_MAX) n += snprintf(out + n, sizeof out - n, "-%s", part[i]);
    if (n < TAG_MAX) n += snprintf(out + n, sizeof out - n, "%s", tag + base);
    return n < TAG_MAX ? tag_canonical(ctx, out, tag) : tag_error(ctx, tag);
}
static JSValue locale_new(JSContext *ctx, JSValueConst target, int argc, JSValueConst *a)
{
    char tag[TAG_MAX], v[7][64]; static const char keys[7][3] = { "ca", "co", "fw", "hc", "kf", "kn", "nu" }; int set[7] = { 0 }, i, err; const char *s; size_t n; JSValue o, t; char b[32];
    static const char days[] = "sun|mon|tue|wed|thu|fri|sat|sun";
    if (!JS_IsString(a[0]) && !JS_IsObject(a[0])) return JS_ThrowTypeError(ctx, "First argument to Intl.Locale must be a string or an object");
    t = locale_text(ctx, a[0]); if (JS_IsException(t)) return t;
    o = options_object(ctx, argc > 1 ? a[1] : JS_UNDEFINED, 1); if (JS_IsException(o)) { JS_FreeValue(ctx, t); return o; }
    s = JS_ToCStringLen(ctx, &n, t); JS_FreeValue(ctx, t); if (!s) goto fail;
    i = strlen(s) != n ? tag_error(ctx, s) : tag_canonical(ctx, s, tag); JS_FreeCString(ctx, s); if (i || locale_parts(ctx, o, tag)) goto fail;
    if ((i = opt_type(ctx, o, "calendar", v[0], 64)) == FAIL) goto fail; set[0] = !i;
    if ((i = opt_type(ctx, o, "collation", v[1], 64)) == FAIL) goto fail; set[1] = !i;
    if ((s = opt_text(ctx, o, "firstDayOfWeek", &err))) {
        if (s[0] >= '0' && s[0] <= '7' && !s[1]) enum_name(days, s[0] - '0', v[2]); else snprintf(v[2], 64, "%s", s);
        JS_FreeCString(ctx, s); set[2] = 1; if (!is_type(v[2])) { part_error(ctx, "firstDayOfWeek"); goto fail; }
    } else if (err) goto fail;
    if ((i = opt_enum(ctx, o, "hourCycle", "h11|h12|h23|h24", NONE)) == FAIL) goto fail; if ((set[3] = i >= 0)) strcpy(v[3], enum_name("h11|h12|h23|h24", i, b));
    if ((i = opt_enum(ctx, o, "caseFirst", "upper|lower|false", NONE)) == FAIL) goto fail; if ((set[4] = i >= 0)) strcpy(v[4], enum_name("upper|lower|false", i, b));
    if ((i = opt_bool(ctx, o, "numeric", NONE)) == FAIL) goto fail; if ((set[5] = i >= 0)) strcpy(v[5], i ? "" : "false");
    if ((i = opt_type(ctx, o, "numberingSystem", v[6], 64)) == FAIL) goto fail; set[6] = !i;
    for (i = err = 0; i < 7; i++) if (set[i]) { tag_set_key(tag, keys[i], v[i]); err = 1; }
    if (err) { char c[TAG_MAX]; strcpy(c, tag); if (tag_canonical(ctx, c, tag)) goto fail; }
    JS_FreeValue(ctx, o); return locale_wrap(ctx, target, tag);
fail:
    JS_FreeValue(ctx, o); return JS_EXCEPTION;
}
enum { L_MAX, L_MIN, L_STRING };
static JSValue locale_change(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int what)
{
    Locale *l = intl_this(ctx, this_, I_LOCALE); char id[TAG_MAX], out[TAG_MAX], tag[TAG_MAX]; UErrorCode e = U_ZERO_ERROR; int n;
    if (!l) return JS_EXCEPTION;
    if (what == L_STRING) return JS_NewString(ctx, l->tag);
    n = tag_base(l->tag); snprintf(out, sizeof out, "%.*s", n, l->tag); tag_to_icu(out, id, sizeof id);
    if (what == L_MAX) uloc_addLikelySubtags(id, out, sizeof out, &e); else uloc_minimizeSubtags(id, out, sizeof out, &e);
    if (U_FAILURE(e)) return icu_error(ctx, e);
    icu_to_tag(out, tag, sizeof tag); snprintf(tag + strlen(tag), sizeof tag - strlen(tag), "%s", l->tag + n); return locale_wrap(ctx, JS_UNDEFINED, tag);
}
enum { L_BASE, L_CA, L_KF, L_CO, L_FW, L_HC, L_KN, L_NU, L_LANGUAGE, L_SCRIPT, L_REGION, L_VARIANTS };
static JSValue locale_get(JSContext *ctx, JSValueConst this_, int what)
{
    static const char keys[] = "\0\0\0ca\0kf\0co\0fw\0hc\0kn\0nu"; Locale *l = intl_this(ctx, this_, I_LOCALE); char b[TAG_MAX]; const char *s, *e; int n;
    if (!l) return JS_EXCEPTION;
    if (what == L_BASE) return JS_NewStringLen(ctx, l->tag, tag_base(l->tag));
    if (what <= L_NU) {
        n = tag_key(l->tag, keys + 3 * what, b, sizeof b);
        if (what == L_KN) return JS_NewBool(ctx, n && (!*b || !strcmp(b, "true")));
        return n ? JS_NewString(ctx, b) : JS_UNDEFINED;
    }
    s = l->tag; e = s + tag_base(s); n = (int)strcspn(s, "-");
    if (what == L_LANGUAGE) return JS_NewStringLen(ctx, s, n);
#define STEP (s += n, s += s < e, n = s < e ? (int)strcspn(s, "-") : 0)
    STEP; if (what == L_SCRIPT) return is_script(s, n) ? JS_NewStringLen(ctx, s, n) : JS_UNDEFINED;
    if (is_script(s, n)) STEP;
    if (what == L_REGION) return is_region(s, n) ? JS_NewStringLen(ctx, s, n) : JS_UNDEFINED;
    if (is_region(s, n)) STEP;
#undef STEP
    return s < e ? JS_NewStringLen(ctx, s, e - s) : JS_UNDEFINED;
}
static void zone_name(const char *id, char *out)   /* the primary IANA name; out of 64 */
{
    UChar u[64], v[64]; UErrorCode e = U_ZERO_ERROR; int n; u_charsToUChars(id, u, (int)strlen(id) + 1);
    n = ucal_getIanaTimeZoneID(u, -1, v, 64, &e); if (U_FAILURE(e) || n >= 64) snprintf(out, 64, "%s", id); else u_UCharsToChars(v, out, n + 1);
    if (!strcmp(out, "Etc/UTC") || !strcmp(out, "Etc/GMT") || !strcmp(out, "GMT") || !strcmp(out, "Etc/UCT")) strcpy(out, "UTC");
}
static void time_zones(Texts *t, USystemTimeZoneType type, const char *region)
{
    UErrorCode e = U_ZERO_ERROR; const char *s; UEnumeration *u = ucal_openTimeZoneIDEnumeration(type, region, NULL, &e);
    while (U_SUCCESS(e) && (s = uenum_next(u, NULL, &e))) { char b[64]; zone_name(s, b); if (strcmp(b, "Etc/Unknown") && strncmp(b, "SystemV", 7) && (strchr(b, '/') || !strcmp(b, "UTC"))) texts_add(t, b); }
    if (u) uenum_close(u);
}
/* The region that decides preferences: -u-rg-, the tag's, -u-sd-; ICU itself infers the missing ones. */
static void region_preference(const char *tag, char *id, int size)
{
    char v[64], r[8] = "", b[LOC_MAX]; UErrorCode e = U_ZERO_ERROR; int n;
    for (int i = 0; i < 2 && !*r; i++) {
        if (i && uloc_getCountry(id, v, 16, &e)) return;
        if (tag_key(tag, i ? "sd" : "rg", v, sizeof v) && (n = digit(*v) ? 3 : 2) < (int)strlen(v)) {
            snprintf(r, sizeof r, "%.*s", n, v); for (char *p = r; *p; p++) if (alpha(*p)) *p &= ~32;
            e = U_ZERO_ERROR; if (!uregion_getRegionFromCode(r, &e) || U_FAILURE(e)) *r = 0; e = U_ZERO_ERROR;
        }
    }
    if (!*r) return;
    n = (int)strcspn(tag, "-"); snprintf(b, sizeof b, "%.*s", n, tag); n = uloc_getScript(id, v, 16, &e); snprintf(id, size, "%s%s%s_%s", b, n ? "_" : "", n ? v : "", r);
}
static int text_direction(const char *id)   /* 1 = right to left; -1 = the script does not say */
{
    char full[TAG_MAX], s[16] = ""; UErrorCode e = U_ZERO_ERROR; UScriptCode c = USCRIPT_INVALID_CODE; UChar sample[8];
    if (!uloc_getScript(id, s, sizeof s, &e)) { uloc_addLikelySubtags(id, full, sizeof full, &e); if (!uloc_getScript(full, s, sizeof s, &e)) return -1; }
    if (U_FAILURE(e) || !uscript_getCode(s, &c, 1, &e) || c == USCRIPT_COMMON || c == USCRIPT_INHERITED || c == USCRIPT_BRAILLE || c == USCRIPT_UNKNOWN || !uscript_getSampleString(c, sample, 8, &e)) return -1;
    return uscript_isRightToLeft(c) ? 1 : 0;
}
enum { L_CALENDARS, L_COLLATIONS, L_HOURS, L_NUMBERINGS, L_ZONES, L_TEXT, L_WEEK };
static JSValue locale_info(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a, int what)
{
    static const char keys[4][3] = { "ca", "co", "hc", "nu" }, days[] = "mon|tue|wed|thu|fri|sat|sun";
    Locale *l = intl_this(ctx, this_, I_LOCALE); char id[TAG_MAX], b[TAG_MAX]; UErrorCode e = U_ZERO_ERROR; Texts t = { 0 }; JSValue o, w;
    if (!l) return JS_EXCEPTION;
    snprintf(b, sizeof b, "%.*s", tag_base(l->tag), l->tag); tag_to_icu(b, id, sizeof id);
    if (what == L_CALENDARS || what == L_HOURS || what == L_WEEK) region_preference(l->tag, id, sizeof id);
    if (what <= L_NUMBERINGS && tag_key(l->tag, keys[what], b, sizeof b)) { texts_add(&t, b); return texts_array(ctx, &t, 0); }
    switch (what) {
    case L_CALENDARS: keyword_values(&t, "ca", id, 1); return texts_array(ctx, &t, 0);
    case L_COLLATIONS: keyword_values(&t, "co", id, 1); if (!t.n) texts_add(&t, "emoji"), texts_add(&t, "eor"); return texts_array(ctx, &t, 1);
    case L_HOURS: { UDateTimePatternGenerator *g = udatpg_open(id, &e); int h = U_SUCCESS(e) ? udatpg_getDefaultHourCycle(g, &e) : 0; if (g) udatpg_close(g); if (U_FAILURE(e)) return icu_error(ctx, e); texts_add(&t, enum_name("h11|h12|h23|h24", h == UDAT_HOUR_CYCLE_11 ? 0 : h == UDAT_HOUR_CYCLE_12 ? 1 : h == UDAT_HOUR_CYCLE_23 ? 2 : 3, b)); return texts_array(ctx, &t, 0); }
    case L_NUMBERINGS: default_numbering(id, b); texts_add(&t, b);
        { UNumberingSystem *n; snprintf(id + strlen(id), sizeof id - strlen(id), "@numbers=native"); n = unumsys_open(id, &e); if (U_SUCCESS(e) && strcmp(unumsys_getName(n), b)) texts_add(&t, unumsys_getName(n)); if (n) unumsys_close(n); }
        return texts_array(ctx, &t, 0);
    case L_ZONES: if (!uloc_getCountry(id, b, 16, &e)) return JS_UNDEFINED; time_zones(&t, UCAL_ZONE_TYPE_CANONICAL, b); return texts_array(ctx, &t, 1);
    case L_TEXT: { int s = text_direction(id); o = JS_NewObject(ctx); put(ctx, o, "direction", s < 0 ? JS_UNDEFINED : JS_NewString(ctx, s ? "rtl" : "ltr")); return o; }
    default: {
        UCalendar *c = ucal_open(NULL, 0, id, UCAL_DEFAULT, &e); int first, k = 0;
        if (U_FAILURE(e)) return icu_error(ctx, e);
        first = ucal_getAttribute(c, UCAL_FIRST_DAY_OF_WEEK); first = first == 1 ? 7 : first - 1;
        if (tag_key(l->tag, "fw", b, sizeof b) && enum_find(days, b, strlen(b)) >= 0) first = enum_find(days, b, strlen(b)) + 1;
        o = JS_NewObject(ctx); put(ctx, o, "firstDay", JS_NewInt32(ctx, first)); w = JS_NewArray(ctx);
        for (int d = 1; d <= 7; d++) { UCalendarWeekdayType y = ucal_getDayOfWeekType(c, d == 7 ? 1 : d + 1, &e); if (y == UCAL_WEEKEND || y == UCAL_WEEKEND_CEASE) JS_DefinePropertyValueUint32(ctx, w, k++, JS_NewInt32(ctx, d), JS_PROP_C_W_E); }
        put(ctx, o, "weekend", w); ucal_close(c); return o; }
    }
}
static const JSCFunctionListEntry locale_proto[] = {
    JS_CFUNC_MAGIC_DEF("maximize", 0, locale_change, L_MAX), JS_CFUNC_MAGIC_DEF("minimize", 0, locale_change, L_MIN), JS_CFUNC_MAGIC_DEF("toString", 0, locale_change, L_STRING),
    JS_CFUNC_MAGIC_DEF("getCalendars", 0, locale_info, L_CALENDARS), JS_CFUNC_MAGIC_DEF("getCollations", 0, locale_info, L_COLLATIONS), JS_CFUNC_MAGIC_DEF("getHourCycles", 0, locale_info, L_HOURS),
    JS_CFUNC_MAGIC_DEF("getNumberingSystems", 0, locale_info, L_NUMBERINGS), JS_CFUNC_MAGIC_DEF("getTimeZones", 0, locale_info, L_ZONES), JS_CFUNC_MAGIC_DEF("getTextInfo", 0, locale_info, L_TEXT),
    JS_CFUNC_MAGIC_DEF("getWeekInfo", 0, locale_info, L_WEEK),
    JS_CGETSET_MAGIC_DEF("baseName", locale_get, NULL, L_BASE), JS_CGETSET_MAGIC_DEF("calendar", locale_get, NULL, L_CA), JS_CGETSET_MAGIC_DEF("caseFirst", locale_get, NULL, L_KF), JS_CGETSET_MAGIC_DEF("collation", locale_get, NULL, L_CO),
    JS_CGETSET_MAGIC_DEF("firstDayOfWeek", locale_get, NULL, L_FW), JS_CGETSET_MAGIC_DEF("hourCycle", locale_get, NULL, L_HC), JS_CGETSET_MAGIC_DEF("numeric", locale_get, NULL, L_KN), JS_CGETSET_MAGIC_DEF("numberingSystem", locale_get, NULL, L_NU),
    JS_CGETSET_MAGIC_DEF("language", locale_get, NULL, L_LANGUAGE), JS_CGETSET_MAGIC_DEF("script", locale_get, NULL, L_SCRIPT), JS_CGETSET_MAGIC_DEF("region", locale_get, NULL, L_REGION), JS_CGETSET_MAGIC_DEF("variants", locale_get, NULL, L_VARIANTS), TAG("Intl.Locale"),
};

/* ---------- supportedValuesOf ---------- */
/* The specification's simple units, in order. */
static const char units[] = "acre|bit|byte|celsius|centimeter|day|degree|fahrenheit|fluid-ounce|foot|gallon|gigabit|gigabyte|gram|hectare|hour|inch|kilobit|kilobyte|kilogram|kilometer|liter|megabit|megabyte|meter|microsecond|mile|mile-scandinavian|milliliter|millimeter|millisecond|minute|month|nanosecond|ounce|percent|petabyte|pound|second|stone|terabit|terabyte|week|yard|year";
static JSValue supported_values_of(JSContext *ctx, JSValueConst this_, int argc, JSValueConst *a)
{
    size_t len; const char *k = JS_ToCStringLen(ctx, &len, a[0]), *s; Texts t = { 0 }; UErrorCode e = U_ZERO_ERROR; UEnumeration *u; int what; char b[40];
    if (!k) return JS_EXCEPTION;
    what = enum_find("calendar|collation|currency|numberingSystem|timeZone|unit", k, len); JS_FreeCString(ctx, k);
    switch (what) {
    case 0: keyword_values(&t, "ca", "und", 0); break;
    case 1: for (int i = 0, n = ucol_countAvailable(); i < n; i++) keyword_values(&t, "co", ucol_getAvailable(i), 0); break;
    case 2: u = ucurr_openISOCurrencies(UCURR_ALL, &e); while (U_SUCCESS(e) && (s = uenum_next(u, NULL, &e))) if (strcmp(s, "LSM") && strcmp(s, "CNX")) texts_add(&t, s); if (u) uenum_close(u); break;
    case 3: u = unumsys_openAvailableNames(&e); while (U_SUCCESS(e) && (s = uenum_next(u, NULL, &e))) if (numbering_ok(s)) texts_add(&t, s); if (u) uenum_close(u); break;
    case 4: time_zones(&t, UCAL_ZONE_TYPE_CANONICAL, NULL); break;
    case 5: for (int i = 0, n = 45; i < n; i++) texts_add(&t, enum_name(units, i, b)); break;
    default: return JS_ThrowRangeError(ctx, "Unknown key for Intl.supportedValuesOf");
    }
    return texts_array(ctx, &t, 1);
}

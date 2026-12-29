/* The options of a tsconfig.json that change what TypeScript code does, read as Bun reads them: the
   tsconfig.json nearest to the file, in its folder or the first one above it that has one, with what it
   extends ("./base.json", "base" for base.json, or a package in node_modules), the later wins. The file
   is JSON with comments and trailing commas, as tsc takes it. Only these options count:
     experimentalDecorators   the decorators of TypeScript before TC39's
     emitDecoratorMetadata    with them, design:type, design:paramtypes and design:returntype
     useDefineForClassFields  false: a field is assigned in the constructor rather than defined;
                              with no value, as tsc: true from target ES2022 on, or with no target
     strict, strictNullChecks with the metadata: whether `string | null` is String
   The answer is kept per folder, for each thread. */
#ifndef QJS_TSCONFIG_H
#define QJS_TSCONFIG_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include "quickjs.h"
#ifndef _WIN32
#include <unistd.h>
#endif

#define TSC_PATH 4096
#define TSC_EXTENDS 8

/* "paths": each pattern and its targets, from `base` (baseUrl, or the folder of the
   configuration that has "paths") */
typedef struct {
    int count;
    bool base_url;      /* base is baseUrl: a bare name is looked for there too */
    char base[TSC_PATH];
    struct { char *key; int n; char *targets[8]; } map[64];
} TSCPaths;

typedef struct {
    int legacy, metadata, define, target, strict, nulls;   /* -1: not set */
    TSCPaths *paths;
    char base_url[TSC_PATH];    /* "" when not set */
} TSCOptions;

static void tsc_paths_free(TSCPaths *p)
{
    int i, k;
    if (!p)
        return;
    for (i = 0; i < p->count; i++) {
        free(p->map[i].key);
        for (k = 0; k < p->map[i].n; k++)
            free(p->map[i].targets[k]);
    }
    free(p);
}

typedef struct {
    const char *p, *end;
} TSCText;

static void tsc_space(TSCText *t)
{
    for (;;) {
        while (t->p < t->end && (*t->p == ' ' || *t->p == '\t' || *t->p == '\r' || *t->p == '\n'))
            t->p++;
        if (t->end - t->p >= 2 && t->p[0] == '/' && t->p[1] == '/') {
            while (t->p < t->end && *t->p != '\n')
                t->p++;
        } else if (t->end - t->p >= 2 && t->p[0] == '/' && t->p[1] == '*') {
            for (t->p += 2; t->p < t->end && !(t->end - t->p >= 2 && t->p[0] == '*' && t->p[1] == '/'); t->p++)
                ;
            t->p = t->p < t->end ? t->p + 2 : t->end;
        } else {
            return;
        }
    }
}

/* A string, into out (cut at cap); only the escapes a path or an option needs */
static int tsc_string(TSCText *t, char *out, size_t cap)
{
    size_t n = 0;
    if (t->p >= t->end || *t->p != '"')
        return -1;
    for (t->p++; t->p < t->end && *t->p != '"'; t->p++) {
        char c = *t->p;
        if (c == '\\' && t->p + 1 < t->end) {
            c = *++t->p;
            c = c == 'n' ? '\n' : c == 't' ? '\t' : c;
        }
        if (n + 1 < cap)
            out[n++] = c;
    }
    if (cap)
        out[n] = 0;
    if (t->p >= t->end)
        return -1;
    t->p++;
    return 0;
}

static int tsc_skip(TSCText *t, int depth)
{
    char buf[2];
    tsc_space(t);
    if (t->p >= t->end || depth > 64)
        return -1;
    if (*t->p == '"')
        return tsc_string(t, buf, sizeof buf);
    if (*t->p == '{' || *t->p == '[') {
        char close = *t->p == '{' ? '}' : ']';
        for (t->p++;;) {
            tsc_space(t);
            if (t->p < t->end && *t->p == close) {
                t->p++;
                return 0;
            }
            if (close == '}') {
                if (tsc_string(t, buf, sizeof buf))
                    return -1;
                tsc_space(t);
                if (t->p >= t->end || *t->p != ':')
                    return -1;
                t->p++;
            }
            if (tsc_skip(t, depth + 1))
                return -1;
            tsc_space(t);
            if (t->p < t->end && *t->p == ',')
                t->p++;
            else if (t->p >= t->end || *t->p != close)
                return -1;
        }
    }
    while (t->p < t->end && *t->p != ',' && *t->p != '}' && *t->p != ']' && *t->p != ' ' && *t->p != '\n' &&
           *t->p != '\r' && *t->p != '\t' && *t->p != '/')
        t->p++;
    return 0;
}

/* true, false or anything else (-1) */
static int tsc_bool(TSCText *t)
{
    const char *at;
    tsc_space(t);
    at = t->p;
    if (tsc_skip(t, 0))
        return -1;
    if (t->p - at == 4 && !memcmp(at, "true", 4))
        return 1;
    if (t->p - at == 5 && !memcmp(at, "false", 5))
        return 0;
    return -1;
}

/* ES3 is 3, ES5 5, ES2015 (ES6) 2015 and so on, ESNext and Latest above them all */
static int tsc_target(const char *s)
{
    char low[32];
    size_t i;
    for (i = 0; s[i] && i + 1 < sizeof low; i++)
        low[i] = s[i] >= 'A' && s[i] <= 'Z' ? s[i] + 32 : s[i];
    low[i] = 0;
    if (!strcmp(low, "es3"))
        return 3;
    if (!strcmp(low, "es5"))
        return 5;
    if (!strcmp(low, "es6"))
        return 2015;
    if (!strcmp(low, "esnext") || !strcmp(low, "latest"))
        return 9999;
    if (!strncmp(low, "es", 2) && atoi(low + 2) >= 2015)
        return atoi(low + 2);
    return -1;
}

static char *tsc_read(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    long n;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0 && n < (1 << 24) && fseek(f, 0, SEEK_SET) == 0 &&
        (buf = malloc(n + 1))) {
        if (fread(buf, 1, n, f) != (size_t)n) {
            free(buf);
            buf = NULL;
        } else {
            buf[n] = 0;
            *len = n;
        }
    }
    fclose(f);
    return buf;
}

static int tsc_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}

static int tsc_slash(char c)
{
    return c == '/' || c == '\\';
}

/* The folder of path, without its last slash; "" when there is none */
static void tsc_dir(char *out, const char *path)
{
    size_t n = strlen(path);
    while (n > 0 && !tsc_slash(path[n - 1]))
        n--;
    while (n > 1 && tsc_slash(path[n - 1]))
        n--;
    if (n >= TSC_PATH)
        n = 0;
    memcpy(out, path, n);
    out[n] = 0;
    if (n == 1 && tsc_slash(path[0]))
        out[1] = 0;
}

static int tsc_absolute(const char *p)
{
    return tsc_slash(p[0]) || (p[0] && p[1] == ':');
}

/* What `extends` names, from the folder of the configuration that names it */
static int tsc_resolve(char *out, const char *dir, const char *name)
{
    char d[TSC_PATH], up[TSC_PATH];
    if (name[0] == '.' || tsc_absolute(name)) {
        if (tsc_absolute(name))
            snprintf(out, TSC_PATH, "%s", name);
        else
            snprintf(out, TSC_PATH, "%s/%s", dir, name);
        if (tsc_exists(out))
            return 0;
        if (strlen(out) + 6 < TSC_PATH) {
            strcat(out, ".json");
            if (tsc_exists(out))
                return 0;
        }
        return -1;
    }
    snprintf(d, sizeof d, "%s", dir);
    for (;;) {
        snprintf(out, TSC_PATH, "%s/node_modules/%s", d, name);
        if (tsc_exists(out) && strlen(name) > 5 && !strcmp(name + strlen(name) - 5, ".json"))
            return 0;
        snprintf(out, TSC_PATH, "%s/node_modules/%s.json", d, name);
        if (tsc_exists(out))
            return 0;
        snprintf(out, TSC_PATH, "%s/node_modules/%s/tsconfig.json", d, name);
        if (tsc_exists(out))
            return 0;
        tsc_dir(up, d);
        if (!up[0] || !strcmp(up, d))
            return -1;
        snprintf(d, sizeof d, "%s", up);
    }
}

/* "paths": { "pattern": ["target", ...] } */
static TSCPaths *tsc_parse_paths(TSCText *t, const char *dir)
{
    TSCPaths *p = calloc(1, sizeof *p);
    char key[TSC_PATH], value[TSC_PATH];
    if (!p)
        return NULL;
    snprintf(p->base, sizeof p->base, "%s", dir);
    if (t->p >= t->end || *t->p != '{') {
        tsc_skip(t, 0);
        return p;
    }
    for (t->p++;;) {
        tsc_space(t);
        if (t->p >= t->end || *t->p == '}') {
            if (t->p < t->end)
                t->p++;
            break;
        }
        if (tsc_string(t, key, sizeof key))
            break;
        tsc_space(t);
        if (t->p >= t->end || *t->p != ':')
            break;
        t->p++;
        tsc_space(t);
        if (t->p < t->end && *t->p == '[' && p->count < 64) {
            int i = p->count++;
            p->map[i].key = strdup(key);
            for (t->p++;;) {
                tsc_space(t);
                if (t->p >= t->end || *t->p == ']') {
                    if (t->p < t->end)
                        t->p++;
                    break;
                }
                if (tsc_string(t, value, sizeof value))
                    break;
                if (p->map[i].n < 8)
                    p->map[i].targets[p->map[i].n++] = strdup(value);
                tsc_space(t);
                if (t->p < t->end && *t->p == ',')
                    t->p++;
            }
        } else if (tsc_skip(t, 0)) {
            break;
        }
        tsc_space(t);
        if (t->p < t->end && *t->p == ',')
            t->p++;
    }
    return p;
}

static void tsc_load(const char *path, TSCOptions *o, int depth)
{
    char dir[TSC_PATH], key[64], value[TSC_PATH], ext[TSC_EXTENDS][TSC_PATH], target[TSC_PATH];
    TSCOptions own = { -1, -1, -1, -1, -1, -1, NULL, "" };
    TSCText t;
    size_t len, n_ext = 0, i;
    char *buf;
    if (depth > 16 || !(buf = tsc_read(path, &len)))
        return;
    tsc_dir(dir, path);
    t.p = buf;
    t.end = buf + len;
    if (len >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF)
        t.p += 3;
    tsc_space(&t);
    if (t.p < t.end && *t.p == '{') {
        for (t.p++;;) {
            tsc_space(&t);
            if (t.p >= t.end || *t.p == '}' || tsc_string(&t, key, sizeof key))
                break;
            tsc_space(&t);
            if (t.p >= t.end || *t.p != ':')
                break;
            t.p++;
            tsc_space(&t);
            if (!strcmp(key, "extends") && t.p < t.end && *t.p == '"') {
                if (tsc_string(&t, ext[0], TSC_PATH))
                    break;
                n_ext = 1;
            } else if (!strcmp(key, "extends") && t.p < t.end && *t.p == '[') {
                for (t.p++;;) {
                    tsc_space(&t);
                    if (t.p < t.end && *t.p == ']') {
                        t.p++;
                        break;
                    }
                    if (tsc_string(&t, value, sizeof value))
                        goto done;
                    if (n_ext < TSC_EXTENDS)
                        snprintf(ext[n_ext++], TSC_PATH, "%s", value);
                    tsc_space(&t);
                    if (t.p < t.end && *t.p == ',')
                        t.p++;
                }
            } else if (!strcmp(key, "compilerOptions") && t.p < t.end && *t.p == '{') {
                for (t.p++;;) {
                    tsc_space(&t);
                    if (t.p >= t.end || *t.p == '}') {
                        t.p++;
                        break;
                    }
                    if (tsc_string(&t, key, sizeof key))
                        goto done;
                    tsc_space(&t);
                    if (t.p >= t.end || *t.p != ':')
                        goto done;
                    t.p++;
                    if (!strcmp(key, "experimentalDecorators")) {
                        own.legacy = tsc_bool(&t);
                    } else if (!strcmp(key, "emitDecoratorMetadata")) {
                        own.metadata = tsc_bool(&t);
                    } else if (!strcmp(key, "useDefineForClassFields")) {
                        own.define = tsc_bool(&t);
                    } else if (!strcmp(key, "strict")) {
                        own.strict = tsc_bool(&t);
                    } else if (!strcmp(key, "strictNullChecks")) {
                        own.nulls = tsc_bool(&t);
                    } else if (!strcmp(key, "paths")) {
                        tsc_space(&t);
                        tsc_paths_free(own.paths);
                        own.paths = tsc_parse_paths(&t, dir);
                    } else if (!strcmp(key, "baseUrl")) {
                        tsc_space(&t);
                        if (t.p < t.end && *t.p == '"') {
                            if (tsc_string(&t, value, sizeof value))
                                goto done;
                            if (tsc_absolute(value))
                                snprintf(own.base_url, sizeof own.base_url, "%s", value);
                            else
                                snprintf(own.base_url, sizeof own.base_url, "%s/%s", dir, value);
                        } else if (tsc_skip(&t, 0)) {
                            goto done;
                        }
                    } else if (!strcmp(key, "target")) {
                        tsc_space(&t);
                        if (t.p < t.end && *t.p == '"') {
                            if (tsc_string(&t, target, sizeof target))
                                goto done;
                            own.target = tsc_target(target);
                        } else if (tsc_skip(&t, 0)) {
                            goto done;
                        }
                    } else if (tsc_skip(&t, 0)) {
                        goto done;
                    }
                    tsc_space(&t);
                    if (t.p < t.end && *t.p == ',')
                        t.p++;
                }
            } else if (tsc_skip(&t, 0)) {
                break;
            }
            tsc_space(&t);
            if (t.p < t.end && *t.p == ',')
                t.p++;
        }
    }
done:
    free(buf);
    for (i = 0; i < n_ext; i++)
        if (!tsc_resolve(value, dir, ext[i]))
            tsc_load(value, o, depth + 1);
    if (own.legacy >= 0)
        o->legacy = own.legacy;
    if (own.metadata >= 0)
        o->metadata = own.metadata;
    if (own.define >= 0)
        o->define = own.define;
    if (own.target >= 0)
        o->target = own.target;
    if (own.strict >= 0)
        o->strict = own.strict;
    if (own.nulls >= 0)
        o->nulls = own.nulls;
    if (own.base_url[0])
        snprintf(o->base_url, sizeof o->base_url, "%s", own.base_url);
    if (own.paths) {
        tsc_paths_free(o->paths);
        o->paths = own.paths;
    }
}

static int tsc_flags(const TSCOptions *o)
{
    int f = 0;
    if (o->legacy == 1) {
        f |= JS_EVAL_FLAG_TS_LEGACY_DECORATORS;
        if (o->metadata == 1)
            f |= JS_EVAL_FLAG_TS_DECORATOR_METADATA;
        /* strictNullChecks, as tsc 7: on unless set off, or strict is */
        if (o->nulls == 0 || (o->nulls < 0 && o->strict == 0))
            f |= JS_EVAL_FLAG_TS_LOOSE_NULLS;
    }
    if (o->define == 0 || (o->define < 0 && o->target >= 0 && o->target < 2022))
        f |= JS_EVAL_FLAG_TS_ASSIGN_CLASS_FIELDS;
    return f;
}

typedef struct TSCDir {
    struct TSCDir *next;
    int flags;
    TSCPaths *paths;    /* owned by the folder of the tsconfig.json, shared by those below */
    char dir[];
} TSCDir;

static _Thread_local TSCDir *tsc_dirs;

static TSCDir *tsc_entry(const char *dir, int depth);

static int tsc_for_dir(const char *dir, int depth)
{
    TSCDir *e = tsc_entry(dir, depth);
    return e ? e->flags : 0;
}

static TSCDir *tsc_entry(const char *dir, int depth)
{
    char path[TSC_PATH], up[TSC_PATH];
    TSCDir *e, *above = NULL;
    TSCPaths *paths = NULL;
    int flags = 0;
    size_t n;
    for (e = tsc_dirs; e; e = e->next)
        if (!strcmp(e->dir, dir))
            return e;
    snprintf(path, sizeof path, "%s%stsconfig.json", dir, dir[0] && tsc_slash(dir[strlen(dir) - 1]) ? "" : "/");
    if (tsc_exists(path)) {
        TSCOptions o = { -1, -1, -1, -1, -1, -1, NULL, "" };
        tsc_load(path, &o, 0);
        flags = tsc_flags(&o);
        if (!o.paths && o.base_url[0])
            o.paths = calloc(1, sizeof *o.paths);   /* baseUrl alone: "x" is base/x */
        if (o.paths && o.base_url[0]) {
            snprintf(o.paths->base, sizeof o.paths->base, "%s", o.base_url);
            o.paths->base_url = true;
        }
        paths = o.paths;
    } else {
        tsc_dir(up, dir);
        if (up[0] && strcmp(up, dir) && depth < 256 && (above = tsc_entry(up, depth + 1))) {
            flags = above->flags;
            paths = above->paths;
        }
    }
    n = strlen(dir);
    if ((e = malloc(sizeof *e + n + 1))) {
        e->flags = flags;
        e->paths = paths;
        memcpy(e->dir, dir, n + 1);
        e->next = tsc_dirs;
        tsc_dirs = e;
    }
    return e;
}

/* The folder of a file, made absolute; "" when it cannot be */
static void tsc_file_dir(char *dir, const char *file)
{
    char full[TSC_PATH];
    dir[0] = 0;
#ifdef _WIN32
    if (!_fullpath(full, file, sizeof full))
        return;
#else
    if (file[0] == '/') {
        snprintf(full, sizeof full, "%s", file);
    } else {
        char cwd[TSC_PATH];
        if (!getcwd(cwd, sizeof cwd))
            return;
        snprintf(full, sizeof full, "%s/%s", cwd, file);
    }
#endif
    tsc_dir(dir, full);
}

/* The "paths" of the tsconfig.json of the file `file`, or NULL */
static const TSCPaths *tsc_file_paths(const char *file)
{
    char dir[TSC_PATH];
    TSCDir *e;
    tsc_file_dir(dir, file);
    e = dir[0] ? tsc_entry(dir, 0) : NULL;
    return e ? e->paths : NULL;
}

/* The flags for a TypeScript file from its tsconfig.json; 0 without one */
static int tsc_file_flags(const char *file)
{
    char full[TSC_PATH], dir[TSC_PATH];
#ifdef _WIN32
    if (!_fullpath(full, file, sizeof full))
        return 0;
#else
    if (file[0] == '/') {
        snprintf(full, sizeof full, "%s", file);
    } else {
        char cwd[TSC_PATH];
        if (!getcwd(cwd, sizeof cwd))
            return 0;
        snprintf(full, sizeof full, "%s/%s", cwd, file);
    }
#endif
    tsc_dir(dir, full);
    return dir[0] ? tsc_for_dir(dir, 0) : 0;
}
#endif

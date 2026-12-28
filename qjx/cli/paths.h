/* Long paths on Windows: from 240 characters on, the call goes through the \\?\ form and the UTF-16 functions,
   without depending on the system's LongPathsEnabled setting. Short paths go through the usual functions. */
#ifndef QJS_PATHS_H
#define QJS_PATHS_H
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/utime.h>
/* NULL: a short path (or out of memory), use the plain function. 'extra' is what still goes after the path. */
static wchar_t *long_path(const char *p, size_t extra)
{
    size_t n = strlen(p), at; int k; DWORD len; wchar_t *w, *r = NULL; int rooted = p[0] == '\\' || p[0] == '/' || (n > 1 && p[1] == ':');
    if (n + extra < 240 && (rooted || n + extra + GetCurrentDirectoryW(0, NULL) < 240)) return NULL;
    if (n >= 1 << 20 || !(k = MultiByteToWideChar(CP_UTF8, 0, p, -1, NULL, 0)) || !(w = malloc(k * sizeof *w))) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, p, -1, w, k);
    if ((w[0] == '/' || w[0] == '\\') && w[1] == w[0] && w[2] == '?') for (at = 0; w[at]; at++) if (w[at] == '/') w[at] = '\\';   /* the engine swaps the slashes */
    if (!wcsncmp(w, L"\\\\?\\", 4) || !wcsncmp(w, L"\\\\.\\", 4)) return w;
    if ((len = GetFullPathNameW(w, 0, NULL, NULL)) && (r = malloc((len + 9) * sizeof *r))) {
        at = 8; k = (int)GetFullPathNameW(w, len + 1, r + at, NULL);
        if (!k) { free(r); r = NULL; }
        else if (r[at] == '\\') { wmemcpy(r, L"\\\\?\\UNC", 7); wmemmove(r + 7, r + at + 1, k); }   /* \\server\share becomes \\?\UNC\server\share */
        else { wmemcpy(r, L"\\\\?\\", 4); wmemmove(r + 4, r + at, k + 1); }
    }
    free(w); return r;
}
#define LONG_PATH(type, p, wide, plain) do { wchar_t *w = long_path(p, 0); type r; int e; if (!w) return plain; r = wide; e = errno; free(w); errno = e; return r; } while (0)
static inline FILE *long_fopen(const char *p, const char *mode)
{
    wchar_t m[16]; size_t i;
    for (i = 0; mode[i] && i < 15; i++) m[i] = (unsigned char)mode[i];
    m[i] = 0; LONG_PATH(FILE *, p, _wfopen(w, m), fopen(p, mode));
}
static inline int long_stat(const char *p, struct stat *st) { LONG_PATH(int, p, _wstat64i32(w, (struct _stat64i32 *)st), stat(p, st)); }
static inline int long_open(const char *p, int flags, int mode) { LONG_PATH(int, p, _wopen(w, flags, mode), _open(p, flags, mode)); }
static inline int long_unlink(const char *p) { LONG_PATH(int, p, _wunlink(w), _unlink(p)); }
static inline int long_rmdir(const char *p) { LONG_PATH(int, p, _wrmdir(w), _rmdir(p)); }
static inline int long_mkdir(const char *p) { LONG_PATH(int, p, _wmkdir(w), _mkdir(p)); }
static inline int long_utime(const char *p, struct _utimbuf *t) { LONG_PATH(int, p, _wutime(w, t), _utime(p, t)); }
static inline int long_rename(const char *a, const char *b)
{
    wchar_t *x = long_path(a, 0), *y = long_path(b, 0); int r, e, k;
    if (!x && !y) return rename(a, b);
    for (int i = 0; i < 2; i++) {   /* one long path is enough for both to go through UTF-16 */
        wchar_t **w = i ? &y : &x; const char *p = i ? b : a;
        if (!*w && (k = MultiByteToWideChar(CP_UTF8, 0, p, -1, NULL, 0)) && (*w = malloc(k * sizeof **w))) MultiByteToWideChar(CP_UTF8, 0, p, -1, *w, k);
    }
    if (x && y) { r = _wrename(x, y); e = errno; } else { r = -1; e = ENOMEM; }
    free(x); free(y); errno = e; return r;
}
/* on a long path 'd' is left zeroed: the first name is always ".", and quickjs-libc.c does not read it; the others come from FindNextFileA */
static inline HANDLE long_find(const char *p, WIN32_FIND_DATAA *d)
{
    WIN32_FIND_DATAW dw; wchar_t *w = long_path(p, 0); HANDLE h; DWORD e;
    if (!w) return FindFirstFileA(p, d);
    memset(d, 0, sizeof *d); h = FindFirstFileW(w, &dw); e = GetLastError(); free(w); SetLastError(e); return h;
}
#define fopen(p, m) long_fopen(p, m)
#define remove(p) long_unlink(p)
#define rename(a, b) long_rename(a, b)
#define stat(p, s) long_stat(p, s)
#define open(p, f, m) long_open(p, f, m)
#define unlink(p) long_unlink(p)
#define mkdir(p) long_mkdir(p)
#define _rmdir(p) long_rmdir(p)
#define _utime(p, t) long_utime(p, t)
#define FindFirstFileA(p, d) long_find(p, d)
#endif
#endif

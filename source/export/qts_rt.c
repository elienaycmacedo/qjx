/*
 * With the JIT (zig build static -Djit=true), MIR reports its errors through
 * setjmp and longjmp: _setjmp clears the frame argument, so that longjmp
 * restores the registers only and never unwinds through machine code, which
 * has no unwind data.
 *
 * quickts static linking: a bridge from the QuickJS objects to the C runtime
 * and Win32, for a host (Free Pascal) that links the objects itself and has
 * no Microsoft import libraries.
 *
 * Compile with clang-cl /Zl. Defines, for every entry of qts_rt_syms.h, a
 * code thunk and an import slot (see that file), plus the two symbols the
 * Microsoft CRT normally supplies to clang-cl code: __chkstk (the FPC RTL
 * supplies _fltused).
 * The 128-bit division helpers are in qts_int128.c.
 *
 * The host calls qts_rt_init() once, before any QuickJS function, passing
 * LoadLibraryA and GetProcAddress. No C runtime header is included here on
 * purpose: the thunks would clash with their declarations.
 */

/* the printf family below is defined on purpose without <stdio.h> */
#pragma clang diagnostic ignored "-Wbuiltin-requires-header"

typedef void *(*qts_load_fn)(const char *name);
typedef void *(*qts_getproc_fn)(void *module, const char *name);

/* ---- import slots ---- */

#define QTS_CRT(n) void *__imp_##n;
#define QTS_K32(n) void *__imp_qts_k32_##n;
#include "qts_rt_syms.h"
#undef QTS_CRT
#undef QTS_K32

/* ---- code thunks: name -> jmp *__imp_name(%rip) ---- */

/* Written in Intel syntax with explicit directives: the default dialect of
   file-scope asm differs between clang-cl versions. */
#define QTS_THUNK(n) \
    __asm__(".intel_syntax noprefix\n" \
            ".text\n" \
            ".globl " #n "\n" \
            ".def " #n "; .scl 2; .type 32; .endef\n" \
            ".p2align 4\n" \
            #n ":\n" \
            "    jmp qword ptr [rip + __imp_" #n "]\n" \
            ".att_syntax prefix\n");
#define QTS_CRT(n) QTS_THUNK(n)
#define QTS_K32(n) QTS_THUNK(qts_k32_##n)
#include "qts_rt_syms.h"
#undef QTS_CRT
#undef QTS_K32

/* ---- table for qts_rt_init ---- */

typedef struct {
    const char *name;
    void **slot;
    int k32;
} qts_rt_entry;

#define QTS_CRT(n) { #n, &__imp_##n, 0 },
#define QTS_K32(n) { #n, &__imp_qts_k32_##n, 1 },
static const qts_rt_entry qts_rt_table[] = {
#include "qts_rt_syms.h"
};
#undef QTS_CRT
#undef QTS_K32

/* ---- _setjmp and longjmp ---- */

void *__imp__setjmp;
void *__imp_longjmp;
/* _setjmp(buf, frame) with frame cleared: longjmp then restores the registers
   only and never unwinds */
__asm__(".intel_syntax noprefix\n"
        ".text\n"
        ".globl _setjmp\n"
        ".def _setjmp; .scl 2; .type 32; .endef\n"
        ".p2align 4\n"
        "_setjmp:\n"
        "    xor edx, edx\n"
        "    jmp qword ptr [rip + __imp__setjmp]\n"
        ".att_syntax prefix\n");
QTS_THUNK(longjmp)

/* both from one DLL: ucrtbase.dll exports __intrinsic_setjmp (on x64 it has no
   _setjmp), then vcruntime140.dll and msvcrt.dll */
static int qts_rt_find_setjmp(qts_load_fn load, qts_getproc_fn getproc)
{
    static const char *const dlls[] = { "ucrtbase.dll", "vcruntime140.dll", "msvcrt.dll" };
    static const char *const names[] = { "__intrinsic_setjmp", "_setjmp" };
    int d, n;

    for (d = 0; d < 3; d++) {
        void *h = load(dlls[d]), *lj;
        if (!h || !(lj = getproc(h, "longjmp")))
            continue;
        for (n = 0; n < 2; n++) {
            void *sj = getproc(h, names[n]);
            if (sj) {
                __imp__setjmp = sj;
                __imp_longjmp = lj;
                return 0;
            }
        }
    }
    __imp__setjmp = __imp_longjmp = (void *)0;
    return 1;
}

#define QTS_RT_COUNT ((int)(sizeof(qts_rt_table) / sizeof(qts_rt_table[0])))

static const char *qts_rt_missing[QTS_RT_COUNT + 1];
static int qts_rt_missing_count;

/* Slot target for a name the DLLs do not export: a call stops the process
   at once instead of jumping to address 0. */
static void qts_rt_unresolved_call(void)
{
    __builtin_trap();
}

/* Fills every slot. Returns the number of names neither DLL exports (they
   are harmless unless called); qts_rt_unresolved(i) names them. Returns -1
   if ucrtbase.dll or kernel32.dll cannot be loaded. */
int qts_rt_init(qts_load_fn load, qts_getproc_fn getproc)
{
    void *ucrt, *k32, *p;
    int i;

    ucrt = load("ucrtbase.dll");
    k32 = load("kernel32.dll");
    if (!ucrt || !k32)
        return -1;
    qts_rt_missing_count = 0;
    for (i = 0; i < QTS_RT_COUNT; i++) {
        p = getproc(qts_rt_table[i].k32 ? k32 : ucrt, qts_rt_table[i].name);
        if (!p) {
            p = (void *)qts_rt_unresolved_call;
            qts_rt_missing[qts_rt_missing_count++] = qts_rt_table[i].name;
        }
        *qts_rt_table[i].slot = p;
    }
    if (qts_rt_find_setjmp(load, getproc)) {
        __imp__setjmp = __imp_longjmp = (void *)qts_rt_unresolved_call;
        qts_rt_missing[qts_rt_missing_count++] = "_setjmp";
    }
    return qts_rt_missing_count;
}

const char *qts_rt_unresolved(int index)
{
    if (index < 0 || index >= qts_rt_missing_count)
        return 0;
    return qts_rt_missing[index];
}

/* ---- printf family over the UCRT's __stdio_common_ functions ---- */

typedef unsigned long long qts_u64;
typedef unsigned long long qts_size_t;
typedef int (*qts_vsprintf_fn)(qts_u64 options, char *buf, qts_size_t count,
                               const char *fmt, void *locale,
                               __builtin_va_list args);
typedef int (*qts_vfprintf_fn)(qts_u64 options, void *stream,
                               const char *fmt, void *locale,
                               __builtin_va_list args);
typedef void *(*qts_iob_fn)(unsigned index);

/* corecrt_stdio_config.h option bits */
#define QTS_PRINTF_LEGACY_VSPRINTF_NULL_TERMINATION 1ULL
#define QTS_PRINTF_STANDARD_SNPRINTF_BEHAVIOR 2ULL

int vsnprintf(char *buf, qts_size_t count, const char *fmt,
              __builtin_va_list args)
{
    int r = ((qts_vsprintf_fn)__imp___stdio_common_vsprintf)(
        QTS_PRINTF_STANDARD_SNPRINTF_BEHAVIOR, buf, count, fmt, 0, args);
    return r < 0 ? -1 : r;
}

int snprintf(char *buf, qts_size_t count, const char *fmt, ...)
{
    __builtin_va_list args;
    int r;

    __builtin_va_start(args, fmt);
    r = vsnprintf(buf, count, fmt, args);
    __builtin_va_end(args);
    return r;
}

int sprintf(char *buf, const char *fmt, ...)
{
    __builtin_va_list args;
    int r;

    __builtin_va_start(args, fmt);
    r = ((qts_vsprintf_fn)__imp___stdio_common_vsprintf)(
        QTS_PRINTF_LEGACY_VSPRINTF_NULL_TERMINATION, buf, (qts_size_t)-1,
        fmt, 0, args);
    __builtin_va_end(args);
    return r < 0 ? -1 : r;
}

int vfprintf(void *stream, const char *fmt, __builtin_va_list args)
{
    return ((qts_vfprintf_fn)__imp___stdio_common_vfprintf)(0, stream, fmt,
                                                            0, args);
}

int fprintf(void *stream, const char *fmt, ...)
{
    __builtin_va_list args;
    int r;

    __builtin_va_start(args, fmt);
    r = vfprintf(stream, fmt, args);
    __builtin_va_end(args);
    return r;
}

int printf(const char *fmt, ...)
{
    __builtin_va_list args;
    int r;

    __builtin_va_start(args, fmt);
    r = vfprintf(((qts_iob_fn)__imp___acrt_iob_func)(1), fmt, args);
    __builtin_va_end(args);
    return r;
}

/* ---- symbols clang-cl code expects from the Microsoft CRT ---- */

/* _fltused (referenced by every object that uses floating point) is not
   defined here: the Free Pascal RTL already defines it. qts_closure.c
   stands in for it in build-objs.bat's closure check. */

/* Stack probe for frames larger than a page (size in rax; touches each page
   so the guard page grows the stack; preserves every register). Same code
   as compiler-rt's x86_64 chkstk. */
__asm__(".intel_syntax noprefix\n"
        ".text\n"
        ".globl __chkstk\n"
        ".def __chkstk; .scl 2; .type 32; .endef\n"
        ".p2align 4\n"
        "__chkstk:\n"
        "    push rcx\n"
        "    push rax\n"
        "    cmp rax, 0x1000\n"
        "    lea rcx, [rsp + 24]\n"
        "    jb .Lqts_chkstk_last\n"
        ".Lqts_chkstk_page:\n"
        "    sub rcx, 0x1000\n"
        "    test qword ptr [rcx], rcx\n"
        "    sub rax, 0x1000\n"
        "    cmp rax, 0x1000\n"
        "    ja .Lqts_chkstk_page\n"
        ".Lqts_chkstk_last:\n"
        "    sub rcx, rax\n"
        "    test qword ptr [rcx], rcx\n"
        "    pop rax\n"
        "    pop rcx\n"
        "    ret\n"
        ".att_syntax prefix\n");

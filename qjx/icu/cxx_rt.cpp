// As poucas funcoes da biblioteca padrao do C++ (libc++) que o ICU usa,
// sobre o Win32. Evita ligar a libc++/libc++abi, que o Zig 0.17.1 nao
// consegue compilar para windows-msvc.
#include <condition_variable>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

static_assert(sizeof(std::mutex) == sizeof(SRWLOCK), "mutex");
static_assert(sizeof(std::condition_variable) == sizeof(CONDITION_VARIABLE), "condvar");
#define M(p) reinterpret_cast<PSRWLOCK>(p)
#define C(p) reinterpret_cast<PCONDITION_VARIABLE>(p)

_LIBCPP_BEGIN_NAMESPACE_STD
void mutex::lock() { AcquireSRWLockExclusive(M(this)); }
void mutex::unlock() noexcept { ReleaseSRWLockExclusive(M(this)); }
void condition_variable::notify_all() noexcept { WakeAllConditionVariable(C(this)); }
void condition_variable::wait(unique_lock<mutex>& lk) noexcept
{
    SleepConditionVariableSRW(C(this), M(lk.mutex()), INFINITE, 0);
}

// 0 = nunca chamado, 1 = em execucao, ~0 = concluido (valores da libc++)
static SRWLOCK once_mu = SRWLOCK_INIT;
static CONDITION_VARIABLE once_cv = CONDITION_VARIABLE_INIT;
void __call_once(volatile once_flag::_State_type& flag, void* arg, void (*func)(void*))
{
    AcquireSRWLockExclusive(&once_mu);
    while (flag == 1)
        SleepConditionVariableSRW(&once_cv, &once_mu, INFINITE, 0);
    if (flag == 0) {
        flag = 1;
        ReleaseSRWLockExclusive(&once_mu);
        func(arg);
        AcquireSRWLockExclusive(&once_mu);
        flag = ~once_flag::_State_type(0);
        ReleaseSRWLockExclusive(&once_mu);
        WakeAllConditionVariable(&once_cv);
        return;
    }
    ReleaseSRWLockExclusive(&once_mu);
}
_LIBCPP_END_NAMESPACE_STD

_LIBCPP_BEGIN_NAMESPACE_STD
[[noreturn]] void __libcpp_verbose_abort(const char* fmt, ...) noexcept
{
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    abort();
}
_LIBCPP_END_NAMESPACE_STD

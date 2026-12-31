/*
 * quickts static linking: force-included (/FI) when building the objects for
 * Free Pascal (build-objs.bat). Renames the Win32 calls that the engine
 * makes (threads, the clock, the time zone) to the qts_k32_ thunks of qts_rt.c,
 * so the objects reference __imp_qts_k32_* and never the host's own kernel32
 * imports.
 * Keep in step with the QTS_K32 entries of qts_rt_syms.h.
 */
#ifndef QTS_STATIC_H
#define QTS_STATIC_H

#define name qts_k32_name
#define AcquireSRWLockExclusive qts_k32_AcquireSRWLockExclusive
#define ReleaseSRWLockExclusive qts_k32_ReleaseSRWLockExclusive
#define InitializeSRWLock qts_k32_InitializeSRWLock
#define InitializeConditionVariable qts_k32_InitializeConditionVariable
#define WakeConditionVariable qts_k32_WakeConditionVariable
#define WakeAllConditionVariable qts_k32_WakeAllConditionVariable
#define SleepConditionVariableSRW qts_k32_SleepConditionVariableSRW
#define GetLastError qts_k32_GetLastError
#define Sleep qts_k32_Sleep
#define QueryPerformanceCounter qts_k32_QueryPerformanceCounter
#define QueryPerformanceFrequency qts_k32_QueryPerformanceFrequency
#define GetSystemTimeAsFileTime qts_k32_GetSystemTimeAsFileTime
#define GetSystemTimePreciseAsFileTime qts_k32_GetSystemTimePreciseAsFileTime

#define LoadLibraryA qts_k32_LoadLibraryA
#define GetProcAddress qts_k32_GetProcAddress
#define FreeLibrary qts_k32_FreeLibrary
#define GetSystemTime qts_k32_GetSystemTime
#define SystemTimeToFileTime qts_k32_SystemTimeToFileTime
#define InitOnceExecuteOnce qts_k32_InitOnceExecuteOnce
#define GetTimeZoneInformation qts_k32_GetTimeZoneInformation
#define InitializeCriticalSection qts_k32_InitializeCriticalSection
#define EnterCriticalSection qts_k32_EnterCriticalSection
#define LeaveCriticalSection qts_k32_LeaveCriticalSection
#define SleepConditionVariableCS qts_k32_SleepConditionVariableCS

/* the JIT: MIR's executable memory, and its process id and clock */
#define VirtualAlloc qts_k32_VirtualAlloc
#define VirtualFree qts_k32_VirtualFree
#define VirtualProtect qts_k32_VirtualProtect
#define GetSystemInfo qts_k32_GetSystemInfo
#define GetCurrentProcessId qts_k32_GetCurrentProcessId

#endif /* QTS_STATIC_H */

typedef LONG AIWN_NTSTATUS;
#ifndef STATUS_SUCCESS
#  define STATUS_SUCCESS ((AIWN_NTSTATUS)0x00000000L)
#endif

/* NtCreateTimer2 (Windows 8+/10+ ntdll.dll) with EX_TIMER_HIGH_RESOLUTION
 * (0x4, Windows 10 1803+) provides sub-millisecond timer granularity without
 * mutating the global system timer tick via NtSetTimerResolution or winmm.
 * Falls back to CreateWaitableTimerExW(..., CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)
 * when NtCreateTimer2 is unavailable. */
#ifndef AIWN_TIMER_HIGH_RESOLUTION
#  define AIWN_TIMER_HIGH_RESOLUTION 0x00000004u /* EX_TIMER_HIGH_RESOLUTION */
#endif
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#  define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002u
#endif
#ifndef TIMER_ALL_ACCESS
#  define TIMER_ALL_ACCESS (STANDARD_RIGHTS_REQUIRED | SYNCHRONIZE | 0x0003u)
#endif

/* NT Timer2 parameter blocks (Windows 8+/10+ ntdll.dll):
 * - AIWN_T2_SET_PARAMETERS (Version == 0): NoWakeTolerance == 0 disables
 *   timer coalescing in 100ns units so sleeps and profiler ticks fire promptly.
 * - NtSetTimer2 DueTime: negative 64-bit integer specifies a relative delay
 *   in 100-nanosecond units (e.g. -10 * us); positive specifies an absolute
 *   FILETIME-epoch timestamp. Period is positive 100ns units (or NULL). */
typedef struct _AIWN_T2_SET_PARAMETERS {
  ULONG Version;
  ULONG Reserved;
  LONGLONG NoWakeTolerance;
} AIWN_T2_SET_PARAMETERS;

typedef struct _AIWN_T2_CANCEL_PARAMETERS {
  ULONG Version;
  ULONG Reserved;
} AIWN_T2_CANCEL_PARAMETERS;

extern AIWN_NTSTATUS NTAPI NtDelayExecution(BOOLEAN, PLARGE_INTEGER);

typedef AIWN_NTSTATUS(NTAPI *PFN_NtCreateTimer2)(
    PHANDLE TimerHandle, PVOID Reserved1, PVOID ObjectAttributes,
    ULONG Attributes, ACCESS_MASK DesiredAccess);
typedef AIWN_NTSTATUS(NTAPI *PFN_NtSetTimer2)(
    HANDLE TimerHandle, PLARGE_INTEGER DueTime, PLARGE_INTEGER Period,
    AIWN_T2_SET_PARAMETERS *Parameters);
typedef AIWN_NTSTATUS(NTAPI *PFN_NtCancelTimer2)(
    HANDLE TimerHandle, AIWN_T2_CANCEL_PARAMETERS *Parameters);
typedef AIWN_NTSTATUS(NTAPI *PFN_NtWaitForSingleObject)(
    HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout);

static PFN_NtCreateTimer2 pNtCreateTimer2;
static PFN_NtSetTimer2 pNtSetTimer2;
static PFN_NtCancelTimer2 pNtCancelTimer2;
static PFN_NtWaitForSingleObject pNtWaitForSingleObject;

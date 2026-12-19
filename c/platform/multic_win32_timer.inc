typedef struct {
  HANDLE handle;
  bool is_timer2;
} WinTimer;

static bool WinTimerCreate(WinTimer *t) {
  if (pNtCreateTimer2 && pNtSetTimer2 && pNtCancelTimer2) {
    HANDLE h = NULL;
    AIWN_NTSTATUS st = pNtCreateTimer2(
        &h, NULL, NULL, AIWN_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (st != STATUS_SUCCESS) {
      /* Windows 8/10 builds older than 1803 lack TIMER_HIGH_RESOLUTION on
       * NtCreateTimer2; retry with default Timer2 attributes. */
      st = pNtCreateTimer2(&h, NULL, NULL, 0, TIMER_ALL_ACCESS);
    }
    if (st == STATUS_SUCCESS && h) {
      t->handle = h;
      t->is_timer2 = true;
      return true;
    }
  }
  HANDLE h = CreateWaitableTimerExW(
      NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  if (!h)
    h = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
  if (h) {
    t->handle = h;
    t->is_timer2 = false;
    return true;
  }
  t->handle = NULL;
  t->is_timer2 = false;
  return false;
}

static bool WinTimerSet(const WinTimer *t, int64_t due_100ns,
                        int64_t period_100ns) {
  if (!t->handle)
    return false;
  LARGE_INTEGER due = {.QuadPart = due_100ns};
  if (t->is_timer2) {
    LARGE_INTEGER period = {.QuadPart = period_100ns};
    AIWN_T2_SET_PARAMETERS params = {0};
    return pNtSetTimer2(t->handle, &due, period_100ns > 0 ? &period : NULL,
                        &params) == STATUS_SUCCESS;
  }
  LONG period_ms = 0;
  if (period_100ns > 0) {
    int64_t ms = (period_100ns + 9999) / 10000;
    period_ms = ms > INT32_MAX ? INT32_MAX : (LONG)ms;
  }
  return SetWaitableTimer(t->handle, &due, period_ms, NULL, NULL, FALSE) != 0;
}

static void WinTimerCancel(const WinTimer *t) {
  if (!t->handle)
    return;
  if (t->is_timer2) {
    AIWN_T2_CANCEL_PARAMETERS params = {0};
    pNtCancelTimer2(t->handle, &params);
  } else {
    CancelWaitableTimer(t->handle);
  }
}

static DWORD WinWaitSingle(HANDLE h) {
  if (pNtWaitForSingleObject) {
    AIWN_NTSTATUS st = pNtWaitForSingleObject(h, FALSE, NULL);
    return st == STATUS_SUCCESS ? WAIT_OBJECT_0 : WAIT_FAILED;
  }
  return WaitForSingleObject(h, INFINITE);
}

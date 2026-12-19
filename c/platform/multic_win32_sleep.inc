/* Event/timer sleep-wake state machine on cores[c].sleep:
 *   0 = IDLE    (running)
 *   1 = WAITING (entering or blocked in WaitForMultipleObjects)
 *   2 = WOKEN   (a single waker claimed 1->2 and will call SetEvent)
 *
 * Every 1->2 CAS pairs 1-to-1 with a single SetEvent(wake_event) and a
 * matching consumption (either WaitForMultipleObjects returning WAIT_OBJECT_0
 * or WinWaitSingle(wake_event)), so wake_event never leaks into a later
 * sleep and MPAwake never loses a wakeup. */
enum {
  WIN_SLEEP_IDLE = 0,
  WIN_SLEEP_WAITING = 1,
  WIN_SLEEP_WOKEN = 2,
};

static bool EnsureCoreSleepHandles(CCPU *c) {
  if (!c->wake_event) {
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!ev)
      return false;
    c->wake_event = ev;
  }
  if (!c->sleep_timer) {
    WinTimer t;
    if (WinTimerCreate(&t)) {
      c->sleep_timer = t.handle;
      c->sleep_timer_is_t2 = t.is_timer2;
    }
  }
  return true;
}

void MPSleepHP(int64_t us) {
  CCPU *c = &cores[core_num];
  if (LBtr(&c->no_sleep, 0))
    return;
  if (us <= 0)
    return;
  if (!EnsureCoreSleepHandles(c)) {
    LARGE_INTEGER delay = {.QuadPart = -us * 10};
    NtDelayExecution(FALSE, &delay);
    return;
  }
  __atomic_store_n(&c->sleep, WIN_SLEEP_WAITING, __ATOMIC_SEQ_CST);
  if (LBtr(&c->no_sleep, 0)) {
    int64_t expected = WIN_SLEEP_WAITING;
    if (__atomic_compare_exchange_n(&c->sleep, &expected, WIN_SLEEP_IDLE, 0,
                                    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
      return;
    /* A waker already transitioned 1->2 and is signaling wake_event; drain it. */
    WinWaitSingle(c->wake_event);
    __atomic_store_n(&c->sleep, WIN_SLEEP_IDLE, __ATOMIC_SEQ_CST);
    return;
  }
  WinTimer t = {.handle = c->sleep_timer, .is_timer2 = c->sleep_timer_is_t2};
  int64_t due_100ns = (us > INT64_MAX / 10) ? -INT64_MAX : (-us * 10);
  if (WinTimerSet(&t, due_100ns, 0)) {
    HANDLE handles[2] = {c->wake_event, t.handle};
    DWORD w = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    if (w == WAIT_OBJECT_0) {
      WinTimerCancel(&t);
      __atomic_store_n(&c->sleep, WIN_SLEEP_IDLE, __ATOMIC_SEQ_CST);
      return;
    }
  } else {
    DWORD ms = (DWORD)((us + 999) / 1000);
    if (WaitForSingleObject(c->wake_event, ms ? ms : 1) == WAIT_OBJECT_0) {
      __atomic_store_n(&c->sleep, WIN_SLEEP_IDLE, __ATOMIC_SEQ_CST);
      return;
    }
  }
  /* Timer expired (or wait failed): try 1->0. If a waker beat us and set
   * 1->2, drain its paired SetEvent so the next sleep starts clean. */
  int64_t expected = WIN_SLEEP_WAITING;
  if (!__atomic_compare_exchange_n(&c->sleep, &expected, WIN_SLEEP_IDLE, 0,
                                   __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
    WinWaitSingle(c->wake_event);
    __atomic_store_n(&c->sleep, WIN_SLEEP_IDLE, __ATOMIC_SEQ_CST);
  }
}

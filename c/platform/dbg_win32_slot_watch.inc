void DebuggerClientWatchThisTID(void) {
  DWORD wait = WaitForSingleObject(debugger_mtx, INFINITE);
  if (wait != WAIT_OBJECT_0) {
    if (wait == WAIT_ABANDONED)
      ReleaseMutex(debugger_mtx);
    return;
  }
  int64_t tr;
  for (tr = 0; tr < HARD_CORE_CNT; tr++)
    if (!__atomic_load_n(&active_threads[tr], __ATOMIC_ACQUIRE))
      break;
  if (tr < HARD_CORE_CNT) {
    HANDLE thread = NULL;
    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(),
                        GetCurrentProcess(), &thread, 0, FALSE,
                        DUPLICATE_SAME_ACCESS)) {
      HANDLE resume = CreateEventA(NULL, FALSE, FALSE, NULL);
      if (resume) {
        active_tids[tr] = GetCurrentThreadId();
        thread_resume_ev[tr] = resume;
        /* Publish a complete slot record to lock-free lookup readers. */
        __atomic_store_n(&active_threads[tr], thread, __ATOMIC_RELEASE);
      } else {
        CloseHandle(thread);
      }
    }
  }
  ReleaseMutex(debugger_mtx);
}

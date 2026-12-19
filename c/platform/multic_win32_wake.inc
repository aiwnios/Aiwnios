void MPAwake(int64_t c) {
  if (c < 0 || c >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  CCPU *core = &cores[c];
  LBts(&core->no_sleep, 0);
  int64_t expected = WIN_SLEEP_WAITING;
  if (!__atomic_compare_exchange_n(&core->sleep, &expected, WIN_SLEEP_WOKEN, 0,
                                   __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
    return;
  SetEvent(core->wake_event);
}

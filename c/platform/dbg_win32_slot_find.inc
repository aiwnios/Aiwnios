static int64_t FindThreadSlotByTid(DWORD tid) {
  for (int64_t tr = 0; tr < HARD_CORE_CNT; tr++) {
    if (!__atomic_load_n(&active_threads[tr], __ATOMIC_ACQUIRE))
      break;
    if (active_tids[tr] == tid)
      return tr;
  }
  return -1;
}

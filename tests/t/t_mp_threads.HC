// Multithreading, atomic RMW, spinlock, and deadlock-freedom regression test.
// Runs on both native (MIR) and WebAssembly runtimes.

I64 mp_fail_cnt = 0;

U0 MpCheck(Bool cond, U8 *msg) {
  if (!cond) {
    lock mp_fail_cnt++;
    "MP_THREADS_FAIL: %s\n", msg;
  }
}

// 1. Parallel JobQue fan-out & sum across all available cores.
I64 mp_sum_n = 20000;
I64 MpSumWorker(I64 ncores) {
  I64 lo = mp_sum_n * Gs->num / ncores;
  I64 hi = mp_sum_n * (Gs->num + 1) / ncores;
  I64 i, s = 0;
  for (i = lo; i < hi; i++)
    s += i;
  return s;
}

U0 TestJobQueSum() {
  I64 ncores = mp_cnt;
  if (ncores < 1) ncores = 1;
  if (ncores > MP_PROCESSORS_NUM) ncores = MP_PROCESSORS_NUM;
  CJob *jobs[MP_PROCESSORS_NUM];
  I64 i, total = 0;
  for (i = 0; i < ncores; i++)
    jobs[i] = JobQue(&MpSumWorker, ncores, i, 0);
  for (i = 0; i < ncores; i++)
    total += JobResGet(jobs[i]);
  I64 expected = mp_sum_n * (mp_sum_n - 1) / 2;
  MpCheck(total == expected, "JobQue parallel sum mismatch");
}

// 2. Atomic lock RMW under multi-core contention.
I64 mp_atomic_cnt = 0;
#define ATOMIC_ITERS 25000
I64 MpAtomicWorker(I64) {
  I64 i;
  for (i = 0; i < ATOMIC_ITERS; i++)
    lock mp_atomic_cnt++;
  return 1;
}

U0 TestAtomicContention() {
  I64 ncores = mp_cnt;
  if (ncores < 1) ncores = 1;
  if (ncores > 4) ncores = 4;
  CJob *jobs[4];
  I64 i;
  mp_atomic_cnt = 0;
  for (i = 0; i < ncores; i++)
    jobs[i] = JobQue(&MpAtomicWorker, 0, i, 0);
  for (i = 0; i < ncores; i++)
    JobResGet(jobs[i]);
  MpCheck(mp_atomic_cnt == ncores * ATOMIC_ITERS, "Atomic lock++ lost updates");
}

// 3. Spinlock (LBts / LBtr) mutual exclusion & deadlock-freedom across cores.
I64 mp_spin = 0;
I64 mp_inv_a = 0;
I64 mp_inv_b = 0;
I64 mp_inv_bad = 0;
#define SPIN_ITERS 1000
I64 MpSpinWorker(I64) {
  I64 i;
  for (i = 0; i < SPIN_ITERS; i++) {
    while (LBts(&mp_spin, 0))
      Yield;
    mp_inv_a++;
    mp_inv_b += 2;
    if (mp_inv_b != mp_inv_a * 2)
      mp_inv_bad++;
    LBtr(&mp_spin, 0);
  }
  return 1;
}

U0 TestSpinlockNoDeadlock() {
  I64 ncores = mp_cnt;
  if (ncores < 1) ncores = 1;
  if (ncores > 4) ncores = 4;
  CJob *jobs[4];
  I64 i;
  mp_spin = 0;
  mp_inv_a = 0;
  mp_inv_b = 0;
  mp_inv_bad = 0;
  for (i = 0; i < ncores; i++)
    jobs[i] = JobQue(&MpSpinWorker, 0, i, 0);
  for (i = 0; i < ncores; i++)
    JobResGet(jobs[i]);
  MpCheck(mp_inv_bad == 0, "Spinlock mutual exclusion violated");
  MpCheck(mp_inv_a == ncores * SPIN_ITERS, "Spinlock count mismatch");
  MpCheck(mp_inv_b == ncores * SPIN_ITERS * 2, "Spinlock invariant mismatch");
  MpCheck(mp_spin == 0, "Spinlock leaked locked state");
}

// 4. Cooperative Spawn + Yield + Sleep task completion (bounded wait).
I64 mp_spawn_done = 0;
U0 MpSpawnWorker(I64 id) {
  I64 i;
  for (i = 0; i < 10; i++) {
    Yield;
    if ((i & 3) == 0)
      Sleep(1);
  }
  lock mp_spawn_done += (id + 1);
}

U0 TestSpawnTasks() {
  I64 i, waited = 0;
  mp_spawn_done = 0;
  for (i = 0; i < 4; i++)
    Spawn(&MpSpawnWorker, i, "MpTest", 0);
  while (mp_spawn_done < 10 && waited < 150) {
    Sleep(10);
    waited++;
  }
  "  spawn_done=%d waited=%d\n", mp_spawn_done, waited;
  MpCheck(mp_spawn_done == 10, "Spawned tasks deadlocked or missed updates");
}

// 5. Cross-core try/catch after LBts/LBtr (regression guard).
I64 mp_eh_flag = 0;
I64 MpTryCatchWorker(I64) {
  I64 caught = 0;
  LBts(&mp_eh_flag, 0);
  try {
    throw('MPT1');
  } catch {
    if (Fs->except_ch == 'MPT1') {
      caught = 1;
      Fs->catch_except = TRUE;
    }
  }
  LBtr(&mp_eh_flag, 0);
  return caught;
}

U0 TestCrossCoreTryCatch() {
  I64 target = 0, res;
  CJob *j;
  if (mp_cnt >= 2)
    target = 1;
  j = JobQue(&MpTryCatchWorker, 0, target, 0);
  res = JobResGet(j);
  MpCheck(res == 1, "Cross-core try/catch after LBts failed");
  MpCheck(mp_eh_flag == 0, "Cross-core LBtr did not clear flag");
}

U0 RunMpThreadTests() {
  U8 *res_str;
  "MP[1/5] JobQueSum (mp_cnt=%d)...\n", mp_cnt;
  TestJobQueSum;
  "MP[2/5] AtomicContention...\n";
  TestAtomicContention;
  "MP[3/5] SpinlockNoDeadlock...\n";
  TestSpinlockNoDeadlock;
  "MP[4/5] SpawnTasks...\n";
  TestSpawnTasks;
  "MP[5/5] CrossCoreTryCatch...\n";
  TestCrossCoreTryCatch;
  if (mp_fail_cnt == 0)
    res_str = MStrPrint("MP_THREADS_PASS (mp_cnt=%d)\n", mp_cnt);
  else
    res_str = MStrPrint("MP_THREADS_FAILED (fails=%d, mp_cnt=%d)\n", mp_fail_cnt, mp_cnt);
  "%s", res_str;
  FileWrite("/mp_test_result.txt", res_str, StrLen(res_str));
  Free(res_str);
}

RunMpThreadTests;

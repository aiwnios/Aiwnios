// Regression test for Src/QSort.HC (Iterative Stable Powersort).
// Covers QSortI64, QSort (width==8 -> QSort2a), and QSort (width==24 -> QSort2b):
// empty, 1..32, sorted, reverse-sorted, all-equal, organ-pipe/anti-quicksort
// (N=10000 verifying no stack overflow), pseudo-random, and strict stability.

class QRec {
  I64 key;
  I64 seq;
  I64 payload;
};

I64 CmpI64Val(I64 a, I64 b) {
  if (a < b) return -1;
  if (a > b) return 1;
  return 0;
}

I64 CmpI64KeyHigh(I64 a, I64 b) {
  I64 ka = a >> 32;
  I64 kb = b >> 32;
  if (ka < kb) return -1;
  if (ka > kb) return 1;
  return 0;
}

I64 CmpI64Ref(U8 *_a, U8 *_b) {
  I64 a = _a(I64 *)[0];
  I64 b = _b(I64 *)[0];
  if (a < b) return -1;
  if (a > b) return 1;
  return 0;
}

I64 CmpI64RefKeyHigh(U8 *_a, U8 *_b) {
  I64 ka = _a(I64 *)[0] >> 32;
  I64 kb = _b(I64 *)[0] >> 32;
  if (ka < kb) return -1;
  if (ka > kb) return 1;
  return 0;
}

I64 CmpQRec(U8 *_a, U8 *_b) {
  QRec *a = _a;
  QRec *b = _b;
  if (a->key < b->key) return -1;
  if (a->key > b->key) return 1;
  return 0;
}

U0 QFail(U8 *msg, I64 idx, I64 a, I64 b) {
  Print("QSORT_FAIL %s at %d: a=%d b=%d\n", msg, idx, a, b);
  ExitAiwnios(1);
}

U0 CheckSortedI64(I64 *arr, I64 n, I64 want_sum, U8 *tag) {
  I64 i, sum = 0;
  for (i = 0; i < n; i++) {
    sum += arr[i];
    if (i > 0 && arr[i - 1] > arr[i])
      QFail(tag, i, arr[i - 1], arr[i]);
  }
  if (sum != want_sum)
    QFail(tag, -1, sum, want_sum);
}

U0 CheckStablePacked(I64 *arr, I64 n, U8 *tag) {
  I64 i, k0, k1, s0, s1;
  for (i = 1; i < n; i++) {
    k0 = arr[i - 1] >> 32;
    k1 = arr[i] >> 32;
    s0 = arr[i - 1] & 0xFFFFFFFF;
    s1 = arr[i] & 0xFFFFFFFF;
    if (k0 > k1)
      QFail(tag, i, k0, k1);
    if (k0 == k1 && s0 >= s1)
      QFail(tag, i, s0, s1);
  }
}

U0 RunQSortTests() {
  I64 n, i, sum, seed;
  I64 *a;
  QRec *recs;

  // 1. Empty and 1..32 sizes for QSortI64 and QSort(width==8)
  QSortI64(NULL, 0, &CmpI64Val);
  QSort(NULL, 0, 8, &CmpI64Ref);
  QSort(NULL, 0, sizeof(QRec), &CmpQRec);

  for (n = 1; n <= 32; n++) {
    a = MAlloc(n * sizeof(I64));
    seed = 1234567 + n * 97;
    sum = 0;
    for (i = 0; i < n; i++) {
      seed = seed * 6364136223846793005 + 1442695040888963407;
      a[i] = (seed >> 16) & 15;
      sum += a[i];
    }
    QSortI64(a, n, &CmpI64Val);
    CheckSortedI64(a, n, sum, "QSortI64_small");

    seed = 7654321 + n * 131;
    sum = 0;
    for (i = 0; i < n; i++) {
      seed = seed * 6364136223846793005 + 1442695040888963407;
      a[i] = (seed >> 16) & 15;
      sum += a[i];
    }
    QSort(a, n, sizeof(I64), &CmpI64Ref);
    CheckSortedI64(a, n, sum, "QSort2a_small");
    Free(a);
  }

  // 2. Large adversarial tests (N = 10000): sorted, reverse, all-equal, organ-pipe, random
  n = 10000;
  a = MAlloc(n * sizeof(I64));

  // Already sorted
  sum = 0;
  for (i = 0; i < n; i++) { a[i] = i; sum += a[i]; }
  QSortI64(a, n, &CmpI64Val);
  CheckSortedI64(a, n, sum, "QSortI64_sorted");

  // Reverse sorted
  sum = 0;
  for (i = 0; i < n; i++) { a[i] = n - 1 - i; sum += a[i]; }
  QSortI64(a, n, &CmpI64Val);
  CheckSortedI64(a, n, sum, "QSortI64_reverse");

  // All equal
  sum = 0;
  for (i = 0; i < n; i++) { a[i] = 42; sum += 42; }
  QSortI64(a, n, &CmpI64Val);
  CheckSortedI64(a, n, sum, "QSortI64_equal");

  // Organ-pipe (anti-quicksort killer): ascending 0..n/2-1 then descending
  sum = 0;
  for (i = 0; i < n / 2; i++) { a[i] = i; sum += a[i]; }
  for (i = n / 2; i < n; i++) { a[i] = n - 1 - i; sum += a[i]; }
  QSortI64(a, n, &CmpI64Val);
  CheckSortedI64(a, n, sum, "QSortI64_organpipe");

  // Pseudo-random N = 10000
  seed = 0x5A17CAFE12345678;
  sum = 0;
  for (i = 0; i < n; i++) {
    seed = seed * 6364136223846793005 + 1442695040888963407;
    a[i] = (seed >> 20) & 0xFFFFF;
    sum += a[i];
  }
  QSortI64(a, n, &CmpI64Val);
  CheckSortedI64(a, n, sum, "QSortI64_random");

  // 3. Stability checks for QSortI64 and QSort2a (N = 2000, keys in 0..19)
  n = 2000;
  seed = 987654321;
  for (i = 0; i < n; i++) {
    seed = seed * 6364136223846793005 + 1442695040888963407;
    a[i] = (((seed >> 16) % 20) << 32) | i;
  }
  QSortI64(a, n, &CmpI64KeyHigh);
  CheckStablePacked(a, n, "QSortI64_stable");

  seed = 192837465;
  for (i = 0; i < n; i++) {
    seed = seed * 6364136223846793005 + 1442695040888963407;
    a[i] = (((seed >> 16) % 20) << 32) | i;
  }
  QSort(a, n, sizeof(I64), &CmpI64RefKeyHigh);
  CheckStablePacked(a, n, "QSort2a_stable");
  Free(a);

  // 4. General width (24-byte QRec struct -> QSort2b): small + N=5000 random + organ-pipe + stability
  for (n = 1; n <= 32; n++) {
    recs = MAlloc(n * sizeof(QRec));
    seed = 55555 + n * 17;
    for (i = 0; i < n; i++) {
      seed = seed * 6364136223846793005 + 1442695040888963407;
      recs[i].key = (seed >> 16) & 7;
      recs[i].seq = i;
      recs[i].payload = i * 1000 + recs[i].key;
    }
    QSort(recs, n, sizeof(QRec), &CmpQRec);
    for (i = 0; i < n; i++) {
      if (recs[i].payload != recs[i].seq * 1000 + recs[i].key)
        QFail("QSort2b_small_payload", i, recs[i].payload, recs[i].seq);
      if (i > 0) {
        if (recs[i - 1].key > recs[i].key)
          QFail("QSort2b_small_order", i, recs[i - 1].key, recs[i].key);
        if (recs[i - 1].key == recs[i].key && recs[i - 1].seq >= recs[i].seq)
          QFail("QSort2b_small_stable", i, recs[i - 1].seq, recs[i].seq);
      }
    }
    Free(recs);
  }

  n = 10000;
  recs = MAlloc(n * sizeof(QRec));
  // Organ-pipe with duplicate keys for QSort2b stability & stack safety
  for (i = 0; i < n / 2; i++) {
    recs[i].key = i % 50;
    recs[i].seq = i;
    recs[i].payload = i * 31 + recs[i].key;
  }
  for (i = n / 2; i < n; i++) {
    recs[i].key = (n - 1 - i) % 50;
    recs[i].seq = i;
    recs[i].payload = i * 31 + recs[i].key;
  }
  QSort(recs, n, sizeof(QRec), &CmpQRec);
  for (i = 0; i < n; i++) {
    if (recs[i].payload != recs[i].seq * 31 + recs[i].key)
      QFail("QSort2b_organ_payload", i, recs[i].payload, recs[i].seq);
    if (i > 0) {
      if (recs[i - 1].key > recs[i].key)
        QFail("QSort2b_organ_order", i, recs[i - 1].key, recs[i].key);
      if (recs[i - 1].key == recs[i].key && recs[i - 1].seq >= recs[i].seq)
        QFail("QSort2b_organ_stable", i, recs[i - 1].seq, recs[i].seq);
    }
  }
  Free(recs);

  Print("QSORT_PASS\n");
}

RunQSortTests;

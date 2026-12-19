# Sort comparison on Linux x86-64

**There is no single winner.** Aiwnios's typed hybrid does well on small
random inputs and monotone runs. On nearly ordered or periodic inputs,
plain Powersort often moves less data. Original pdqsort is strong on
random and duplicate-heavy input when stability is not required.
Original Fluxsort's indirect-record API beats the Aiwnios hybrid on
the largest 64-byte random records.

## What was measured

- Exact code: Aiwnios `1c3753de7f142e130d101eba3915ad5e1f39d1b4`
  and AIR submodule `e16f96a72ad6101f7dbd3d4cc527eee19a052278`.
  `aiwn` invokes the typed `c/aiwn_sort.h` path; `air` separately
  instantiates the public `vendor/air/include/air/sort.h` macro.
- AMD Ryzen 7 7745HX on Linux 7.3.8, GCC/G++ 16.2.1, glibc 2.44,
  `-O3 -march=native`, one process pinned to logical CPU 14. These
  are x86-64 results, not estimates of E2K throughput.
- `power` is an independent, literal implementation of
  [Munro and Wild's run-power policy](https://doi.org/10.4230/LIPIcs.ESA.2018.63).
  It merges natural runs with a single lazily allocated half-array buffer;
  no minrun extension, hybrid partition, galloping, or interpreter overhead.
  This is a textbook baseline, not a claim about optimized Powersort in
  Python or Java.
- `pdq` is the [original branchless pdqsort](https://github.com/orlp/pdqsort/tree/b1ef26a55cdb60d236a5cb199c4234c704f46726),
  with its direct inlined comparator. It is **unstable**.
- `flux` is [upstream Fluxsort](https://github.com/scandum/fluxsort/tree/93aac374c1bec5265efd3b8a593a0c2246473ea3)
  with its signed order callback: direct array for 8-byte elements and the
  supported indirect `fluxsort_size` API for 16/64-byte records. The
  primitive no-callback entry point and custom inlined record variant
  were not timed. No third-party sources are checked into this branch.
- `qsort` is glibc's callback ABI, **not guaranteed stable** by the C API.
  It happened to preserve ties in this run; that is not a portable property.
- `HolyC` is actual native AIR-compiled `Src/QSort.HC`, using
  `QSort`'s by-reference entry at widths 8, 16 and 64 (not `QSortI64`).
  It is a separately timed guest lane on CPU 10, eight samples of the
  first C input seed, not head-to-head ABBA. It validated byte-for-byte
  against an independent stable reference; no HolyC PMU counts are claimed.

The grid is 5 sizes × 3 widths × 8 distributions × 6 C/C++ algorithms.
Every key is signed 64-bit, using only the first 8 bytes of each element.
For records, identity and payload are never comparator tie-breakers. The
timed inputs were freshly copied outside the timer; allocations inside
the sort are timed. Arrays are warm and tiny cases batch repeated sorts.
The four blocks use different deterministic inputs for random cases, with
a rotated forward order and its reverse in each block. This gives
ABBA order for each pair and eight timed samples per cell. The table is
the median sort-only elapsed time; gaps below 5% are not ranked.

`1pct` attempts 1% random swaps (one minimum at tiny N); `organ` is
an organ pipe; `saw` has period 31; `dups8` holds eight distinct keys;
`m3killer` is Musser's median-of-three killer pattern, not an assertion
that it defeats each implementation's actual pivot sampler. The grid
is a bounded test, not a proof of worst-case behavior.

Every output was checked against an independently sorted key stream.
Record sorts additionally proved exact payload preservation and a unique
permutation; the stable algorithms were required to preserve tie order.
Identical 8-byte keys have no separate identity, so stability is only
observed at 16/64 bytes. All 11,520 timed native samples across the first pass and whole-grid
repeat, 5,760 sort-only
PMU samples, 720 standalone comparator-count samples and 1,080 guest
samples passed their oracle. The PMU run used the same user-space events
as `perf stat` with a gated, non-multiplexed Linux event group for each
batch. It includes the two clock reads and loop overhead, but does not
include input preparation or output validation. The separate `perf stat`
spot run checks hardware availability; it includes startup and validation
and is not used as the table. [The metric CSV](sort_benchmark_metrics.csv)
has separate cycles, instructions, branches, branch misses, ranges and
first-seed comparator counts. Comparator counts are calls to each
implementation's interface, not necessarily equal numbers of comparisons
inside that call. Small-sample ranges also show host jitter and clock
granularity; do not treat tiny deltas as significance tests. The identical
binary repeated the whole timing grid: median change of a cell's median
was 1.18% in absolute terms (90th percentile 5.55%). The two highlighted
gaps repeated: 8B 1%-swap Aiwnios/Powersort/pdqsort at 9.058/2.960/1.927
ms, and 64B random Aiwnios/Fluxsort at 21.516/17.152 ms.

## Where the gap is

Times below are milliseconds for 262,144 elements on this machine:

| Case | Aiwnios | Plain Powersort | pdqsort (unstable) | Fluxsort | glibc qsort |
| --- | ---: | ---: | ---: | ---: | ---: |
| 8B random | 6.346 | 20.341 | 6.015 | 10.495 | 28.660 |
| 8B 1% swaps | 9.051 | 2.949 | 1.924 | 5.897 | 11.606 |
| 8B organ pipe | 0.893 | 0.384 | 6.306 | 1.136 | 8.003 |
| 8B eight keys | 1.864 | 9.551 | 0.885 | 2.135 | 16.952 |
| 64B random | 21.484 | 26.537 | 13.750 | 15.849 | 37.346 |
| 64B median-of-three pattern | 9.655 | 4.723 | 12.939 | 5.182 | 12.172 |

Aiwnios beat glibc by over 5% in 117/120 cells and lost by over 5%
in 2/120. It beat pdqsort by over 5% in 59, lost by over 5% in 51,
and was inside that band in 10; that comparison does not price in
stability. Relative to textbook Powersort the counts were 68/46/6,
and relative to callback Fluxsort they were 103/15/2. These are counts
of benchmark cases, not statistical wins on arbitrary inputs.

Two next experiments have specific controls:

1. **Mostly ordered 8-byte inputs:** after the natural-run scan, route
   mostly ordered inputs into stable run merging instead of grouping
   short runs blindly into a partition-sort region. Compare against
   1%, 0.1%, periodic, organ-pipe and all-random controls; don't slow the
   current monotone fast path. On the 1% case ordinary Powersort is
   already 3.1× faster.
2. **Wide random records:** prototype stable key/index sorting with one
   final payload gather once element width and total byte size warrant
   it. The upstream indirect Fluxsort case already gives a real stable
   control (15.85 vs 21.48 ms); the hybrid retired 153M instructions
   versus 135M for that control despite fewer branches. Treat record
   movement as a hypothesis to measure, not a proven attribution from
   PMU counters. For HolyC, profile indirect callback and byte-copy
   overhead before changing its sort strategy.

## Reproduce

From the repository root with its AIR submodule populated:

```sh
git clone https://github.com/orlp/pdqsort.git /tmp/pdqsort-pin
git -C /tmp/pdqsort-pin checkout b1ef26a55cdb60d236a5cb199c4234c704f46726
git clone https://github.com/scandum/fluxsort.git /tmp/fluxsort-pin
git -C /tmp/fluxsort-pin checkout 93aac374c1bec5265efd3b8a593a0c2246473ea3
SORT_PMU=1 bash tests/bench_sort/run.sh /tmp/sort-results /tmp/pdqsort-pin /tmp/fluxsort-pin 14
scripts/build-native.sh --bazel --backend AIR --bootstrap --build-dir /tmp/sort-native
bash tests/bench_sort/run_holy.sh /tmp/sort-guest /tmp/sort-results/time /tmp/sort-native 10
python3 tests/bench_sort/report.py /tmp/sort-results /tmp/sort-metrics.csv \
  /tmp/sort-table.md --holy /tmp/sort-guest/holy.csv
# For the repeat column, rerun the same binary on the same core and pass
# --repeat /tmp/sort-repeat.csv when generating the report.
taskset -c 14 /tmp/sort-results/time > /tmp/sort-repeat.csv
taskset -c 14 perf stat -r 4 -e cycles:u,instructions:u,branches:u,branch-misses:u \
  /tmp/sort-results/time aiwn 262144 random 64
```

Omit `SORT_PMU=1` if hardware events are unavailable; the PMU fields will
be blank if regenerating metrics into a fresh output directory. External
runners can select their own logical CPUs. No end-to-end workloads or other architectures were measured; no
production sort was changed.

## Full timings

<!-- Generated with tests/bench_sort/report.py. Times in microseconds per sort. -->
| N | bytes | input | aiwn | air | power | pdq | flux | qsort | HolyC |
| - | - | - | - | - | - | - | - | - | - |
| 16 | 8 | random | 0.043 | 0.041 | 0.111 | 0.047 | 0.163 | 0.200 | 0.273 |
| 16 | 8 | sorted | 0.011 | 0.012 | 0.021 | 0.010 | 0.044 | 0.142 | 0.078 |
| 16 | 8 | reverse | 0.079 | 0.074 | 0.022 | 0.063 | 0.162 | 0.186 | 0.539 |
| 16 | 8 | 1pct | 0.011 | 0.011 | 0.042 | 0.017 | 0.049 | 0.150 | 0.090 |
| 16 | 8 | organ | 0.047 | 0.046 | 0.042 | 0.042 | 0.129 | 0.183 | 0.320 |
| 16 | 8 | saw | 0.011 | 0.009 | 0.021 | 0.011 | 0.044 | 0.141 | 0.078 |
| 16 | 8 | dups8 | 0.045 | 0.044 | 0.112 | 0.042 | 0.146 | 0.195 | 0.320 |
| 16 | 8 | m3killer | 0.031 | 0.032 | 0.083 | 0.029 | 0.125 | 0.174 | 0.234 |
| 16 | 16 | random | 0.052 | 0.051 | 0.108 | 0.052 | 0.244 | 0.267 | 0.830 |
| 16 | 16 | sorted | 0.009 | 0.009 | 0.019 | 0.011 | 0.130 | 0.189 | 0.340 |
| 16 | 16 | reverse | 0.096 | 0.092 | 0.023 | 0.093 | 0.250 | 0.227 | 1.719 |
| 16 | 16 | 1pct | 0.012 | 0.012 | 0.043 | 0.013 | 0.140 | 0.197 | 0.377 |
| 16 | 16 | organ | 0.046 | 0.047 | 0.044 | 0.046 | 0.231 | 0.237 | 1.006 |
| 16 | 16 | saw | 0.011 | 0.011 | 0.020 | 0.011 | 0.130 | 0.188 | 0.338 |
| 16 | 16 | dups8 | 0.048 | 0.048 | 0.112 | 0.045 | 0.243 | 0.260 | 1.031 |
| 16 | 16 | m3killer | 0.037 | 0.036 | 0.085 | 0.031 | 0.230 | 0.244 | 0.738 |
| 16 | 64 | random | 0.112 | 0.112 | 0.144 | 0.126 | 0.255 | 0.283 | 0.857 |
| 16 | 64 | sorted | 0.012 | 0.012 | 0.024 | 0.035 | 0.129 | 0.160 | 0.330 |
| 16 | 64 | reverse | 0.178 | 0.178 | 0.032 | 0.237 | 0.252 | 0.300 | 1.689 |
| 16 | 64 | 1pct | 0.019 | 0.019 | 0.053 | 0.038 | 0.138 | 0.179 | 0.367 |
| 16 | 64 | organ | 0.095 | 0.093 | 0.057 | 0.140 | 0.233 | 0.277 | 0.969 |
| 16 | 64 | saw | 0.012 | 0.012 | 0.025 | 0.035 | 0.130 | 0.157 | 0.334 |
| 16 | 64 | dups8 | 0.108 | 0.104 | 0.140 | 0.138 | 0.243 | 0.307 | 1.016 |
| 16 | 64 | m3killer | 0.084 | 0.081 | 0.108 | 0.102 | 0.228 | 0.259 | 0.730 |
| 64 | 8 | random | 0.569 | 0.418 | 0.487 | 0.274 | 0.920 | 1.114 | 2.184 |
| 64 | 8 | sorted | 0.027 | 0.027 | 0.060 | 0.062 | 0.115 | 0.731 | 0.316 |
| 64 | 8 | reverse | 0.043 | 0.039 | 0.063 | 0.124 | 0.113 | 0.883 | 0.389 |
| 64 | 8 | 1pct | 0.144 | 0.114 | 0.096 | 0.069 | 0.206 | 0.788 | 0.543 |
| 64 | 8 | organ | 0.225 | 0.242 | 0.108 | 0.304 | 0.312 | 0.878 | 0.707 |
| 64 | 8 | saw | 0.309 | 0.304 | 0.137 | 0.329 | 0.635 | 0.859 | 0.836 |
| 64 | 8 | dups8 | 0.521 | 0.332 | 0.511 | 0.219 | 0.852 | 1.112 | 2.049 |
| 64 | 8 | m3killer | 0.429 | 0.323 | 0.323 | 0.254 | 0.540 | 0.910 | 1.564 |
| 64 | 16 | random | 0.694 | 0.482 | 0.505 | 0.370 | 1.132 | 1.675 | 5.639 |
| 64 | 16 | sorted | 0.034 | 0.032 | 0.060 | 0.065 | 0.410 | 1.068 | 0.369 |
| 64 | 16 | reverse | 0.053 | 0.053 | 0.078 | 0.134 | 0.349 | 1.151 | 1.188 |
| 64 | 16 | 1pct | 0.110 | 0.138 | 0.106 | 0.082 | 0.555 | 1.096 | 1.086 |
| 64 | 16 | organ | 0.112 | 0.345 | 0.124 | 0.405 | 0.692 | 1.226 | 1.449 |
| 64 | 16 | saw | 0.128 | 0.355 | 0.151 | 0.439 | 1.109 | 1.269 | 1.473 |
| 64 | 16 | dups8 | 0.636 | 0.389 | 0.515 | 0.261 | 1.218 | 1.686 | 5.375 |
| 64 | 16 | m3killer | 0.357 | 0.331 | 0.335 | 0.395 | 0.984 | 1.357 | 3.932 |
| 64 | 64 | random | 1.927 | 0.870 | 0.626 | 0.820 | 1.263 | 1.504 | 5.750 |
| 64 | 64 | sorted | 0.049 | 0.046 | 0.089 | 0.242 | 0.434 | 0.865 | 0.391 |
| 64 | 64 | reverse | 0.129 | 0.096 | 0.133 | 0.410 | 0.378 | 1.177 | 1.250 |
| 64 | 64 | 1pct | 0.305 | 0.266 | 0.153 | 0.306 | 0.550 | 0.884 | 1.156 |
| 64 | 64 | organ | 0.313 | 0.655 | 0.194 | 0.947 | 0.701 | 1.307 | 1.531 |
| 64 | 64 | saw | 0.392 | 0.434 | 0.213 | 1.068 | 1.126 | 1.293 | 1.555 |
| 64 | 64 | dups8 | 1.831 | 0.894 | 0.626 | 0.707 | 1.246 | 1.506 | 5.367 |
| 64 | 64 | m3killer | 1.040 | 0.369 | 0.412 | 0.790 | 0.998 | 1.235 | 3.883 |
| 1024 | 8 | random | 12.597 | 10.760 | 16.158 | 7.977 | 22.169 | 33.894 | 57.781 |
| 1024 | 8 | sorted | 0.334 | 0.334 | 1.150 | 0.668 | 1.818 | 17.513 | 4.266 |
| 1024 | 8 | reverse | 0.631 | 0.612 | 1.150 | 1.558 | 1.929 | 19.776 | 5.078 |
| 1024 | 8 | 1pct | 11.075 | 10.630 | 3.655 | 2.393 | 9.758 | 21.947 | 22.812 |
| 1024 | 8 | organ | 3.599 | 3.933 | 1.633 | 8.682 | 4.007 | 19.590 | 10.359 |
| 1024 | 8 | saw | 15.342 | 14.953 | 4.972 | 4.304 | 21.316 | 25.842 | 30.844 |
| 1024 | 8 | dups8 | 4.823 | 5.065 | 13.784 | 2.338 | 10.797 | 30.480 | 53.062 |
| 1024 | 8 | m3killer | 7.903 | 6.159 | 6.660 | 7.959 | 8.960 | 21.520 | 27.750 |
| 1024 | 16 | random | 17.513 | 14.322 | 17.364 | 9.869 | 35.916 | 50.386 | 146.219 |
| 1024 | 16 | sorted | 0.519 | 0.594 | 0.965 | 0.668 | 6.790 | 25.972 | 4.625 |
| 1024 | 16 | reverse | 0.890 | 0.890 | 1.262 | 1.633 | 6.827 | 28.569 | 17.750 |
| 1024 | 16 | 1pct | 4.489 | 13.506 | 4.823 | 2.783 | 18.477 | 33.504 | 47.406 |
| 1024 | 16 | organ | 1.595 | 5.862 | 2.375 | 10.203 | 9.832 | 29.794 | 22.875 |
| 1024 | 16 | saw | 5.751 | 16.511 | 6.567 | 4.972 | 32.206 | 40.331 | 64.594 |
| 1024 | 16 | dups8 | 7.235 | 7.940 | 15.398 | 2.894 | 20.073 | 46.156 | 134.062 |
| 1024 | 16 | m3killer | 7.569 | 7.495 | 7.346 | 9.239 | 16.548 | 32.317 | 64.438 |
| 1024 | 64 | random | 47.195 | 37.548 | 30.870 | 29.237 | 38.291 | 48.976 | 146.625 |
| 1024 | 64 | sorted | 0.890 | 0.890 | 1.484 | 3.859 | 8.905 | 19.887 | 4.750 |
| 1024 | 64 | reverse | 2.374 | 2.078 | 2.820 | 6.530 | 9.053 | 26.121 | 18.250 |
| 1024 | 64 | 1pct | 13.357 | 20.926 | 6.976 | 11.131 | 21.520 | 24.933 | 47.875 |
| 1024 | 64 | organ | 5.788 | 12.467 | 3.859 | 32.057 | 11.576 | 27.011 | 23.750 |
| 1024 | 64 | saw | 15.138 | 18.997 | 10.389 | 15.732 | 34.283 | 33.986 | 65.375 |
| 1024 | 64 | dups8 | 19.294 | 19.887 | 23.894 | 9.498 | 20.629 | 40.962 | 133.500 |
| 1024 | 64 | m3killer | 24.637 | 14.248 | 11.279 | 29.683 | 18.403 | 27.605 | 64.625 |
| 16384 | 8 | random | 350.551 | 353.222 | 1001.192 | 335.413 | 545.269 | 1384.097 | 2062.750 |
| 16384 | 8 | sorted | 5.343 | 5.343 | 17.809 | 10.092 | 28.495 | 365.986 | 68.500 |
| 16384 | 8 | reverse | 10.092 | 10.092 | 18.700 | 24.340 | 30.870 | 411.400 | 83.000 |
| 16384 | 8 | 1pct | 370.141 | 365.986 | 127.932 | 85.783 | 238.351 | 544.081 | 684.250 |
| 16384 | 8 | organ | 58.178 | 62.334 | 26.120 | 300.387 | 70.941 | 409.026 | 160.250 |
| 16384 | 8 | saw | 436.334 | 411.993 | 132.978 | 65.895 | 187.000 | 597.212 | 821.250 |
| 16384 | 8 | dups8 | 108.935 | 114.575 | 556.548 | 48.383 | 147.226 | 890.773 | 1426.500 |
| 16384 | 8 | m3killer | 149.897 | 123.183 | 128.525 | 207.184 | 151.975 | 454.440 | 567.000 |
| 16384 | 16 | random | 509.353 | 441.082 | 1146.934 | 359.159 | 788.962 | 1751.863 | 3844.500 |
| 16384 | 16 | sorted | 9.498 | 10.685 | 15.435 | 10.685 | 103.888 | 554.470 | 71.000 |
| 16384 | 16 | reverse | 14.248 | 15.435 | 20.777 | 26.121 | 105.670 | 623.333 | 284.000 |
| 16384 | 16 | 1pct | 151.381 | 471.358 | 159.691 | 96.171 | 409.619 | 837.048 | 1464.000 |
| 16384 | 16 | organ | 26.120 | 93.797 | 37.994 | 341.942 | 151.381 | 624.520 | 366.500 |
| 16384 | 16 | saw | 156.724 | 468.390 | 170.971 | 82.517 | 394.184 | 932.625 | 1794.000 |
| 16384 | 16 | dups8 | 159.692 | 173.940 | 619.178 | 59.365 | 274.267 | 1234.793 | 3121.500 |
| 16384 | 16 | m3killer | 163.848 | 166.222 | 144.257 | 261.207 | 249.333 | 704.663 | 1278.500 |
| 16384 | 64 | random | 1088.162 | 924.314 | 1283.474 | 727.816 | 837.641 | 1696.655 | 3983.500 |
| 16384 | 64 | sorted | 13.060 | 13.060 | 20.184 | 61.740 | 117.543 | 394.185 | 72.000 |
| 16384 | 64 | reverse | 37.994 | 37.994 | 46.305 | 101.514 | 118.730 | 504.010 | 269.500 |
| 16384 | 64 | 1pct | 347.286 | 729.597 | 249.927 | 288.514 | 440.488 | 581.778 | 1477.000 |
| 16384 | 64 | organ | 97.953 | 184.031 | 67.676 | 812.708 | 171.565 | 546.159 | 359.500 |
| 16384 | 64 | saw | 352.034 | 495.698 | 290.295 | 204.216 | 403.089 | 783.026 | 1782.000 |
| 16384 | 64 | dups8 | 359.159 | 374.594 | 764.622 | 146.038 | 302.762 | 1085.194 | 3096.000 |
| 16384 | 64 | m3killer | 499.854 | 340.756 | 219.057 | 667.857 | 281.984 | 572.874 | 1306.500 |
| 262144 | 8 | random | 6346.128 | 6416.773 | 20340.854 | 6014.870 | 10495.154 | 28659.683 | 43023.000 |
| 262144 | 8 | sorted | 80.143 | 80.736 | 227.369 | 156.131 | 512.915 | 7194.455 | 1061.000 |
| 262144 | 8 | reverse | 156.131 | 155.537 | 252.302 | 353.815 | 594.838 | 8156.763 | 1277.000 |
| 262144 | 8 | 1pct | 9051.395 | 9034.772 | 2948.664 | 1924.023 | 5897.328 | 11606.469 | 16807.500 |
| 262144 | 8 | organ | 892.850 | 971.213 | 383.498 | 6305.760 | 1136.247 | 8003.007 | 2564.500 |
| 262144 | 8 | saw | 10007.173 | 9462.201 | 2645.308 | 1151.089 | 6013.684 | 12301.040 | 18526.000 |
| 262144 | 8 | dups8 | 1864.063 | 1957.267 | 9550.656 | 884.539 | 2135.363 | 16952.294 | 27957.000 |
| 262144 | 8 | m3killer | 2790.753 | 2381.727 | 2119.333 | 4457.725 | 2527.171 | 9032.398 | 11215.500 |
| 262144 | 16 | random | 9250.862 | 8343.169 | 23217.091 | 6301.604 | 14150.262 | 36317.185 | 78743.500 |
| 262144 | 16 | sorted | 113.981 | 112.200 | 227.962 | 165.629 | 1548.242 | 10997.976 | 1075.500 |
| 262144 | 16 | reverse | 205.404 | 208.371 | 319.978 | 400.714 | 1408.734 | 12813.954 | 4430.000 |
| 262144 | 16 | 1pct | 3503.727 | 11620.122 | 3737.032 | 1953.111 | 9366.030 | 18127.723 | 35399.500 |
| 262144 | 16 | organ | 394.778 | 1420.013 | 534.285 | 6639.391 | 2397.162 | 12516.535 | 5656.000 |
| 262144 | 16 | saw | 3468.108 | 10613.884 | 3730.503 | 1256.758 | 9376.121 | 19411.789 | 39470.000 |
| 262144 | 16 | dups8 | 2446.435 | 2610.877 | 10901.805 | 1002.083 | 3158.816 | 24048.203 | 60695.000 |
| 262144 | 16 | m3killer | 3154.066 | 3197.997 | 2654.807 | 4709.432 | 3851.014 | 14099.209 | 24905.500 |
| 262144 | 64 | random | 21484.226 | 19173.735 | 26537.381 | 13750.141 | 15849.291 | 37345.982 | 80722.500 |
| 262144 | 64 | sorted | 223.806 | 224.994 | 319.978 | 909.473 | 3432.489 | 7582.109 | 1101.500 |
| 262144 | 64 | reverse | 463.048 | 447.613 | 541.409 | 1522.120 | 2790.159 | 10006.579 | 4228.000 |
| 262144 | 64 | 1pct | 7934.738 | 17877.202 | 6424.490 | 6258.267 | 12256.516 | 12205.462 | 36786.000 |
| 262144 | 64 | organ | 1614.137 | 2959.349 | 1144.559 | 16127.713 | 3753.655 | 11434.309 | 5780.000 |
| 262144 | 64 | saw | 8268.369 | 11898.544 | 7189.113 | 3491.261 | 13542.958 | 17675.360 | 40371.000 |
| 262144 | 64 | dups8 | 5815.998 | 5904.452 | 15101.885 | 2454.747 | 7630.195 | 22660.841 | 60470.000 |
| 262144 | 64 | m3killer | 9655.138 | 7140.432 | 4723.087 | 12939.214 | 5181.979 | 12171.623 | 25138.000 |

## Matched follow-up: natural runs and wide records

Baseline: signed benchmark `1a53a95`, AIR `e16f96a`. Same GCC 16.2.1
build flags and CPU 14. Four ABBA blocks, eight fresh processes per
arm, eight samples of each of the 120 cases per process: **15,360
validated batches**. The [matched grid](sort_adaptive_compare.csv)
lists the median of process medians and each block's candidate/base
ratio. No HolyC or AIR header change was made; this experiment changes
the typed Aiwnios C header only.

| 262,144 elements | Before | After | Change |
| --- | ---: | ---: | ---: |
| 8B, 1% swaps | 9.064 ms | 2.504 ms | -72.4% |
| 8B, sawtooth | 9.994 ms | 2.323 ms | -76.8% |
| 8B, random | 6.553 ms | 6.542 ms | -0.2% |
| 8B, already sorted | 0.08074 ms | 0.08074 ms | flat |
| 64B, random | 22.788 ms | 14.161 ms | -37.9% |
| 64B, eight distinct keys | 6.186 ms | 5.963 ms | -3.6% |
| 64B, median-of-three pattern | 10.260 ms | 9.815 ms | -4.3% |

The targeted improvements also hold after excluding a slow first block:
8B 1%-swap ratios 0.276/0.275/0.277 and 64B random ratios
0.626/0.638/0.617. On this host the new times are below the prior
2.949 ms textbook Powersort and 15.849 ms indirect Fluxsort controls,
respectively. Those controls are from the preceding benchmark, not
new simultaneously interleaved comparison arms.

The median ratio across the entire grid was 0.998. At a 5% descriptive
band, 32 cells improved, 84 were inside the band, and four slowed.
These slower cells are not hidden: 8B random N=16 (+3.5 ns), 8B reverse
N=16 (+8.7 ns), 8B sorted N=64 (+1.7 ns), 16B sorted N=1024
(+130 ns, variable across the four blocks). None of these sizes takes
either specialized path. These sub-microsecond effects are an
observed compiled-binary tradeoff, not proof of their cause.

### Design and controls

- A sparse directional sample selects the natural-run walker on
  8-byte arrays with a small, nonzero minority of opposite-direction
  neighbors. It leaves strongly monotone and mixed data on the old
  path. Strict descending runs may reverse without reversing ties.
  In a selected merge, the left prefix at or below the first right key
  and the right suffix at or above the last left key are already in
  the correct relative order, including ties. Leave those margins in
  place; merge only the overlap with forward-left/backward-right tie
  preference. Lowering the run cutoff by itself was nearly flat.
- The indirect path is restricted to 64-byte elements with at least
  32,768 elements. Sampling each half rejects locally ordered halves
  and frequent equal neighbors; without that guard the prototype was
  about 25% slower on eight-key and median-three cases. The native
  stable partition core sorts record pointers with a full pointer
  scratch array. Cycle-leader gather marks completed slots as fixed
  points while carrying one record; it copies each record at most
  once into its destination and never reorders equal keys.
- Both paths use at most one heap allocation. The natural path keeps
  the existing stack capacity and allocation ceiling. The wide path
  uses two pointer arrays in one allocation (16N bytes on x86-64),
  not a 64N-byte payload buffer; if that allocation fails, the
  original stack-only and in-place OOM fallback takes over without a
  second attempt. Already sorted and reverse-sorted controls allocate
  nothing. With scratch, the original bounded stable partition/merge
  core and the natural Powersort run stack retain O(N log N) worst-case
  time, with an additional O(N) cycle walk. No stronger complexity
  claim is made for the existing rotation-based OOM fallback.

### Validation and reproduction

Both builds pass the full balanced grid's exact key, record-permutation,
payload and stability checks. Clang ASan+UBSan passed the whole 120-cell
candidate grid and the dedicated fixture: 8,960 exhaustive duplicate-key
two-run merge cases, 164 randomized sorts, boundary sizes, zero-allocation
monotone cases and forced-OOM paths. Z3 returned unsat for the counterexample
queries in five symbolic permutation sizes (2–6 elements) and 56 symbolic
merge shapes (both directions, through 8 elements). These are abstract
models of the gather and trimmed merge, not a proof of the C implementation,
allocator, dispatch heuristic, or arbitrary-size whole-sort correctness.

```sh
# Compile the baseline and candidate with the same dependencies/flags by
# running run.sh from their respective checkouts, as shown above.
bash tests/bench_sort/compare.sh /tmp/base/time /tmp/candidate/time /tmp/paired-sort 14
python3 tests/bench_sort/compare.py /tmp/paired-sort /tmp/sort-compare.csv
clang -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I. tests/bench_sort/sort_adaptive_test.c -o /tmp/adaptive-test
/tmp/adaptive-test
python3 tests/bench_sort/prove_sort_model.py
```

### Cross-host review (2026-12-19): wide gather is opt-in

The natural-run win reproduced on every reviewed host. The 64-byte index
gather did not. An interleaved A/B of 262,144 random 64-byte records, 96
timed samples per arm per host, gave:

| Host | Main | Candidate | Ratio |
| --- | ---: | ---: | ---: |
| Intel i9-11900H (WSL2) | 54.63 ms | 57.36 ms | 1.05 |
| Intel Xeon Skylake VM (Vultr) | 60.03 ms | 155.96 ms | 2.60 |
| same VM, gather forced off | 59.95 ms | 60.80 ms | 1.01 |

The VM regression is consistent across the four ABBA blocks of the full
grid (candidate/base 2.68, 2.93, 2.84 and 3.68). The Ryzen result above
did not reproduce on either other host. `AIWN_SORT_WIDE_GATHER` now
defaults to 0; `tests/bench_sort/sort_adaptive_test.c` defines it to keep
exercising the gather. Re-enable it only after measuring on the target
(`-DAIWN_SORT_WIDE_GATHER=1`).

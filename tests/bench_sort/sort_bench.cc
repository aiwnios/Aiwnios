#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#ifdef __linux__
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#include <string_view>
#include <type_traits>
#include <vector>

#include "c/aiwn_sort.h"
#include "vendor/air/include/air/sort.h"
#include "pdqsort.h"

extern "C" void fluxsort(void *, size_t, size_t, int (*)(const void *, const void *));
extern "C" void fluxsort_size(void *, size_t, size_t, int (*)(const void *, const void *));

#ifdef SORT_COUNT
static uint64_t comparisons;
#define TICK() (++comparisons)
#else
#define TICK() ((void)0)
#endif

template<size_t Width> struct Record {
  int64_t key;
  uint64_t id;
  std::array<uint64_t, Width / 8 - 2> data;
};
template<> struct Record<16> { int64_t key; uint64_t id; };
static_assert(sizeof(Record<16>) == 16 && sizeof(Record<64>) == 64);

int64_t key(int64_t v) { return v; }
template<size_t N> int64_t key(const Record<N> &r) { return r.key; }
template<class T> bool less_key(const T &a, const T &b) { TICK(); return key(a) < key(b); }
template<class T> int compare_cb(const void *a, const void *b) {
  TICK();
  int64_t x, y;
  std::memcpy(&x,a,sizeof(x)); std::memcpy(&y,b,sizeof(y));
  return (x > y) - (x < y);
}
template<class T> int compare_indirect(const void *a, const void *b) {
  void *l, *r;
  std::memcpy(&l,a,sizeof(l)); std::memcpy(&r,b,sizeof(r));
  return compare_cb<T>(l,r);
}
using R16 = Record<16>;
using R64 = Record<64>;
AIWN_DEFINE_SORT(aiwn8, int64_t, less_key)
AIWN_DEFINE_SORT(aiwn16, R16, less_key)
AIWN_DEFINE_SORT(aiwn64, R64, less_key)
AIR_DEFINE_SORT(air8, int64_t, less_key)
AIR_DEFINE_SORT(air16, R16, less_key)
AIR_DEFINE_SORT(air64, R64, less_key)

template<class T> void aiwn(T *a, size_t n) {
  if constexpr (sizeof(T) == 8) aiwn8(a,n);
  else if constexpr (sizeof(T) == 16) aiwn16(a,n);
  else aiwn64(a,n);
}
template<class T> void air(T *a, size_t n) {
  if constexpr (sizeof(T) == 8) air8(a,n);
  else if constexpr (sizeof(T) == 16) air16(a,n);
  else air64(a,n);
}

// Literal natural runs and boundary powers from Munro & Wild (2018).
// No minrun extension, galloping, insertion sort, or partition hybrid.
static unsigned power(size_t total, size_t lo, size_t mid, size_t end) {
  using W = unsigned __int128;
  uint64_t a = static_cast<uint64_t>((W(lo + mid) << 63) / total);
  uint64_t b = static_cast<uint64_t>((W(mid + end) << 63) / total);
  return static_cast<unsigned>(__builtin_clzll(a ^ b)) + 1;
}
template<class T> void powersort(T *a, size_t n) {
  struct Run { size_t start, end; unsigned p; };
  Run runs[64];
  size_t depth = 0;
  T *tmp = nullptr;
  auto merge = [&](Run left, Run right) {
    if (!tmp) {
      tmp = static_cast<T *>(std::malloc((n / 2) * sizeof(T)));
      if (!tmp) std::abort();
    }
    const size_t nl = left.end - left.start, nr = right.end - right.start;
    if (nl <= nr) {
      std::copy_n(a + left.start, nl, tmp);
      size_t l = 0, r = right.start, out = left.start;
      while (l < nl && r < right.end)
        a[out++] = less_key(a[r], tmp[l]) ? a[r++] : tmp[l++];
      std::copy(tmp+l, tmp+nl, a+out);
    } else {
      std::copy_n(a + right.start, nr, tmp);
      size_t l = left.end, r = nr, out = right.end;
      while (l > left.start && r)
        a[--out] = less_key(tmp[r-1], a[l-1]) ? a[--l] : tmp[--r];
      std::copy_n(tmp,r,a+left.start);
    }
    return Run{left.start, right.end, 0};
  };
  auto run = [&](size_t i) {
    size_t j = i + 1;
    if (j == n) return Run{i,j,0};
    bool down = less_key(a[j], a[i]);
    while (++j < n && less_key(a[j], a[j-1]) == down) {}
    if (down) std::reverse(a+i, a+j);
    return Run{i,j,0};
  };
  if (n<2) return;
  auto current = run(0);
  while (current.end < n) {
    auto next = run(current.end);
    unsigned p = power(n, current.start, current.end, next.end);
    while (depth && runs[depth-1].p > p) current = merge(runs[--depth], current);
    current.p = p;
    runs[depth++] = current;
    current = next;
  }
  while (depth) current = merge(runs[--depth], current);
  std::free(tmp);
}

enum Algo { AIWN, AIR, POWER, PDQ, FLUX, LIBC, NALG };
constexpr const char *names[] = {"aiwn","air","power","pdq","flux","qsort"};
constexpr const char *dists[] = {"random","sorted","reverse","1pct","organ","saw","dups8","m3killer"};
constexpr size_t sizes[] = {16,64,1024,16384,262144};

template<class T> __attribute__((noinline)) void sort(Algo a, T *p, size_t n) {
  switch (a) {
    case AIWN: aiwn(p,n); break;
    case AIR: air(p,n); break;
    case POWER: powersort(p,n); break;
    case PDQ: pdqsort_branchless(p,p+n,less_key<T>); break;
    case FLUX:
      if constexpr (sizeof(T)==8) fluxsort(p,n,sizeof(T),compare_cb<T>);
      else fluxsort_size(p,n,sizeof(T),compare_indirect<T>);
      break;
    case LIBC: std::qsort(p,n,sizeof(T),compare_cb<T>); break;
    default: std::abort();
  }
}

uint64_t mix(uint64_t x) {
  x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27; x *= 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}
template<class T> T make(int64_t k, size_t i) {
  if constexpr (std::is_same_v<T,int64_t>) return k;
  else {
    T r{k,i};
    if constexpr (sizeof(T) == 64) for (size_t j=0;j<r.data.size();j++) r.data[j]=mix(i*8+j);
    return r;
  }
}

template<class T> std::vector<T> input(size_t n, unsigned d, uint64_t seed) {
  std::vector<int64_t> keys(n);
  for (size_t i=0;i<n;i++) {
    size_t j = i/2;
    switch (d) {
      case 0: keys[i] = static_cast<int64_t>(mix(++seed)); continue;
      case 1: case 3: j=i; break;
      case 2: j=n-1-i; break;
      case 4: j=std::min(i,n-1-i); break;
      case 5: j=i%31; break;
      case 6: j=mix(++seed)%8; break;
      case 7:
        // Musser's median-of-three killer *pattern*, not an assertion that
        // this defeats every implementation/pivot sampler.
        if (i<n/2) j=(i&~size_t{1})+((i&1)?n/2:0);
        else j=2*(i-n/2)+1;
    }
    keys[i]=static_cast<int64_t>(j)-static_cast<int64_t>(n/2);
  }
  if (d==3) {
    for (size_t i=0;i<std::max<size_t>(1,n/100);i++) {
      size_t j=mix(++seed)%n, k=mix(++seed)%n;
      std::swap(keys[j],keys[k]);
    }
  }
  std::vector<T> v(n);
  for (size_t i=0;i<n;i++) v[i]=make<T>(keys[i],i);
  return v;
}

uint64_t ns() {
  timespec t;
  if (clock_gettime(CLOCK_MONOTONIC_RAW,&t)) std::abort();
  return static_cast<uint64_t>(t.tv_sec)*1'000'000'000 + t.tv_nsec;
}

template<class T> size_t verify(const T *out, const std::vector<T> &src,
                                const std::vector<int64_t> &expected, bool stable) {
  size_t inversions=0;
  std::vector<unsigned char> seen;
  if constexpr (!std::is_same_v<T,int64_t>) seen.resize(src.size());
  for (size_t i=0;i<src.size();i++) {
    if (key(out[i])!=expected[i]) std::abort();
    if constexpr (!std::is_same_v<T,int64_t>) {
      const auto id=out[i].id;
      if (id>=src.size() || seen[id]++ || std::memcmp(&src[id],&out[i],sizeof(T))) std::abort();
      if (i && out[i-1].key==out[i].key && out[i-1].id>id) ++inversions;
    }
  }
  if (stable && inversions) std::abort();
  return inversions;
}

// Same hardware events as perf stat, but gated to the sort call and run
// separately from the wall-time pass. Never use data from multiplexed groups.
struct Perf {
  std::array<int,4> fd{-1,-1,-1,-1};
  bool active=false;
  void setup() {
#ifdef __linux__
    constexpr std::array<uint64_t,4> hw={PERF_COUNT_HW_CPU_CYCLES,PERF_COUNT_HW_INSTRUCTIONS,
      PERF_COUNT_HW_BRANCH_INSTRUCTIONS,PERF_COUNT_HW_BRANCH_MISSES};
    for (size_t i=0;i<hw.size();i++) {
      perf_event_attr a{};
      a.size=sizeof(a); a.type=PERF_TYPE_HARDWARE; a.config=hw[i];
      a.disabled=(i==0); a.exclude_kernel=1; a.exclude_hv=1;
      a.read_format=PERF_FORMAT_GROUP|PERF_FORMAT_TOTAL_TIME_ENABLED|PERF_FORMAT_TOTAL_TIME_RUNNING;
      fd[i]=syscall(SYS_perf_event_open,&a,0,-1,(i?fd[0]:-1),PERF_FLAG_FD_CLOEXEC);
      if (fd[i]<0) { std::perror("perf_event_open"); std::exit(2); }
    }
    active=true;
#else
    std::fputs("hardware counters require Linux\n",stderr);
    std::exit(2);
#endif
  }
  void start() {
#ifdef __linux__
    if (!active) return;
    if (ioctl(fd[0],PERF_EVENT_IOC_RESET,PERF_IOC_FLAG_GROUP)<0 ||
        ioctl(fd[0],PERF_EVENT_IOC_ENABLE,PERF_IOC_FLAG_GROUP)<0) std::abort();
#endif
  }
  std::array<uint64_t,4> stop() {
    std::array<uint64_t,4> counts{};
#ifdef __linux__
    if (!active) return counts;
    if (ioctl(fd[0],PERF_EVENT_IOC_DISABLE,PERF_IOC_FLAG_GROUP)<0) std::abort();
    uint64_t data[7]{};
    if (read(fd[0],data,sizeof(data))!=sizeof(data) || data[0]!=4 || data[1]!=data[2]) {
      std::fputs("performance counter group unavailable or multiplexed\n",stderr);
      std::exit(2);
    }
    std::copy_n(data+3,4,counts.begin());
#endif
    return counts;
  }
};
static Perf perf;

template<class T> void cell(size_t n, unsigned d, std::string_view only) {
#ifdef SORT_COUNT
  constexpr unsigned blocks=1, halves=1;
  const size_t batch=1;
#else
  constexpr unsigned blocks=4, halves=2;
  const size_t batch = n <= 64 ? std::min<size_t>(2048, 2097152/(n*sizeof(T)))
                               : std::clamp<size_t>(262144/(n*sizeof(T)),1,256);
#endif
  std::vector<T> scratch(n*batch);
  for (unsigned block=0;block<blocks;block++) {
    auto src=input<T>(n,d,0xcbf29ce484222325ULL+block*99991);
    std::vector<int64_t> expected(n);
    std::transform(src.begin(),src.end(),expected.begin(),[](const auto &v){return key(v);});
    std::sort(expected.begin(),expected.end());
    for (unsigned half=0;half<halves;half++) {
      for (unsigned arm=0;arm<NALG;arm++) {
        auto a=static_cast<Algo>(((half ? NALG-1-arm : arm)+block+d)%NALG);
        if (!only.empty() && only!=names[a]) continue;
        for (size_t j=0;j<batch;j++) std::copy(src.begin(),src.end(),scratch.begin()+j*n);
#ifdef SORT_COUNT
        comparisons=0;
#endif
        perf.start();
        auto t=ns();
        for (size_t j=0;j<batch;j++) sort(a,scratch.data()+j*n,n);
        auto elapsed=ns()-t;
        auto hw=perf.stop();
        size_t inversions=0;
        for (size_t j=0;j<batch;j++)
          inversions+=verify(scratch.data()+j*n,src,expected,a==AIWN||a==AIR||a==POWER||a==FLUX);
#ifdef SORT_COUNT
        printf("%zu,%zu,%s,%s,%u,%u,%zu,0,%llu,%zu",n,sizeof(T),dists[d],names[a],
               block,half,batch,static_cast<unsigned long long>(comparisons),inversions);
#else
        printf("%zu,%zu,%s,%s,%u,%u,%zu,%llu,0,%zu",n,sizeof(T),dists[d],names[a],
               block,half,batch,static_cast<unsigned long long>(elapsed),inversions);
#endif
        for (auto v:hw) printf(",%llu",static_cast<unsigned long long>(v));
        putchar('\n');
      }
    }
  }
}

// Build exact input and an independent stable reference for HolyC. The guest
// replays those bytes, not a second potentially different PRNG.
template<class T> void export_cell(const char *dir,size_t n,unsigned d) {
  auto src=input<T>(n,d,0xcbf29ce484222325ULL);
  auto expected=src;
  std::stable_sort(expected.begin(),expected.end(),
                   [](const T &a,const T &b){return key(a)<key(b);});
  char path[2048];
  int rc=snprintf(path,sizeof(path),"%s/%zu-%zu-%u.bin",dir,n,sizeof(T),d);
  if (rc<0 || static_cast<size_t>(rc)>=sizeof(path)) std::abort();
  auto *f=fopen(path,"wb");
  if (!f || fwrite(src.data(),sizeof(T),n,f)!=n ||
      fwrite(expected.data(),sizeof(T),n,f)!=n || fclose(f)) std::abort();
}
void export_guest(const char *dir) {
  for (auto n:sizes) for (unsigned d=0;d<std::size(dists);d++) {
    export_cell<int64_t>(dir,n,d);
    export_cell<R16>(dir,n,d);
    export_cell<R64>(dir,n,d);
  }
}

int main(int argc, char **argv) {
  if (argc==3 && std::string_view(argv[1])=="--export-holyc") {
    export_guest(argv[2]);
    return 0;
  }
  if (argc>1 && std::string_view(argv[1])=="--pmu") { perf.setup(); --argc; ++argv; }
  std::string_view only=argc>1 ? argv[1] : "";
  size_t focus=argc>2 ? strtoull(argv[2],nullptr,10) : 0;
  std::string_view dist=argc>3 ? argv[3] : "";
  size_t width=argc>4 ? strtoull(argv[4],nullptr,10) : 0;
  puts("n,width,dist,algo,block,half,batch,ns,comparisons,adjacent_tie_reversals,cycles,instructions,branches,branch_misses");
  for (auto n:sizes) if (!focus || focus==n)
    for (unsigned d=0;d<std::size(dists);d++) if (dist.empty() || dist==dists[d]) {
      if (!width || width==8) cell<int64_t>(n,d,only);
      if (!width || width==16) cell<R16>(n,d,only);
      if (!width || width==64) cell<R64>(n,d,only);
    }
}

/* AIWN: bounded VARR capacity telemetry for the MIR C++ port.
 *
 * Every absl::InlinedVector-backed VARR reports its final length and capacity
 * on destroy.  We keep a bounded reservoir sample per element type so that a
 * full bootstrap can be measured without unbounded logs, then print a compact
 * summary with AIWN_MIR_VARR_STATS=1 (registered with atexit on first use).
 * The chosen inline-element count N is derived from these numbers.
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <cstdint>

namespace {
constexpr int kMaxTypes = 96;
constexpr int kSamples = 512;

struct TypeStats {
  const char *name = nullptr;
  uint64_t destroys = 0;
  uint64_t max_capacity = 0;
  uint32_t samples[kSamples];
  uint32_t sample_count = 0;
  uint64_t seen = 0;
};

TypeStats stats[kMaxTypes];
int n_types = 0;
bool reporting = false;
uint64_t rng_state = 0x9e3779b97f4a7c15ULL;

uint32_t next_rng () {
  rng_state ^= rng_state << 13;
  rng_state ^= rng_state >> 7;
  rng_state ^= rng_state << 17;
  return (uint32_t) (rng_state >> 32);
}

TypeStats *find (const char *name) {
  for (int i = 0; i < n_types; i++)
    if (std::strcmp (stats[i].name, name) == 0) return &stats[i];
  if (n_types >= kMaxTypes) return nullptr;
  TypeStats *s = &stats[n_types++];
  s->name = name;
  return s;
}

int cmp_u32 (const void *a, const void *b) {
  uint32_t x = *(const uint32_t *) a, y = *(const uint32_t *) b;
  return x < y ? -1 : x > y ? 1 : 0;
}

void report () {
  std::fprintf (stderr, "AIWN VARR capacity stats (median/p90/max length, max capacity):\n");
  for (int i = 0; i < n_types; i++) {
    TypeStats &s = stats[i];
    uint32_t n = s.sample_count;
    if (n == 0) continue;
    uint32_t copy[kSamples];
    std::memcpy (copy, s.samples, n * sizeof (uint32_t));
    std::qsort (copy, n, sizeof (uint32_t), cmp_u32);
    uint32_t med = copy[n / 2], p90 = copy[(n * 9) / 10];
    if (p90 < med) p90 = med;
    std::fprintf (stderr, "  %-28s destroys=%-9llu med=%-6u p90=%-6u maxcap=%llu\n", s.name,
                  (unsigned long long) s.destroys, med, p90,
                  (unsigned long long) s.max_capacity);
  }
}
} /* namespace */

extern "C" void mir_varr_record_capacity (const char *name, size_t length, size_t capacity) {
  if (!reporting) {
    const char *env = std::getenv ("AIWN_MIR_VARR_STATS");
    if (env == nullptr || *env == '\0' || std::strcmp (env, "0") == 0) return;
    reporting = true;
    std::atexit (report);
  }
  TypeStats *s = find (name);
  if (s == nullptr) return;
  s->destroys++;
  if (s->destroys == 1)
    std::fprintf (stderr, "AIWN VARR stats: capturing '%s'\n", name);
  /* AIWN: aiwnios may terminate via exit_group (atexit handlers do not run).
     Print one bounded mid-run snapshot as well as the atexit report. */
  if (s->destroys % 100000 == 0 && s->destroys <= 1000000) {
    std::fprintf (stderr, "AIWN VARR snapshot at %llu destroys of %s:\n",
                  (unsigned long long) s->destroys, name);
    for (int i = 0; i < n_types; i++) {
      TypeStats &t = stats[i];
      uint32_t n = t.sample_count;
      if (n == 0) continue;
      uint32_t *copy = new uint32_t[n];
      std::memcpy (copy, t.samples, n * sizeof (uint32_t));
      std::qsort (copy, n, sizeof (uint32_t), cmp_u32);
      std::fprintf (stderr, "  %-28s destroys=%-9llu med=%-6u max=%-6u maxcap=%llu\n", t.name,
                    (unsigned long long) t.destroys, copy[n / 2], copy[n - 1],
                    (unsigned long long) t.max_capacity);
      delete[] copy;
    }
  }
  if (capacity > s->max_capacity) s->max_capacity = capacity;
  s->seen++;
  uint32_t sample = (uint32_t) (length > 0xffffffffULL ? 0xffffffffU : length);
  if (s->sample_count < kSamples)
    s->samples[s->sample_count++] = sample;
  else {
    /* AIWN: reservoir sampling keeps a representative, bounded sample even
       though a bootstrap destroys hundreds of thousands of vectors. */
    uint64_t slot = next_rng () % s->seen;
    if (slot < kSamples) s->samples[slot] = sample;
  }
}

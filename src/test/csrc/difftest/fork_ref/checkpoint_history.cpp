/* Copyright (c) 2026 BOSC. Licensed under Mulan PSL v2. */
#ifdef CONFIG_DIFFTEST_FORK_REF
#include "checkpoint_trace.h"
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr unsigned MAX_TARGETS = 256;

bool setting(const char *name, uint64_t &value, uint64_t upper = UINT64_MAX, uint64_t lower = 1) {
  const char *s = getenv(name);
  if (!s)
    return true;
  const char *end = s + strlen(s);
  const auto parsed = std::from_chars(s, end, value);
  if (parsed.ec == std::errc{} && parsed.ptr == end && value >= lower && value <= upper)
    return true;
  fprintf(stderr, "[HISTORY_ERROR] invalid %s\n", name);
  return false;
}

struct Options {
  bool by_cycle;
  uint64_t interval, keep = 10, writers = 2, max_bases = 32, max_rounding = UINT64_MAX;

  const char *unit() const {
    return by_cycle ? "cycles" : "instructions";
  }

  uint64_t count(const CheckpointPosition &p) const {
    return by_cycle ? p.cycle : p.instr;
  }

  struct Grid {
    uint64_t first, size;
  };

  Grid grid(uint64_t end) const {
    const auto last = end / interval;
    const auto n = std::min(last, keep);
    return {(last - n + 1) * interval, n};
  }

  bool init(uint64_t fine_interval, bool use_cycles) {
    interval = fine_interval;
    by_cycle = use_cycles;
    if (!setting("FPGA_CPT_KEEP", keep, MAX_TARGETS) || !setting("FPGA_CPT_WRITERS", writers, MAX_TARGETS) ||
        !setting("FPGA_CPT_HISTORY_MAX_ROUNDING", max_rounding, UINT64_MAX, 0) ||
        !setting("FPGA_CPT_HISTORY_MAX_BASES", max_bases, 1024))
      return false;
    return true;
  }
} options;

} // namespace

#endif

/* Copyright (c) 2026 BOSC. Licensed under Mulan PSL v2. */
#ifdef CONFIG_DIFFTEST_FORK_REF
#include "checkpoint_history.h"
#include "common.h"
#include "diffstate.h"
#include "mpool.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <new>
#include <optional>
#include <sched.h>
#include <semaphore.h>
#include <string>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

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
  std::vector<uint64_t> offsets;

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

    const char *s = getenv("FPGA_CPT_HISTORY_OFFSETS");
    if (!s)
      return true;
    const char *end = s + strlen(s);
    while (true) {
      uint64_t offset;
      auto [next, error] = std::from_chars(s, end, offset);
      if (error != std::errc{} || !offset || offsets.size() == keep || (next != end && *next != ',')) {
        fprintf(stderr, "[HISTORY_ERROR] offsets must be up to %lu comma-separated positive counters\n", keep);
        return false;
      }
      offsets.push_back(offset);
      if (next == end)
        break;
      s = next + 1;
    }
    // Farthest first puts replay targets in increasing DUT order.
    std::sort(offsets.rbegin(), offsets.rend());
    return true;
  }
} options;

// FORK numbers segments in order. Retained bases precede the in-flight
// segments, so both ranges fit in one ring. Recovery discards the suffix
// before the promoted leader reuses its segment numbers.
struct Snapshot {
  std::atomic<pid_t> pid{0};
  uint64_t generation, seq;
  CheckpointPosition base, end;
  std::optional<DifftestStateHash> hash;
  sem_t ready;
  unsigned target_count, published;
  uint64_t targets[MAX_TARGETS];
};

Snapshot *slots = nullptr;
size_t slot_count;
std::deque<Snapshot *> retained;
std::string directory;
CheckpointTrace trace;
bool failed = false;

bool wait_child(pid_t pid) {
  int status;
  return TEMP_FAILURE_RETRY(waitpid(pid, &status, 0)) == pid && status == 0;
}

// Serialization patches PMEM. Only writer children may modify the
// snapshot, and the parent publishes their images after validating replay.
struct Writers {
  struct Job {
    pid_t pid;
    std::string base;
    uint64_t instr;
  };
  std::vector<Job> jobs;
  size_t reaped = 0;

  void reap() {
    auto &job = jobs[reaped++];
    if (job.pid > 0 && !wait_child(job.pid)) {
      fprintf(stderr, "[CPT_ERROR] instr=%lu pid=%d\n", job.instr, job.pid);
      job.pid = 0;
    }
  }

  void save(RefProxy *proxy, uint64_t target, const CheckpointPosition &p) {
    const auto base = directory + "/history-cycle" + std::to_string(p.cycle) + "-instr" + std::to_string(p.instr) +
                      "-window" + std::to_string(p.window);
    fprintf(stderr, "[HISTORY_TARGET] requested=%lu unit=%s cycle=%lu instr=%lu ref_instr=%lu window=%lu base=%s\n",
            target, options.unit(), p.cycle, p.instr, proxy->ref_get_instr_count(), p.window, base.c_str());
    if (jobs.size() - reaped == options.writers)
      reap();
    const pid_t parent = getpid();
    const pid_t pid = fork();
    if (pid == 0) {
      if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent)
        _exit(1);
      proxy->ref_trigger_checkpoint((base + ".partial").c_str());
      _exit(0);
    }
    if (pid < 0)
      perror("Checkpoint fork");
    jobs.push_back({pid, base, p.instr});
  }

  bool finish(bool publish, unsigned &published) {
    while (reaped < jobs.size())
      reap();
    for (const auto &job: jobs) {
      const auto partial = job.base + ".partial_memory_.zstd";
      if (publish && job.pid > 0) {
        const auto final = job.base + ".zstd";
        if (!rename(partial.c_str(), final.c_str())) {
          ++published;
          fprintf(stderr, "[CPT_PUBLISH] instr=%lu pid=%d path=%s\n", job.instr, job.pid, final.c_str());
          continue;
        }
        perror("Publish checkpoint");
      }
      unlink(partial.c_str());
    }
    return publish && published == jobs.size();
  }
};

bool replay(const Snapshot &h, RefProxy *proxy, Writers &output) {
  DiffState state(0);
  RefDriveExecutor executor(proxy, &state);
  auto p = h.base;
  uint64_t selected_window = p.window;
  for (unsigned i = 0; i < h.target_count; ++i) {
    const auto target = h.targets[i];
    while (options.count(p) < target) {
      if (p.window == h.end.window || !trace.replay(executor, p))
        return false;
    }
    const auto actual = options.count(p);
    const auto rounding = actual - target;
    fprintf(stderr, "[HISTORY_PRECISION] requested=%lu actual=%lu rounding=%lu unit=%s window=%lu\n", target, actual,
            rounding, options.unit(), p.window);
    if (rounding > options.max_rounding) {
      fprintf(stderr, "[HISTORY_SKIP_IMPRECISE] requested=%lu actual=%lu rounding=%lu limit=%lu unit=%s window=%lu\n",
              target, actual, rounding, options.max_rounding, options.unit(), p.window);
      continue;
    }
    if (selected_window == p.window) {
      fprintf(stderr, "[HISTORY_TARGET_ALIAS] requested=%lu cycle=%lu instr=%lu window=%lu\n", target, p.cycle, p.instr,
              p.window);
      continue;
    }
    selected_window = p.window;
    if (!executor.flush())
      return false;
    proxy->sync();
    if (proxy->state.csr.privilegeMode == 3) {
      fprintf(stderr, "[HISTORY_SKIP_M] requested=%lu cycle=%lu instr=%lu window=%lu\n", target, p.cycle, p.instr,
              p.window);
      continue;
    }
    output.save(proxy, target, p);
  }
  // A failed checker may already have executed the failing window.
  if (!h.hash)
    return true;
  while (p.window < h.end.window) {
    if (!trace.replay(executor, p))
      return false;
  }
  DifftestStateHash actual;
  if (executor.flush() && proxy->state_hash(actual) && actual == *h.hash)
    return true;
  fprintf(stderr, "[HISTORY_ERROR] replay differs at window=%lu\n", p.window);
  return false;
}

[[noreturn]] void hold(Snapshot &h, RefProxy *proxy) {
  // Release inherited device mappings and file descriptors while idle.
  g_packet_pool->cleanup();
  g_packet_pool = nullptr;
  for (int sig: {SIGABRT, SIGSEGV, SIGBUS})
    signal(sig, SIG_DFL);
  closefrom(0);
  if (TEMP_FAILURE_RETRY(sem_wait(&h.ready)))
    _exit(1);
  if (!h.target_count)
    _exit(0);

  const auto log = directory + "/g" + std::to_string(h.generation) + "-s" + std::to_string(h.seq) + ".worker.log";
  if (open("/dev/null", O_RDONLY) != STDIN_FILENO ||
      open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600) != STDOUT_FILENO || dup2(STDOUT_FILENO, STDERR_FILENO) < 0)
    _exit(1);
  Writers output;
  const bool valid = replay(h, proxy, output);
  const bool ok = output.finish(valid, h.published);
  fflush(nullptr);
  _exit(ok ? 0 : 1);
}

std::vector<uint64_t> select_targets() {
  std::vector<uint64_t> targets;
  const auto start = options.count(retained.front()->base);
  const auto end = options.count(retained.back()->end);
  if (!options.offsets.empty()) {
    for (auto offset: options.offsets) {
      if (offset >= end - start) {
        fprintf(stderr, "[HISTORY_UNAVAILABLE] offset=%lu trusted_end=%lu\n", offset, end);
        failed = true;
        continue;
      }
      targets.push_back(end - offset);
      fprintf(stderr, "[HISTORY_OFFSET] offset=%lu trusted_end=%lu requested=%lu\n", offset, end, end - offset);
    }
    return targets;
  }

  const auto grid = options.grid(end);
  for (uint64_t i = 0; i < grid.size; ++i) {
    const auto target = grid.first + i * options.interval;
    if (target > start)
      targets.push_back(target);
  }
  return targets;
}

// Wake each holder once. An empty request just releases the COW state.
void release(Snapshot &h, unsigned targets = 0) {
  const pid_t pid = h.pid.exchange(0);
  if (!pid)
    return;
  h.target_count = targets;
  sem_post(&h.ready);
  if (!wait_child(pid)) {
    fprintf(stderr, "[HISTORY_ERROR] holder failed segment=%lu pid=%d\n", h.seq, pid);
    failed = true;
  }
}
} // namespace

bool checkpoint_history_enabled() {
  return slots != nullptr;
}

bool checkpoint_history_init(RefProxy *proxy, uint64_t fine_interval, bool use_cycles) {
  if (!proxy->ref_trigger_checkpoint) {
    fprintf(stderr, "[HISTORY_ERROR] REF lacks difftest_trigger_checkpoint\n");
    return false;
  }
  if (!options.init(fine_interval, use_cycles))
    return false;

  directory = create_noop_filename("-history-XXXXXX");
  const auto parent = directory.substr(0, directory.rfind('/'));
  if ((mkdir(parent.c_str(), 0755) && errno != EEXIST) || !mkdtemp(directory.data()))
    return false;
  slot_count = MemoryIdxPool::MAX_READERS + options.max_bases + 1;
  void *mem = mmap(nullptr, slot_count * sizeof(Snapshot), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (mem == MAP_FAILED)
    return false;
  slots = static_cast<Snapshot *>(mem);
  for (size_t i = 0; i < slot_count; ++i) {
    new (&slots[i]) Snapshot();
    if (sem_init(&slots[i].ready, 1, 0))
      return false;
  }
  fprintf(stderr, "[HISTORY_INIT] fine_interval=%lu unit=%s directory=%s\n", options.interval, options.unit(),
          directory.c_str());
  return true;
}

bool checkpoint_history_begin(RefProxy *proxy, uint64_t generation, uint64_t seq, CheckpointPosition base) {
  if (!slots)
    return true;
  if (!trace.open())
    return false;
  auto &h = slots[seq % slot_count];
  h.generation = generation;
  h.seq = seq;
  h.base = h.end = base;
  h.hash.reset();
  h.published = 0;
  // The kernel publishes the PID even if the checker dies during clone.
  const pid_t supervisor = getppid();
  fflush(nullptr);
  const pid_t pid = syscall(SYS_clone, CLONE_PARENT | CLONE_PARENT_SETTID | SIGCHLD, nullptr, &h.pid, nullptr, 0);
  if (pid == 0) {
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != supervisor)
      _exit(1);
    hold(h, proxy);
  }
  return pid > 0;
}

bool checkpoint_history_record(const DiffTestState &dut) {
  return !slots || trace.record(dut);
}

void checkpoint_history_seal(uint64_t seq, CheckpointPosition end) {
  if (!slots)
    return;
  slots[seq % slot_count].end = end;
  trace.close();
}

bool checkpoint_history_accept(uint64_t seq, const DifftestStateHash *hash) {
  if (!slots)
    return true;
  auto &h = slots[seq % slot_count];
  if (h.end.window == h.base.window) {
    release(h);
    return !failed;
  }
  if (hash)
    h.hash = *hash;
  retained.push_back(&h);
  fprintf(stderr, "[HISTORY_ACCEPT] generation=%lu segment=%lu base_cycle=%lu end_cycle=%lu end_window=%lu\n",
          h.generation, seq, h.base.cycle, h.end.cycle, h.end.window);

  // A segment covers (base, end]. Keep the one ending exactly on the oldest target.
  const auto end = options.count(h.end);
  const auto first = options.offsets.empty() ? options.grid(end).first : end - std::min(end, options.offsets.front());
  while (!retained.empty() && options.count(retained.front()->end) < first) {
    release(*retained.front());
    retained.pop_front();
  }
  if (retained.size() > options.max_bases) {
    fprintf(stderr, "[HISTORY_PRESSURE] first_target=%lu retained=%zu max_bases=%lu\n", first, retained.size(),
            options.max_bases);
    return false;
  }
  return !failed;
}

void checkpoint_history_discard(uint64_t seq) {
  if (slots)
    release(slots[seq % slot_count]);
}

bool checkpoint_history_poll() {
  for (size_t i = 0; i < slot_count; ++i) {
    const pid_t pid = slots[i].pid;
    if (pid > 0 && TEMP_FAILURE_RETRY(waitpid(pid, nullptr, WNOHANG)) != 0) {
      fprintf(stderr, "[HISTORY_ERROR] holder exited segment=%lu pid=%d\n", slots[i].seq, pid);
      slots[i].pid = 0;
      failed = true;
    }
  }
  return !failed;
}

bool checkpoint_history_finish(bool export_requested) {
  if (!slots)
    return true;
  if (export_requested && signal_num) {
    fprintf(stderr, "[HISTORY_CANCELLED] signal=%d export=0\n", signal_num);
    export_requested = false;
  }
  size_t selected = 0, published = 0;
  if (export_requested && !retained.empty()) {
    const auto targets = select_targets();
    selected = targets.size();
    fprintf(stderr, "[HISTORY_AUTOMATIC] selected=%zu trusted_end=%lu\n", selected,
            options.count(retained.back()->end));
    auto target = targets.begin();
    for (auto *h: retained) {
      unsigned n = 0;
      while (target != targets.end() && *target <= options.count(h->end))
        h->targets[n++] = *target++;
      release(*h, n);
      published += h->published;
    }
  }
  for (size_t i = 0; i < slot_count; ++i) {
    release(slots[i]);
    sem_destroy(&slots[i].ready);
  }
  fprintf(stderr, "[HISTORY_FINISH] export=%d accepted_bases=%zu success=%d selected=%zu published=%zu directory=%s\n",
          export_requested, retained.size(), !failed, selected, published, directory.c_str());
  retained.clear();
  munmap(slots, slot_count * sizeof(Snapshot));
  slots = nullptr;
  slot_count = 0;
  return !failed;
}

#endif

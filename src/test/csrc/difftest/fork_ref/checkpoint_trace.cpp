/* Copyright (c) 2026 BOSC. Licensed under Mulan PSL v2. */
#ifdef CONFIG_DIFFTEST_FORK_REF
#include "checkpoint_trace.h"
#include <new>
#include <sys/mman.h>

bool CheckpointTrace::open() {
  offset = 0;
  data = static_cast<char *>(mmap(nullptr, CAPACITY, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
  return data != MAP_FAILED;
}

void CheckpointTrace::close() {
  munmap(data, CAPACITY);
}

// Ordinary windows need only an execution count. Keep the full RefDrive
// input for sync events and skipped instructions, including their writeback.
struct Window {
  uint64_t cycle, instr;
  uint32_t commits;
  bool has_event;
};

bool CheckpointTrace::record(const DiffTestState &dut) {
  Window w{dut.trap.cycleCnt, dut.trap.instrCnt, 0, dut.event.valid || dut.trap.hasTrap};
#ifdef CONFIG_DIFFTEST_LRSCEVENT
  w.has_event |= dut.lrsc.valid;
#endif
#ifdef CONFIG_DIFFTEST_NONREGINTERRUPTPENDINGEVENT
  w.has_event |= dut.non_reg_interrupt_pending.valid;
#endif
#ifdef CONFIG_DIFFTEST_MHPMEVENTOVERFLOWEVENT
  w.has_event |= dut.mhpmevent_overflow.valid;
#endif
#ifdef CONFIG_DIFFTEST_CRITICALERROREVENT
  w.has_event |= dut.critical_error.valid;
#endif
#ifdef CONFIG_DIFFTEST_SYNCAIAEVENT
  w.has_event |= dut.sync_aia.valid;
#endif
#ifdef CONFIG_DIFFTEST_SYNCCUSTOMMFLUSHPWREVENT
  w.has_event |= dut.sync_custom_mflushpwr.valid;
#endif
  for (const auto &c: dut.commit) {
    if (c.valid) {
      w.commits += 1 + c.nFused;
      w.has_event |= c.skip;
    }
  }
  if (sizeof(w) + (w.has_event ? sizeof(RefDriveState) : 0) > CAPACITY - offset) {
    fprintf(stderr, "[HISTORY_ERROR] segment exceeds %zu bytes\n", CAPACITY);
    return false;
  }
  new (data + offset) Window(w);
  offset += sizeof(w);
  if (w.has_event) {
    new (data + offset) RefDriveState(dut);
    offset += sizeof(RefDriveState);
  }
  return true;
}

bool CheckpointTrace::replay(RefDriveExecutor &executor, CheckpointPosition &position) {
  const auto &w = *reinterpret_cast<const Window *>(data + offset);
  offset += sizeof(w);
  position = {position.window + 1, w.cycle, w.instr};
  if (!w.has_event)
    return executor.execute(w.commits);
  const auto result = executor.run(*reinterpret_cast<const RefDriveState *>(data + offset));
  offset += sizeof(RefDriveState);
  return result.status == RefDriveExecutor::OK || result.status == RefDriveExecutor::CRITICAL_MATCH;
}
#endif

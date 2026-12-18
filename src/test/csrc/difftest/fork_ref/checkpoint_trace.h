/* Copyright (c) 2026 BOSC. Licensed under Mulan PSL v2. */
#ifndef DIFFTEST_CHECKPOINT_TRACE_H
#define DIFFTEST_CHECKPOINT_TRACE_H

#include "ref_drive.h"

struct CheckpointPosition {
  uint64_t window, cycle, instr;
};

// The checker and its COW child have independent cursors into the same
// mapping. The child reads only the prefix accepted by the supervisor.
class CheckpointTrace {
public:
  bool open();
  void close();
  bool record(const DiffTestState &dut);
  bool replay(RefDriveExecutor &executor, CheckpointPosition &position);

private:
  char *data = nullptr;
  static constexpr size_t CAPACITY = 256ULL << 20;
  size_t offset = 0;
};

#endif

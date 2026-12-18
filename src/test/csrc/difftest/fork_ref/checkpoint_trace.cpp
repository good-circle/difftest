/* Copyright (c) 2026 BOSC. Licensed under Mulan PSL v2. */
#ifdef CONFIG_DIFFTEST_FORK_REF
#include "checkpoint_trace.h"
#include <sys/mman.h>

bool CheckpointTrace::open() {
  offset = 0;
  data = static_cast<char *>(mmap(nullptr, CAPACITY, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
  return data != MAP_FAILED;
}

void CheckpointTrace::close() {
  munmap(data, CAPACITY);
}
#endif

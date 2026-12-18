/* Copyright (c) 2026 BOSC. Licensed under Mulan PSL v2. */
#ifndef DIFFTEST_CHECKPOINT_HISTORY_H
#define DIFFTEST_CHECKPOINT_HISTORY_H

#include "checkpoint_trace.h"

bool checkpoint_history_init(RefProxy *proxy, uint64_t interval, bool by_cycle);
bool checkpoint_history_enabled();
bool checkpoint_history_begin(RefProxy *proxy, uint64_t generation, uint64_t seq, CheckpointPosition base);
bool checkpoint_history_record(const DiffTestState &dut);
void checkpoint_history_seal(uint64_t seq, CheckpointPosition end);
bool checkpoint_history_accept(uint64_t seq, const DifftestStateHash *hash = nullptr);
void checkpoint_history_discard(uint64_t seq);
bool checkpoint_history_poll();
bool checkpoint_history_finish(bool export_requested);

#endif

/* Copyright (c) 2026 BOSC. Licensed under Mulan PSL v2. */
#ifndef DIFFTEST_CHECKPOINT_HISTORY_H
#define DIFFTEST_CHECKPOINT_HISTORY_H

#include "checkpoint_trace.h"

bool checkpoint_history_init(RefProxy *proxy, uint64_t interval, bool by_cycle);
bool checkpoint_history_enabled();
bool checkpoint_history_accept(uint64_t seq);
void checkpoint_history_discard(uint64_t seq);
bool checkpoint_history_poll();

#endif

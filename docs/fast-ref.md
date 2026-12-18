# FAST reference and fork checking

Fork checking accelerates differential testing by running a FAST REF ahead of multiple SLOW checkers that verify separate execution segments in parallel. Linux copy-on-write (COW) snapshots preserve each segment's starting REF state without eagerly copying its memory; pages are copied only when written. XDMA packets remain shared between processes. Segment results become trusted in execution order, so a segment is accepted only after all preceding segments pass.

- **Receiver / supervisor:** Receives XDMA packets into the shared pool, manages REF processes and accepts segment results in order. Final Good Trap requires the trusted segments to cover the entire run.
- **FAST leader:** Advances NEMU in batches using DUT commits and synchronization events, without full register comparison. It periodically forks a SLOW checker and records endpoint state/store hashes and execution position for comparison. FAST-only can report DUT Good Trap, but does not establish checked equivalence.
- **SLOW checkers:** Each replays one segment from its snapshot and runs the existing DUT checks. Passing DUT checks and matching endpoint hashes and execution position allow the segment to become trusted. If DUT checks pass but the endpoint differs from FAST, the supervisor waits until the starting prefix is trusted, stops the old FAST leader, discards later segments and promotes this SLOW process to FAST at its verified endpoint. A DUT mismatch from a trusted starting state terminates execution with diagnostics.

Fork currently supports one core over XDMA, including multiple DMA channels. Profiles with checker queues that require history migration are rejected. Shared packets remain available until their readers finish; a full pool applies backpressure.

## Build options

Generate normal FPGA headers first and rebuild when changing build flags. NEMU requires `CONFIG_FAST_REF`; fork also requires enabled store hashing.

| Option | Purpose |
|---|---|
| `FPGA=1` | Build for FPGA execution. |
| `DIFFTEST_FAST_REF=1` | Enable runtime selection of SLOW or FAST. |
| `DIFFTEST_FORK_REF=1` | Enable fork checking; requires `DIFFTEST_FAST_REF=1` and `USE_THREAD_MEMPOOL=1`. |
| `USE_THREAD_MEMPOOL=1` | Enable the XDMA receive pool. |
| `DIFFTEST_PERFCNT=1` | Print performance statistics. |

## Runtime options

| Argument | Default | Purpose |
|---|---|---|
| `--ref-mode slow\|fast\|fork` | `fork` when compiled with FORK_REF, otherwise `slow` | Select REF execution mode. |
| `--ref-fork-interval SECONDS` | `1` | Fork interval; `0` checks the entire run as one segment. Independent of LightSSS `--fork-interval`. |
| `--packet-pool-log2 N` | `22` | Allocate `2^N` shared packet slots for fork mode; 3 GiB with 768-byte packets. |

```bash
make fpga-build FPGA=1 DIFFTEST_FAST_REF=1 DIFFTEST_FORK_REF=1 USE_THREAD_MEMPOOL=1
./build/fpga-host --ref-mode fork --ref-fork-interval 1 --packet-pool-log2 22 <normal arguments>
```

`FAST PerfCnt` reports speculative FAST completion before the SLOW drain. On success, `SLOW PerfCnt` uses the last trusted segment's instruction/cycle counts and the global runtime, including the drain. These reports show execution counts, IPC, runtime and speed. On a DUT mismatch, the failing SLOW waits for its predecessors to pass, then prints its own report and commit history before execution stops; failures from discarded snapshots are not reported as authoritative.

`--ila-size N` (default `0`, disabled) limits DUT cycles ahead of the SLOW-checked base, which Host advances after successful checking.

Instruction-budget endpoints drain the verified prefix while remaining `EXCEED` (host exit 1); they are not GoodTrap or workload completion.

## FPGA checkpoints with FORK REF

Use a single-core XDMA host and NEMU FastREF with single-file zstd checkpoints.
The FAST leader forks a SLOW checker every `--ref-fork-interval` seconds.
Each checker retains its initial state using copy-on-write and records REF inputs
in shared memory. Each segment can record up to 256 MiB. Shorten the fork
interval if a segment exceeds this limit.

Use one interval option to enable checkpoints. This example selects up to ten
points on a grid of 2M retired DUT instructions. For DUT cycles, use
`--take-cpt-cycle-interval` instead. Only `--ref-fork-interval` sets fork timing.

```bash
./build/fpga-host -i "$IMAGE" --diff="$REF" --ram-size=8GB --packet-pool-log2=20 \
  --ref-mode=fork --ref-fork-interval=1 --take-cpt-interval=2M
```

For relative positions, set this variable before starting the host.

```bash
export FPGA_CPT_HISTORY_OFFSETS=1000,2000,5000,10000,20000,50000,100000,200000,500000,1000000
```

Offsets count back from the last window verified by SLOW in the selected
unit. With offsets, the host retains history through the farthest target
(1M above). Without offsets, the host retains segments from the earliest of
the last `FPGA_CPT_KEEP` grid points (default 10). For a 2M grid ending at
25M, these points run from 6M to 24M. A target at a segment end uses that segment.
`FPGA_CPT_HISTORY_MAX_BASES` limits retained segments (default 32).
`FPGA_CPT_WRITERS` limits concurrent writers per segment (default 2).

Set `FPGA_CPT_SHARED_BASELINE=1` to share the read-only FPGA startup image across forks.

Mismatch and instruction budget stops export the verified prefix. If FAST stops
early, SLOW finishes checking published windows and the run still fails.
Good Trap, SIGINT and SIGTERM release history without starting export.

Each selected process uses `RefDriveExecutor` to replay its segment once. Writers
save the first window reaching each target. Complete segments must match SLOW
state and store hashes before publication. A failed segment has no endpoint hash
and contributes only windows checked before the failure.

Find images and worker logs under the directory printed by `[HISTORY_INIT]`.
Logs show actual positions, aliases, skipped M-mode windows and rounding beyond
`FPGA_CPT_HISTORY_MAX_ROUNDING`. Missing offsets mark the export incomplete.
`[HISTORY_FINISH]` reports selected targets and published files. A successful
replay can publish zero files if all selected windows are skipped.

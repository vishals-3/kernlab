# kernlab

[![CI](https://github.com/vishals-3/kernlab/actions/workflows/ci.yml/badge.svg)](https://github.com/vishals-3/kernlab/actions/workflows/ci.yml)

Operating-system internals built from scratch in C++17, header-only, no
dependencies: a multi-core CPU scheduler, a virtual-memory system, and a
buddy physical-frame allocator — with the failure modes and tradeoffs
measured, not hand-waved. See [ARCHITECTURE.md](ARCHITECTURE.md).

I built this to work through the OS mechanisms behind the systems roles
I apply to: why CFS tracks vruntime, what copy-on-write actually shares,
how much a TLB buys you, and where buddy allocation fragments.

## What's inside

**Scheduler** (`include/kernlab/scheduler.hpp`)
- Per-CPU runqueues with work stealing, affinity masks, I/O blocking and
  wakeup, context-switch cost, arrival/wakeup preemption
- Policies: CFS (weighted vruntime, min-vruntime placement for new
  tasks, granularity threshold), MLFQ (demotion, I/O-bound promotion,
  periodic priority boost against starvation), EDF, Round Robin
- Metrics: turnaround, response time, utilization, switches, migrations,
  deadline misses, Jain fairness

**Virtual memory** (`include/kernlab/vm.hpp`)
- 4-level radix page table (9 bits/level, 4 KiB pages), sparse nodes
- Set-associative TLB with ASIDs and LRU eviction; invalidation on
  unmap, eviction, and COW transitions
- Demand paging from swap, Clock (second-chance) / LRU / FIFO
  replacement, dirty-page writeback accounting
- Copy-on-write `fork()`: shared frames are refcounted and pinned for
  replacement; first write copies, last writer reuses in place
- Protection faults (write to read-only) and segfaults (unmapped)

**Buddy allocator** (`include/kernlab/buddy.hpp`)
- Split/coalesce over power-of-two frame blocks, double-free rejection,
  external-fragmentation measurement

## Build, test, benchmark

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/kernlab_demo
./build/kernlab_bench
```

## Measured results

Scheduler, 64 mixed batch/interactive tasks on 4 CPUs (seeded workload):

| policy | makespan | avg turnaround | avg response | util | switches |
|---|---|---|---|---|---|
| CFS | 2681 | 1830.6 | 28.2 | 0.87 | 1385 |
| MLFQ | 2794 | 1836.2 | **15.1** | 0.83 | 1854 |
| EDF | **2578** | **1547.1** | 941.9 | **0.90** | **350** |
| RR | 2932 | 2126.8 | 31.2 | 0.79 | 2408 |

MLFQ halves interactive response time vs CFS at the cost of more
switches; EDF (no deadlines set here, so it degenerates toward
run-to-completion) shows how much preemption itself costs. That
response/throughput tradeoff is the point of the simulator.

Virtual memory, 200k accesses, 80/20 locality, 32 frames for 128 pages:

| replacement | fault rate | writebacks | TLB hit |
|---|---|---|---|
| Clock | 32.2% | 35,133 | 67.8% |
| LRU | **28.6%** | **29,869** | **71.3%** |
| FIFO | 38.0% | 43,506 | 61.9% |

Clock gets most of LRU's benefit with one referenced bit per frame —
which is why real kernels approximate LRU instead of tracking it exactly.

Buddy allocator under random alloc/free: external fragmentation reached
0.846 with the arena 95% full (largest free block: 8 of 52 free frames),
and returned to exactly 0 after freeing everything — coalescing fully
reassembles the arena, but only once neighbors are also free.

## Limitations

Tick-based discrete-event simulation, not a real kernel: no interrupts,
no SMP cache-coherence modeling, page contents aren't stored (frames are
tracked, bytes aren't), and swap is accounting, not I/O. Scheduler
fairness is measured over completed CPU share, so it only discriminates
on equal-burst workloads.

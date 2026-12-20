# kernlab architecture

## Scheduler

Discrete-event tick loop. Each CPU owns a runqueue; tasks are placed on
the least-loaded affinity-compatible CPU at arrival/wakeup, and an idle
CPU steals from the busiest queue (affinity-checked). Dispatch costs one
tick (the context switch), which is what makes switch counts visible in
utilization.

Policy selection is per-queue: CFS picks min vruntime (vruntime advances
at `1/weight` per tick; new tasks start at the current minimum so a
flood of arrivals can't monopolize; preemption only past a granularity
threshold, mirroring Linux's `sched_min_granularity`). MLFQ demotes on
quantum expiry, promotes I/O-bound tasks on block, and boosts everyone
to the top queue every 100 ticks so batch work can't starve. EDF picks
earliest absolute deadline. Arrival/wakeup preemption applies to
MLFQ/EDF/CFS when a waiter clearly outranks the runner.

Tradeoff made explicit: smaller quanta/granularity improve response and
fairness but burn utilization on switches — the bench table quantifies
it instead of asserting a winner.

## Virtual memory

Address translation: TLB first (16 sets × 4 ways, ASID-tagged, LRU
within set), then a 4-level radix walk (9/9/9/9 bits + 12-bit offset).
Page-table nodes are allocated sparsely, so a process mapping one page
at a high address pays for 4 nodes, not a flat array.

Fault path: unmapped → segfault; write to read-only → protection fault;
write to a COW page → copy if refcount > 1, reuse in place if == 1;
not-present mapped page → demand-page from swap into a frame chosen by
the replacement policy. Eviction writes back dirty pages (counted),
marks the owner's PTE not-present, and invalidates its TLB entry.
COW-shared frames (refcount > 1) are pinned for replacement — evicting
one would need to update every sharer's PTE, which real kernels handle
via reverse mapping; pinning is the documented simplification here.

`fork()` copies the page table, refcounts present frames, and marks
writable pages COW in both parent and child, invalidating parent TLB
entries so the next write faults instead of silently writing shared
memory. That invalidation is the subtle part: without it, COW is a
data-corruption bug, and there is a test for exactly that path.

## Buddy allocator

Free lists per order; allocation splits the smallest sufficient block,
freeing coalesces with the buddy at `addr ^ size` recursively.
External fragmentation is `1 - largest_free / total_free`. The bench
shows the classic buddy pathology: plenty of free frames, none of them
contiguous enough for a large request.

## What this is not

No real page contents, no disk, no interrupts, no coherence traffic.
The goal is correct mechanisms and measurable policy tradeoffs, in the
spirit of xv6/OSTEP but as a user-space laboratory that runs anywhere.

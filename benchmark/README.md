# Fanout, shared allocation and cross-process reuse

[All observations](results.csv) · [Runner](run.py) · [Cxlalloc vs Nested Slot Boxes](cxlalloc-vs-nestedslotboxmalloc.md) · [Dependency build](prepare.sh) · [Experimental design](../doc/overleaf/sections/06-implementation.tex) · [Evaluation](../doc/overleaf/sections/07-evaluation.tex)

The refresh uses allocator revision `05a7091` and blockmalloc 0.2.2. The local rerun covers fresh allocation and reuse, staged and concurrent handoff, fanout and path trials, decoder replays and placement. We reuse the captured decoder events. The `fixed-slab-handoff` and `shared-region-pressure` sections and server tables retain the earlier builds. Use `git show 05a7091:benchmark/results.csv` for the preceding archive.

## Choosing an allocator for a size distribution

Two distributions matter. The allocation trace counts a temporary tensor every time it appears. A snapshot counts each live tensor once, so a persistent cache can dominate occupancy even if most calls request small buffers. The next owner and the order of releases can change the outcome for the same histogram.

The [allocator selection guide](../README.md#choosing-an-allocator) groups designs by who can reuse free space. The [handoff test](cxlalloc-vs-nestedslotboxmalloc.md#how-many-threads-hold-partially-filled-slabs) varies the number of producers at a fixed size. The experiment below holds live demand constant and varies the size distribution.

### Placement in new runs

The default policy uses [grouped bin packing](../README.md#choose-a-placement-policy) without looking ahead at request sizes. The historical tables and the H024 workload at `915249b` used earlier search rules. Cluster reports identify the allocator header by its SHA-256 digest.

We replayed 40 configurations on a Core i9-9900KF with 8 GiB usable Body and 659,456 bytes of Head. The controls used the same padded records as the new implementation. Recent shares one offset across sizes and updates it on both allocation and release. Spread advances one box on allocation. Grouped bin packing uses one offset per power-of-two range of slot counts and rewinds on release.

**Complete histories, ordered by total completed ↓.** Each configuration has 18 paired runs. The 20 application-derived configurations vary shapes, occupancy, fanout or process count. The 16 controls vary object lifetime, order and release fraction. Four further cases request 7.625 or 7.75 GiB.

| Search | Original traces / 360 | Controlled / 288 | High pressure / 72 | Total / 720 ↓ |
|---|---:|---:|---:|---:|
| Grouped bin packing | 360 | 286 | 49 | 695 |
| Recent | 341 | 208 | 0 | 549 |
| Spread | 175 | 211 | 0 | 386 |

Across the 28 configurations where grouped and recent completed every trial, the median of the per-configuration median throughput ratios was 0.939. The higher completion rate came at a throughput cost. In the 7.75 GiB mixed case even grouped search completed only 1/18. See the [protocol](../doc/overleaf/sections/06-implementation.tex) and [results](../doc/overleaf/sections/07-evaluation.tex).

On a Linux cluster worker with cgroup v1, use `python3 run.py tensorplacement A` from `benchmark/cluster`. The stage schedules 2,160 timing histories and 120 separate checks. The three configurations use the same Head budget and record stride. Join `runs.csv` and `tensorbudget.csv` by trial. Pair policies within the same pattern, stream count, fanout, worker count and block, checking `trace_digest`. A complete trial has `failed_request` equal to zero. Divide `released` by `wall_nanoseconds` in seconds. Compare rates only for configurations where both policies complete all 18 timed blocks. Our local run executed this matrix directly on Ubuntu without the cluster controller.

Use `python3 run.py tensorplacementfactors A` to separate grouping from the release rule on the same 40 configurations. Each access record uses one start (`recent`, `singleminimum`) or one per slot-count group (`groupedlatest`, `grouped`). Allocation updates the selected start. Release sets every active start in that record to the freed offset (`recent`, `groupedlatest`) or the smaller of its old value and that offset (`singleminimum`, `grouped`). The allocator layout and synchronization stay fixed.

Blocks 1601–1620 each run all four policies for timing and again for payload checks. Each policy occupies each position five times per configuration and mode. Compare completion on the 800 matched timing inputs per policy, counting gains and losses separately. For each contrast, keep only configurations with all 20 timing and payload pairs complete on both sides for throughput. Take the median of same-block wall-clock throughput ratios within each configuration, then the median across configurations. Analyze hosts separately.

From the repository root, run `python3 -B benchmark/dynamic-tensor/run.py capacity-margin` with the sibling blockmalloc checkout and a C compiler. One caller replays mixed and unsplit inputs in file order for both minimum policies, seven stream counts and blocks 1601–1620. The seed column identifies the block. The 659,456-byte Head describes an 8 GiB usable range in a 32 GiB root. The upper 24 GiB are reserved. Each usable box has 256 slots of 512 KiB. This experiment records placements without timing or payload access.

For each stream fill, Unsplit draws two integers from 1 through 7 and discards both, then draws u from 1 through 57. The first six requests each use one 512 KiB slot. The last two use u and 58−u slots. Mixed and Unsplit replace every odd stream and the even streams 2j with j + refill number even. Block 1601 at 248 Unsplit streams begins with 1,984 requests. Its full trace SHA-256 is 2c04bc1b7374e6c99a4a39024a1c618415b4c425a3ef5d811ad8939bcdf7f062.

Each row identifies one history. Blank phase means completion. Phase 0 is the initial fill and phase 2k is refill k. For a rejected batch, `prefix` is the first count of successful placements with a negative margin, `lead` counts further successes, and `reserve` and `demand` are the two sums at the smallest witnessing threshold. The space-separated `losses` list gives one-based placement numbers, repeated once per unit lost. Add the losses through `prefix` to `reserve - demand` to recover the initial margin. Subtract all losses in order for the curve. `excess_slots` is the constant one-slot margin. The final three fields split the triggering hole into the left remainder, placement and right remainder.

#### Checking the last feasible placement

Run `python3 -B benchmark/dynamic-tensor/run.py projection` for both release-first and stream-by-stream schedules. Each failing row contains the survivor intervals at the refill target, all successful placements in order and the complete request list including the refused and unexecuted suffix. The intervals use zero-based start slots and lengths. Mark survivors and the first k placements, split the unmarked runs at multiples of 256, then compare supply with requests after k. Pending releases are erased from this projection. A refusal with a blank prefix means no deficit was detected for that endpoint. Interleaving exposed only 3 deficits in 227 refusals, compared with 163 in 163 when all releases came first.

With OR-Tools 9.15.6755 installed, pipe that output to `python3 -B benchmark/dynamic-tensor/run.py capacity-proof`. For each release-first refusal the driver fixes the first `prefix - 1` placements. It returns either the object sizes packed in each hole in address order or integer size weights. For a packing, check the multiset and every sum against its hole. For weights, compute the maximum weight that fits in each hole by unbounded integer knapsack. If the sum of those maxima is less than total requested weight, the suffix cannot fit. All 163 cases resolved, with 61 feasible and 102 already impossible.

For each of the 61 feasible prefixes, `shortest` and `recent` give two alternative hole lengths. The corresponding numeric keys hold proofs for the remaining requests after taking the current object at one end of that hole. The second choice minimizes the loss of run capacity weighted by the preceding 256 request sizes. The policies differ on seven choices. At 232 streams, block 1606, Grouped, preserving feasibility requires choosing the 256-slot hole over the 135-slot alternative. At 248 streams, block 1608, one offset, the 52-slot hole preserves feasibility while the weighted choice of 55 loses it. Both rules preserve 60 of 61. This is a single-choice experiment on selected prefixes. The allocator does not maintain a histogram.

Use `python3 run.py tensorpressure A` for paired payload checks on the same input. Four shared allocators replay ten seeds at each of 75%, 87.5%, 93.75% and 96.875% requested occupancy in 8 GiB. Each seed runs once for timing and once with payload checks, giving 320 invocations per host. The report counts a pair only when both runs finish. It reports throughput only for ten complete pairs. The trace fixes the requests and their worker assignments. The operating system can interleave them differently in each run.

### Comparing placement in one executable

From the repository root run `python3 -B benchmark/dynamic-tensor/run.py placement-comparison` with a sibling blockmalloc checkout and C and C++17 compilers. The driver builds once and passes the policy at launch. All policies use 256 slots, an 8 GiB usable Body, a 659,456-byte Head and the same locks. On our Apple M4 the Head held 424 records. The 64 target boxes share one parent, so sibling best fit can compare every open target box here. With multiple parents its choice is local.

Mixed uses 192, 216, 224, 232, 240, 244 and 248 streams. The single-process replay uses blocks 1601–1620. Eight unpinned processes on macOS used blocks 1801–1812, rotating stream assignments across phases. Timing, payload checks and latency each replay the same inputs in separate processes. We cycle policy order within each configuration and mode. Each policy appears in each position four times across twelve blocks. Linux uses the existing processor affinity and POSIX barriers. The macOS driver uses shared atomic barriers.

The next two tables use the rerun at `05a7091` with blockmalloc 0.2.2. The [earlier comparison](#skipping-siblings-that-cannot-fit) isolates the change to sibling search. The previous archive remains at `4506889`.

**Mixed completion, by descending eight-process timed completions.** The final column counts inputs finishing both timing and payload checks. The Unsplit control uses 224 and 248 streams with eight processes.

| Placement | One process / 140 | Eight timed / 84 ↓ | Checked / 84 | Latency / 84 | Both / 84 |
|---|---:|---:|---:|---:|---:|
| Sibling best fit | 140 | 84 | 84 | 84 | 84 |
| First fit | 99 | 69 | 68 | 67 | 67 |
| Grouped | 60 | 63 | 62 | 62 | 58 |

All three finished 24 Unsplit timings. Sibling best fit and first fit finished all 24 checks. Grouped finished 16. At 248 mixed streams only sibling best fit completed any timing or payload check. It finished all twelve of each. The following speed comparison uses the 192-stream case where all policies finished every run.

**Mixed at 192 streams, ordered by descending median throughput.** The first two columns of measurements are medians over twelve eight-process trials per mode. The final column uses twenty separate serial trials.

| Placement | Million pairs/s ↓ | 99th percentile allocation (ns) | Candidate checks per allocation |
|---|---:|---:|---:|
| Grouped | 7.67 | 2,292 | 1.80 |
| First fit | 4.05 | 2,084 | 23.80 |
| Sibling best fit | 3.67 | 2,916 | 24.90 |

Filter `results.csv` by `question=tensor-placement`. The `round` column identifies the block. `experiment` encodes pattern, stream count and mode. For successful timings divide `replacements` by `total_nanoseconds` and multiply by 1,000 to get millions of pairs per second including barriers. The `epoch` field counts completed phases. A refusal records the requested bytes. For latency use `allocation_p99_nanoseconds` only on completed runs.

The `placement-counts` action reproduces the serial `candidate_checks` column using `benchmark/cluster/run.py`'s `experimental_header` with counting enabled. Replay the same events in order with the corresponding initializer policy, count entries to `nestedslotboxmalloc_enter_open_child` including repeat visits, and divide by `objects` for completed runs. The counted builds matched the refusal size or completion of all 420 serial timing trials. No counters were active in timings.

### Skipping siblings that cannot fit

With the [per-child run bound](../README.md#choose-a-placement-policy), sibling best fit returned the same offsets as `0dc9aa9` for all 845,880 allocations in the 140 serial Mixed traces. Median entries to `nestedslotboxmalloc_enter_open_child` per allocation fell from 43.64 to 24.90 at 192 streams and from 55.96 to 31.13 at 248. A rejected internal child still costs a bound read. The counter measures entry to the protection and validation path.

In a fresh run of the same 1,392 trials on the Apple M4, sibling best fit completed all 84 eight-process Mixed timings, all 84 independent payload checks and all 84 latency trials. First fit completed 62 timing and payload pairs and grouped completed 55. At 192 streams, grouped still led at 7.71 million pairs/s, followed by first fit at 4.00 and sibling best fit at 3.72. The median of the twelve allocation 99th percentiles for sibling best fit was 2,938 ns.

To isolate the change, build `slots256.matched` separately at each revision with `benchmark/cluster/run.py`'s `build_tensor`. Use `tensor_input` with Mixed blocks 3201–3224, 8 GiB, rotating assignments and timing mode. Run both executables with `sibling-best-fit` for each input, starting with the old build on odd blocks and the new build on even blocks. Both builds finished every trial.

**Median throughput in million pairs/s, ordered by increasing process and stream counts.** Speedup is the median of the 24 per-block ratios. A win means higher throughput on that block.

| Processes ↑ | Streams ↑ | Before | With bound | Speedup | Wins / 24 |
|---:|---:|---:|---:|---:|---:|
| 1 | 192 | 2.59 | 3.07 | 1.17× | 23 |
| 1 | 248 | 2.20 | 2.59 | 1.19× | 22 |
| 8 | 192 | 3.06 | 3.79 | 1.27× | 18 |
| 8 | 248 | 2.68 | 3.65 | 1.28× | 21 |

### Searching across parents

Run `python3 -B benchmark/dynamic-tensor/run.py parent-comparison` on Linux with blockmalloc 0.2.2 and eight available cores. The archived Core i9-9900KF runs use the allocator at `05a7091`, GCC 11.4, 256 slots and Mixed blocks 3601–3612. Timing, payload checks and latency use separate runs with rotating process assignments. Each policy starts four times per configuration and mode. The 8 and 64 GiB usable ranges have 64 and 512 target boxes under one and two parents. They use 659,456 and 5,246,976 metadata bytes. Both depth and stream count grow with capacity.

Filter `benchmark/results.csv` for `tensor-parents`. Count a block only when both time and audit finish. All denominators are twelve. Within each usable size the rows are ordered by descending throughput at 75% requested occupancy. Rates are medians of releases per wall second, including barriers. The last column comes from independent serial replays with `parent-counts`, counting entries to child inspection after the reservation and dividing by the number of allocations per block before taking the median.

| GiB ↑ | Policy | Pairs at 75% | Pairs at 93.75% | Pairs at 96.875% | Million pairs/s at 75% ↓ | Checks per allocation at 75% |
|---:|---|---:|---:|---:|---:|---:|
| 8 | Grouped | 12 | 9 | 0 | 4.73 | 1.80 |
| 8 | Sibling best fit | 12 | 12 | 12 | 2.98 | 24.84 |
| 8 | First fit | 12 | 12 | 0 | 2.46 | 23.81 |
| 64 | Grouped | 12 | 11 | 0 | 6.28 | 4.11 |
| 64 | Sibling best fit | 12 | 12 | 12 | 1.46 | 100.21 |
| 64 | First fit | 12 | 12 | 0 | 0.52 | 194.77 |

### Can the live histogram guide placement?

Run `python3 -B benchmark/dynamic-tensor/run.py histogram-comparison` from the repository root. The trial set combines the 1,392 single-parent comparisons and the 648 comparisons across capacities above. The two sets use different blocks. Each host runs its own 2,040 trials. Keep the three policies together within each block. In `tensor-histogram`, the experiment field starts with `i9-` or `m4-`. The columns below order policies by descending serial completions and then by eight-process completions. The last two columns count blocks passing both a timing and a separate payload run across both capacities and patterns.

| Policy | Serial Intel / 140 ↓ | Serial M4 / 140 | Eight Intel / 180 | Eight M4 / 180 |
|---|---:|---:|---:|---:|
| counted-best-fit | 140 | 140 | 180 | 180 |
| sibling-best-fit | 140 | 140 | 180 | 180 |
| live-weighted-fit | 92 | 92 | 179 | 180 |

At fixed Head bytes, counting uses 14,280 additional bytes for 256 slots. On Intel the 8 GiB record capacity falls from 426 to 416 and the 64 GiB capacity from 3,408 to 3,399. On M4 the corresponding changes are 424 to 415 and 3,407 to 3,398. Both hosts refused the same 48 serial inputs at the same request sizes. Peak record use on these histories was at most 65. The weighted rule completed 20/20 at each stream count through 232, then 11/20 at 240, 1/20 at 244 and 0/20 at 248.

Take medians of the ratios of timing rates within blocks in which both compared timings completed. Counting with the shortest-run rule relative to ordinary sibling best fit gave 0.915 on Intel and 0.939 on M4 across 180 eight-process blocks each. Acting on live sizes relative to counting alone gave 0.633 on Intel (179 blocks) and 0.584 on M4 (180 blocks). The live distribution reflects residence time. The earlier single-decision experiment used recent arrivals and cannot predict the outcome of many successive decisions.

### A constant number of bytes with changing tensor shapes

Run `python3 benchmark/fanout-selection/run.py shape-distribution` with the [fanout build dependencies](#reproduce-the-fanout-study). This deterministic Head-only test uses a single caller against an 8 GiB logical range and a 4 MiB record pool. It measures placement feasibility without mapping a Body or timing inference.

Initially 48 tensors of shape `[16384, 4096]` at two bytes per element occupy 6 GiB of requested space. Free a pair and change its first dimensions to 16383 and 16385. Each completed pair still requests 256 MiB. We pair adjacent identifiers or the two halves of the array and test both orders, with unchanged lengths as the control. All 42 cases agreed between a Core i9 and an Apple M4. The controls completed all 24 pairs.

| Slots per box ↑ | Completed pairs in all four changing histories | Rounded MiB at last complete pair |
|---:|---:|---:|
| 16 | 16 | 8192 |
| 32 | 16 | 6272 |
| 64 | 16 | 8192 |
| 128 | 24 | 6528 |
| 256 | 16 | 8192 |
| 512 | 24 | 6192 |
| 1024 | 24 | 6336 |

At 32 and 1024 slots the rounded sizes agree at every step. For 32 slots, pair 17 would require 33 boxes where only 32 exist. For 1024 slots the same runs share one root. This difference survives both replacement orders. The [paper](../doc/overleaf/sections/04-design.tex) derives the packing bound.

### When smaller objects fit the gaps

Run `python3 benchmark/fanout-selection/run.py companion-capacity`. With 128 MiB of usable Body and a 4 MiB record pool, each row asks how many 600-byte objects can coexist with a fixed number of 424-byte objects. Rows follow the companion count in ascending order. These are attainable capacities with chosen insertion orders. Both machines reproduced every row using only the Head. The test checks disjoint intervals and rejection of one extra 600-byte object.

| Live 424-byte objects ↑ | Maximum 600-byte objects at 64 slots | Maximum 600-byte objects at 128 slots |
|---:|---:|---:|
| 0 | 131,072 | 119,776 |
| 16,384 | 122,880 | 119,776 |
| 22,590 | 119,777 | 119,776 |
| 22,591 | 119,776 | 119,776 |
| 22,592 | 119,776 | 119,776 |
| 22,593 | 119,775 | 119,776 |
| 32,768 | 114,688 | 119,776 |
| 65,536 | 98,304 | 119,776 |
| 87,381 | 87,381 | 119,776 |

At 64 slots the two sizes need two and one 512-byte slots respectively. At 128 slots the two objects share a 1,024-byte leaf. The 4 MiB record pool caps the number of such leaves at 119,776 in this layout. The [derivation and construction](../doc/overleaf/sections/07-evaluation.tex) explain why a lower rounded charge can coexist with a lower capacity for a single size. These counts do not measure resident memory.

### Isolating the leaf filter

Run `python3 run.py filter A` from [cluster](cluster) on the Linux setup below. Both settings maintain and read the same bitmap. A runtime mask controls whether the bits exclude candidates. We use one timing executable per slot count and a separate executable for counters. Each pair alternates which setting runs first across ten timing blocks and three counting blocks. Eight workers use eight access records and rotate the live set four times at 64 MiB. Use this comparison to distinguish the effect of applying the bitmap from the effect of replacing the entire search implementation.

The 128-slot case puts 512 bytes exactly at the half-leaf threshold. A run of that size cannot trigger the filter. At 600 bytes the same leaf can hold only one such object. At 64 slots the corresponding test uses 504 bytes. Mixed rotation checks whether the effect carries over to other sizes.

### Starting offsets on mixed rotation

The current M4 comparison uses 64 MiB, eight processes and four replacement epochs. Within each block, cross one or grouped starting offsets with latest or minimum updates on release. All 104 trials completed. Only the timing blocks contribute to rates. Counted blocks measure individual candidate inspections.

**Median million replacements/s, descending within each width.** The last column reports the median of three counted blocks.

| Slots ↑ | Offsets | Release | Million/s ↓ | Probes/replacement |
|---:|---|---|---:|---:|
| 64 | One | Latest | 6.287 | 25.30 |
| 64 | One | Minimum | 5.699 | 32.74 |
| 64 | Grouped | Latest | 4.793 | 58.90 |
| 64 | Grouped | Minimum | 1.598 | 319.34 |
| 128 | One | Latest | 6.846 | 11.62 |
| 128 | One | Minimum | 6.832 | 12.27 |
| 128 | Grouped | Latest | 5.003 | 32.93 |
| 128 | Grouped | Minimum | 1.818 | 240.84 |

The Core i9 repeated all 104 trials. At 64 slots, one latest offset reached 5.365 million replacements/s with 30.47 probes per replacement. Grouped minimum reached 1.431 with 250.33 probes. At 128 slots, the corresponding rates were 5.781 and 0.929. The different 16-epoch experiment at 96 MiB is reported [below](#starting-offsets-at-96-mib).

Filter `region-search` by host, stage and workload in `experiment`. Each trial retains four epochs. Sum `replacements` and `total_nanoseconds` before division and pair by block within each width. The stages `paired`, `filter` and `readers` follow [the cluster plans](cluster/run.py). For `paired` use header `181f680` against the current build, both with blockmalloc 0.2.2. The M4 uses a shared atomic barrier, a 1 GiB address reservation and no processor binding.

For the `rotation` stage use `run.build` with the same arguments as the rotating elapsed case of `paired`. Within each of ten elapsed and three separate counts blocks, start with widths 64 and 128 in that order. Within each width use `original` (grouped minimum), `recent` (one latest), `singleminimum` and `groupedlatest`. Shuffle all eight cases with `random.Random(69600 + block)`, numbering from one in each mode. In the counts blocks set the workload to `rotation-counts`.

## Large shared mappings on Linux

[Experiment runner](cluster/run.py) · [Mapping and access protocol](cluster/regions.cpp) · [Result checks](cluster/accept.py)

For 64 slots a complete Body has $8 \times 64^k$ bytes. Levels 4, 5, 6 and 7 give 128 MiB, 8 GiB, 512 GiB and 32 TiB. At level 6 each root slot spans 8 GiB. A full population of minimum-size objects would need about 18.284 GiB of Head with 32-bit indices. The experiment below uses much larger objects and a 64 MiB record pool. A successful mapping alone establishes no resident capacity.

The parent uses `memfd_create`, sets the length with `ftruncate`, seals it against resizing, then calls `mmap` with `MAP_SHARED` before forking eight workers. Each process sees one contiguous virtual range. Physical pages can be scattered. The descriptor can close after mapping. The mapping uses Linux shared memory without a named file on the container's `/dev/shm` mount. The host and container still need room for populated pages and page tables. The test leaves page size policy and memory placement to Linux.

| Usable Body in GiB ↑ | Logical root at 64 slots | Logical root at 128 slots | Shared tree partitions | Requested fraction | Trials per configuration |
|---:|---:|---:|---|---:|---:|
| 8 | 8 GiB | 256 GiB | 64 | 75% | 3 |
| 64 | 512 GiB | 256 GiB | 64, 512 | 75% | 3 |
| 512 | 512 GiB | 32 TiB | 64, 512, 4096 | 75% | 3 |
| 1024 | 32 TiB | 32 TiB | 64, 512, 4096 | 93.75% | 1 |
| 1536 | 32 TiB | 32 TiB | 64, 512, 4096 | 93.75% | 1 |
| 1792 | — | 32 TiB | 64, 512, 4096 | 93.75% | 1 |

The driver excludes a high suffix with one allocation before the trial. The root slot above 512 GiB spans 512 GiB at 64 slots and 256 GiB at 128 slots. This makes 1792 GiB available only at 128 slots under this protocol. All configurations at each size map the same total budget, including the Head allowance. The trees start at the previous release and have at least 128 MiB per partition.

From `benchmark/cluster`, use `python3 run.py preflight A`, then run `python3 run.py scale A` and `python3 run.py extent A` separately on a dedicated Linux host with cgroup v1, 4 KiB pages and sibling blockmalloc 0.2.2. Use B for a second independent host. Before every trial both container headroom and system available memory must cover the Body, another 1/32 for overhead and 64 GiB of reserve. The driver stops at an insufficient budget. Keep incomplete trials and allocator refusals in the report.

Requests double from 128 KiB to 16 MiB. Round the live target up to groups of 64 objects (255 MiB). After the initial fill, a different worker checks each old object, frees it, allocates the next size and writes a marker every 4096 bytes plus the last byte. Two rotations share a mapping. The coordinator checks live extents and final markers. Each round ends with an untimed `mincore` sample. This includes metadata and released pages still resident. It differs from both requested bytes and the allocator charge. Elapsed time includes marker checks, page faults and writes. The single trials at 1024 GiB and above test capacity only.

Join `runs.csv` and `pages.csv` by trial. Mapping errors use exit code 70. A failed fill or replacement records the rejected request and partial work. The paper's Head-only address tests use a separate protocol.

## Dynamic tensor allocation and release

[Replay driver](dynamic-tensor/main.cpp) · [Capture, schedule and report](dynamic-tensor/run.py) · [Raw observations](results.csv) · [Paper protocol](../doc/overleaf/sections/06-implementation.tex)

Cxlalloc led the complete decoder replays at one and sixteen processes. At eight rotating processes, 1,024-slot boxes led among complete process configurations at 10.54 million pairs/s. At eight workers Cxlalloc exited abnormally in the fifth timing round for each assignment, despite passing verification. Its successful runs were faster than the fastest complete process configuration. Across all 580 configurations, 489 completed. The following replay uses the archived 7,616 events and fresh allocator processes. The subsequent server interventions retain their own input sets and builds.

The separate `decoder-followup` rows contain four new payload checks and 120 timing trials. For each block, start from local then rotating assignment, each with `boxes-1024` then `cxlalloc`. Shuffle with `random.Random(69800 + block)`. Use one verification block and 30 timing blocks numbered from one. All completed. Cxlalloc led at 46.77 million pairs/s local and 45.65 rotating, compared with 10.44 and 10.37 for 1,024-slot boxes. Keep the follow-up separate from the original seven timings.

### What changes between traces?

We recorded the CPU memory events of a randomly initialized, two-layer Transformers LlamaModel. The prompt has 128 tokens. Each of 31 subsequent calls repeats its first token. We then discard the cache. Two independent captures yielded identical sequences after replacing addresses with allocation numbers. The recording contains 3,808 pairs from 4 through 262,144 bytes. Of these, 128 survive into the next step and match the key and value storage addresses and lengths at step boundaries. They account for 3.36% of allocations and 24.42% of requested bytes.

Each trial replays 16 streams against one heap. The table is ordered by the number of pairs per timing trial. The peak is the sum of outstanding requested bytes for a serial traversal in step and stream order. Parallel interleaving, rounding, metadata and resident memory can all change the actual footprint.

| Trace | Pairs per trial ↑ | Passes | Pairs per pass | Cross-step pairs per pass | Serial peak per pass (bytes) |
|---|---:|---:|---:|---:|---:|
| Wide, allocate first | 4,096 | 2 | 2,048 | 2,048 | 3,671,000,064 |
| Wide, release first | 4,096 | 2 | 2,048 | 2,048 | 3,536,651,264 |
| Cache | 32,768 | 16 | 2,048 | 2,048 | 5,291,008 |
| Retained | 32,768 | 16 | 2,048 | 2,048 | 25,722,880 |
| Decoder | 121,856 | 2 | 60,928 | 2,048 | 5,571,584 |

- **Decoder** replays the full profiler sequence, including temporary workspaces. **Cache** selects the four observed storage buffers per step. **Retained** synthetically delays those releases by four steps. Each stream gets an independent copy of the event identifiers.
- **Wide** uses synthetic sizes in bytes of 1,024, 32,768, 131,072, 2,228,224, 4,194,304, 16,777,216, 134,348,800 and 1,073,741,824. Each stream starts at a different phase modulo eight and cycles for 128 steps. A stream releases its old object before or after allocating its successor. Both runs include the initial fill and final drain. Neither copies data.
- **Local** keeps each stream on the same worker. **Rotate** applies a seeded shift to stream numbers at each step. Shifts differ modulo eight from those one and five steps earlier. Every cross-step pair then changes hands. Both eight-worker assignments replay the same events. Changing assignment also changes cache locality.

### Process handoff with changing shapes

The [cluster scheduler](cluster/run.py) generates allocator requests without loading a model. The [tensor driver](dynamic-tensor/main.cpp) forks real processes into one shared pool. Each stream has 32 MiB of live requests at the end of a refill. A phase boundary separates releases from the next allocations. Fixed assignment keeps the stream on the same worker. Rotation advances the worker by one per phase, so even a long-lived buffer allocated on an even phase is released by a different worker on an odd phase. All workers participate in barriers. Completion does not establish progress with a suspended worker.

At 8 GiB, 128, 192, 230 and 240 live streams request 50%, 75%, 89.84% and 93.75% of the pool. The main comparison uses eight workers. The mixed history at 75% also runs on one and eight workers with fixed assignment and sixteen with rotation. The following table orders histories by name.

| History | Request sequence |
| --- | --- |
| cache | Whole blocks of 1.5, 3.5, 7 and 24 MiB, derived from four model configurations. The mixture changes every two refills. |
| largefirst | Each pair uses two bytes per element, 4,096 columns, batch size 1, 2, 4 or 8 and a random split of 4,096 rows across the batch. The larger request comes first. |
| mixed | Even streams retain cache blocks for two refills with staggered replacement. Odd streams change activation shapes on every refill. |
| shifted | Replace two 16 MiB tensors with lengths 2,047 and 2,049 instead of 2,048. Each pair still requests 32 MiB. Every stream changes once. |
| smallfirst | The same pairs and order of streams as largefirst, with the smaller request first in each pair. |
| steady | Repeat the shifted schedule with lengths held at 2,048. |

For 192 shifted streams the final requested size is 6 GiB. Rounding alone would charge 6.375 GiB at fanout 64 and 9 GiB at 128. The second layout cannot complete in 8 GiB. Additional failures can arise before a rounding bound is reached. Arrival order within a phase is concurrent. The archive identifies the ordered input by its SHA-256 digest.

The comparison includes seven box fanouts, Boost sequential fit, one and 64 Boost trees, and flat bitmaps with one and 64 partitions. Each bitmap runs both cursor search and a directory tracking the free prefix, suffix and longest run. A directory query can join a suffix and prefix across adjacent words inside a partition. All requests are multiples of 8 KiB. The cache-only test also runs 512 KiB units. These trials fix the nominal address range. Boxes have a separate 4 MiB record pool plus the header, bitmap storage is external, and Boost charges metadata inside the range. Do not infer equal total memory costs.

Each 8 GiB group uses one audit, five timing trials and three latency trials. The audit checks markers at the beginning, middle and end of large buffers, disjoint live intervals at completed phase boundaries and a final drain. It measures the intersection of new requested intervals with just-released intervals and retries one rejected request after all workers have stopped allocating. This measures address reuse, not physical page residency. Timings include initial fill and final release. Active throughput excludes barriers. The archive also preserves elapsed time including the gaps. Report completion separately and compare rates only across complete sets. The 64 and 512 GiB groups use a single audit and timing trial per configuration for feasibility.

On the existing Linux cgroup v1 hosts, run from the cluster directory with blockmalloc in a sibling checkout. Each host runs independently. The small stage requires 16 allowed logical processors and the larger stage requires eight. Use the same sources for both machines and preserve incomplete archives.

```sh
cd benchmark/cluster
python3 run.py preflight A
python3 run.py tensor A
python3 run.py tensorlarge A
```

### Matching the external index budget

The tensorbudget stage holds the usable data range fixed and matches external allocation metadata to a 64-partition bitmap with 8 KiB units. Its two maps use 16 bytes per 64 units, its directory uses two 12-byte entries per word and each partition has a 64-byte lock and cursor record. For a range of $B$ bytes the index budget is $40 B / 524288 + 4096$ bytes. The box header comes out of this budget. This comparison counts mapped allocator metadata, excluding the common trace, worker bookkeeping and operating system page tables. It does not measure resident bytes.

Each matched run compares 64, 128 and 256 slots with the bitmap. Two additional bitmaps trade coarser units of 64 and 512 KiB for smaller indexes. All use the same mixed input. The audit uses the previous seed. Timing uses five fresh seeds and latency uses the first three of those seeds at 8 and 64 GiB. At 512 GiB a further nine audit runs vary the box record pool alone across 4, 8 and 16 MiB at each fanout. The last sample records the high-water mark and records still in use before any quiet retry or failure cleanup.

Run `python3 run.py tensorbudget A` from the cluster directory on node A, substituting B on the second node. Each node executes 531 cases. Report success counts separately from rates and keep the larger-bitmap-unit results separate from the equal-index comparison.

### Holding the placement boundaries fixed

Run `python3 run.py tensorlevels A` from the same directory and repeat on B. Each host schedules 2,486 cases. The stage reuses the tensorbudget output columns. Use `wall_nanoseconds` for throughput, including synchronization. Report the median only for ten complete timing trials (blocks 201–210). Retain the completion count for every setting. Block 200 audits contents. Separate latency trials use blocks 201–203 at 8 and 64 GiB. The two hosts reuse inputs.

For a 256-slot box with 512 KiB slots, the occupancy mask spans four 64-bit words and the box spans 128 MiB. The direct bitmap scans the same four words starting from a cursor. The directory bitmap also maintains free-run summaries. Each uses 64, 512 or 4,096 partitions for an 8, 64 or 512 GiB pool respectively. The original 64-partition directories remain in the comparison. A second set of direct and directory bitmaps uses 64 KiB units. Report actual index sizes separately. The doubled Head is a capacity intervention only.

The mixed history uses fresh seeds. Three additional histories keep the same stream order, lifetimes, object identifiers, eight objects per stream and 32 MiB of live requests per stream after refill. Each stream begins with two triples followed by a pair. A triple starts as three 512 KiB objects. Splitting it replaces those objects with $64r$, $64(8-r)$ and 1,024 KiB, drawing $r$ uniformly from 1 through 7. The last pair splits 29 MiB at a uniformly drawn internal multiple of 512 KiB. Every history consumes the same random draws. With 256 slots, all requested lengths fit exactly at their selected levels.

| History | Split triples per stream ↑ | Objects below 512 KiB | Minimum extra child boxes per stream at 256 slots |
| --- | ---: | ---: | ---: |
| unsplit | 0 | 0 | 0 |
| onepair | 1 | 2 | 1 |
| twopairs | 2 | 4 | 2 |

For an 8 GiB usable pool, $g$ streams and $p$ split triples per stream, a full refill requires at least $1+\lceil g/4\rceil+pg$ records. The root reserves the excess span. Each 128 MiB box holds at most four streams by volume, and the smaller objects jointly need at least $pg$ children. The matched Head has 659,456 bytes. Its 4,240-byte prefix leaves 655,216 bytes, enough for 426 records of 1,538 bytes. With two splits, the lower bound rises from 424 at 188 streams to 427 at 189 streams. The test also includes both 50% and 75% demand and a 238-stream mixed control. A passing bound does not imply a placement history will succeed.

### Separating fragmentation, record capacity and object size

Run the following stages separately from `benchmark/cluster`, using `python3 -B run.py STAGE A` on the first host and `B` on the second. Each stage uses eight processes and rotates ownership. Allocation refusals count as observations. An interrupted run provides diagnostic data only.

| Stage in execution order | Trials per host | Question |
|---|---:|---|
| `tensorgaps` | 240 | Can the rejected object fit in a single box after all workers stop? |
| `tensorrecords` | 1,120 | How early does the record pool fill relative to the necessary bound? |
| `tensorboundary` | 144 | How does moving eight bytes either side of 512 KiB change throughput? |

The first stage replays ten mixed histories in both timing and audit modes at each of twelve loads. The 256-slot layout has 64 usable boxes of 128 MiB each. Every request in these histories uses 512 KiB slots. On failure, `live_offsets` stores the lowest failing worker number followed by live object identifiers and Body-relative offsets. The checker reconstructs each worker's completed prefix and measures free runs separately inside each box before one quiet retry. Other workers may have made progress since the first refusal. This snapshot describes the stopped state only.

The second stage varies the two-split workload from 128 to 192 streams, testing every integer from 160 through 168 and both sides of 189. At 192 streams it also tests zero and one split. The four configurations use 256 slots with the original or doubled Head, 128 slots with the original Head, and a 64-partition flat bitmap with 512 KiB units. The report retains all refusals and shows throughput only after one successful audit and ten complete timing runs.

The final stage requires the Cxlalloc header and static library built by `benchmark/prepare.sh`. It rotates the order of three allocators within each three-trial block. All three receive 1,024 streams over four allocation and release cycles at 524,280, 524,288 and 524,296 bytes. Each cell has 15 timing trials and one independent payload audit. The median counts 4,096 completed pairs per trial including synchronization. The audit checks all bytes up to 512 KiB and samples three positions above it. The 8 GiB Cxlalloc argument sets its initial mapping, so this comparison measures time and cannot establish equal capacity.

### Comparing shared allocators on the same changing shapes

Run `python3 -B run.py tensorpeers A` from `benchmark/cluster` and repeat on B. Use the same Cxlalloc build as for `tensorboundary`. Each host runs 3,718 trials. Thirteen configurations rotate through every position once per workload and mode over seeds 1401–1413. These include 64, 128 and 256 slots, the doubled 256-slot Head, two flat and three summary bitmaps, Boost sequential fit, Boost tree best fit with one or 64 regions, and Cxlalloc. A rate requires all thirteen timing runs and all thirteen independent payload audits to complete. Report refusals separately from process failures.

The mixed histories use 64, 128, 192 and 224 streams. A separate sweep holds 192 streams at 6 GiB of requests. Split one triple in 0, 24, 48, 96, 144 or 192 streams, then split both in every stream. One fixed permutation per seed and worker selects nested subsets. Each eighth of the streams contributes the same number of splits. All seven histories preserve object identifiers, event order, ownership, the last pair of sizes and bytes requested per stream. The number of small objects changes, as does the padding each allocator needs. Compare rates at each point without pooling the different shapes.

Run `python3 -B run.py tensorcrossover A` and repeat on B for a fresh test of the shape effect. Use the same 13 configurations and the same 8 GiB pool. Blocks 1501–1513 give 6,760 trials per host. At 128, 192 and 224 streams, split one triple in zero, one quarter, half, three quarters or all of the streams. At 192 streams also split 56, 64, 72, 80 or 88. Each split introduces two objects smaller than 512 KiB among eight per stream. Compare `slots256.matched` to `flat64.coarse` within each host, stream count and block before taking the median ratio. Report all sampled points and retain the same completion rule. Changing the stream count also changes work per barrier.

With the pinned dependencies from `benchmark/prepare.sh`, run `tensorbuddy`, `tensorlightning64` and `tensorlightning128` separately on each host. Binary buddy replays 52 trials for the same 64- and 128-stream mixed inputs. Lightning runs 26 trials per stream count in separate stages. These two external controls run in separate processes outside the balanced order. A process exit or timeout stops its own stage and yields a partial report. It must not be counted as an allocator refusal. Shared inputs do not imply equal metadata or identical capacity limits.

### Eight workers with handoff

Million pairs/s on the Core i9, sorted within execution mode by descending decoder median, then by name for incomplete cases. Brackets give the inclusive quartiles. The first five rates exclude gaps. The last two include them. F denotes refusal, X abnormal exit, T timeout and U unsupported size.

**Separate processes**

| Implementation | Decoder ↓ | Cache | Retained | Release first | Allocate first | Release with gaps | Allocate with gaps |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Boxes 1024 | 10.54 [10.12, 10.80] | 7.407 | 6.793 | 3.092 | 1.797 | 0.819 | 0.519 |
| Boxes 64 | 9.24 [8.41, 9.31] | 6.762 | 7.678 | 2.950 | 0.784 | 0.836 | 0.199 |
| Boxes 512 | 9.17 [8.97, 9.23] | 6.823 | 6.561 | 2.735 | 2.931 | 0.736 | 0.825 |
| Boxes 32 | 8.71 [8.48, 8.84] | 6.481 | 4.696 | 1.972 | 0.710 | 0.563 | 0.202 |
| Boxes 128 | 8.52 [8.31, 8.95] | 1.653 | 1.428 | 2.763 | 1.818 | 0.748 | 0.472 |
| Boxes 256 | 8.46 [8.25, 8.58] | 7.431 | 5.883 | 2.381 | 2.028 | 0.660 | 0.522 |
| Bitmap 32 | 7.41 [7.23, 7.47] | 1.489 | 0.560 | F | F | F | F |
| Bitmap 16 | 7.26 [7.24, 7.36] | 1.454 | 0.511 | F | F | F | F |
| Bitmap 8 | 6.84 [6.55, 7.04] | 1.308 | 0.555 | F | F | F | F |
| Boxes 16 | 6.60 [6.34, 6.66] | 6.444 | 6.118 | 2.849 | 2.306 | 0.815 | 0.673 |
| Bitmap 4 | 5.92 [5.80, 5.98] | 0.587 | 0.394 | F | F | F | F |
| Boost trees 32 | 5.07 [4.99, 5.11] | 2.712 | 1.853 | F | F | F | F |
| Boost trees 8 | 5.04 [4.91, 5.06] | 2.001 | 1.688 | F | F | F | F |
| Boost trees 16 | 5.01 [4.77, 5.08] | 1.376 | 1.205 | F | F | F | F |
| Boost trees 4 | 4.90 [4.80, 4.92] | 1.251 | 1.352 | 0.585 | 0.372 | 0.385 | 0.270 |
| Bitmap 2 | 2.56 [2.54, 2.58] | 0.481 | 0.170 | F | F | F | F |
| Lightning | 2.03 [1.92, 2.16] | 0.293 | 0.202 | X | X | X | X |
| Boost trees 2 | 1.88 [1.86, 1.89] | 0.772 | 0.621 | 0.168 | 0.245 | 0.133 | 0.198 |
| Boost sequential | 1.60 [1.56, 1.62] | 0.559 | 0.285 | 0.143 | 0.240 | 0.112 | 0.190 |
| Binary buddy | 1.09 [1.08, 1.09] | 1.082 | 0.868 | 0.436 | 0.370 | 0.305 | 0.271 |
| Bitmap 1 | 1.06 [0.99, 1.08] | 0.219 | 0.051 | F | F | F | F |
| Boost tree | 0.86 [0.84, 0.87] | 0.345 | 0.112 | 0.139 | 0.128 | 0.118 | 0.109 |
| Cxlalloc | X | 11.911 | 7.986 | 0.247 | 0.181 | 0.188 | 0.140 |
| nOS-V | X | 9.250 | 6.427 | U | U | U | U |

**Threads in one process**

| Implementation | Decoder ↓ | Cache | Retained | Release first | Allocate first | Release with gaps | Allocate with gaps |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| TCMalloc | 55.26 [51.55, 61.17] | 11.383 | 4.406 | 0.685 | 0.375 | 0.384 | 0.217 |
| jemalloc | 47.21 [44.18, 51.29] | 3.917 | 3.916 | 0.980 | 0.689 | 0.481 | 0.336 |
| glibc malloc | 31.33 [29.64, 31.75] | 1.682 | 2.011 | 0.281 | 0.320 | 0.213 | 0.245 |
| mimalloc | 14.40 [14.15, 14.46] | 4.663 | 2.562 | 0.051 | 0.030 | 0.042 | 0.026 |
| Boxes 64 | 8.88 [8.65, 9.03] | 4.076 | 7.212 | 2.676 | 1.857 | 0.688 | 0.476 |

### Reproduce the decoder replay

We used the [fanout build environment](#reproduce-the-fanout-study), 32-bit record indices and the same allocator adapters. The decoder, cache and retained trials use 128 MiB. Wide trials use 8 GiB. This is the usable Body for boxes, with an external 4 MiB record pool plus prefix. Other allocators can charge metadata inside their range or grow. Common initial sizes do not imply equal physical memory limits. Workers use consecutive logical processors from zero.

To inspect the recorded results from the repository root, run

```sh
python3 benchmark/run.py check
python3 benchmark/dynamic-tensor/run.py report
```

To repeat all replays, stage the dependencies and use a fresh `build/benchmark/dynamic-tensor` directory. The archived event sequence works without a model installation. The full build and replay took 9 minutes 18 seconds on the test machine.

```sh
python3 benchmark/dynamic-tensor/run.py restore
python3 benchmark/dynamic-tensor/run.py build
ulimit -c 0
python3 benchmark/dynamic-tensor/run.py measure
python3 benchmark/dynamic-tensor/run.py archive
```

For an independent capture use `python3 benchmark/dynamic-tensor/run.py capture` in place of `restore`. The recording used Python 3.10.12, PyTorch 2.7.1+cu126 on one CPU thread and Transformers 4.48.3. The batch size was one, with 32-bit floats, hidden width 256, feed-forward width 512, four attention heads, two key–value heads, scaled dot-product attention and a three-step warmup. The model and input seed and the independent replay seed were both 5201. The published replay requires the normalized event digest `d731bf11bb2e88d15ce0ee363eab87211ae9e8b0b7ad76f81766048b58516fbc`. Reproduction across framework builds can change the trace.

The archive command writes and checks `build/benchmark/results.csv`. The report reads the tracked `benchmark/results.csv`. Filter its `question` column as follows.

- `tensor-events` uses `round` for event order, `epoch` for the decoder step, `objects` for the allocation number and `status` for the operation. The final step drains the cache.
- `dynamic-tensor` uses `experiment` for trace, assignment and mode. A `wall` row shares a trial with the preceding successful `time` row. The fields `objects` and `replacements` are planned and completed pairs, respectively. The two call durations on a successful `latency` row are the trial-wide 99th percentiles in nanoseconds. A failed verification leaves the remaining runs marked `screened-out`. Each child group has a 30-second deadline.
- `owner-capacity` records the separate fixed-window observations below. This is an archived experiment. The decoder driver checks those observations and preserves them on reassembly.

## Shared capacity by owner count

At fixed live bytes, adding allocation owners can leave more free blocks in partially filled slabs that a new thread cannot allocate. Each producer receives its share of 256 objects round-robin. The successor requests enough same-size objects to reach 128 MiB of live payload. We count its **additional** payload within the box Body or within 128 MiB starting at the lowest initial Cxlalloc address. Cxlalloc could grow outside the window. All requests succeeded.

The [complete producer sweep and model](cxlalloc-vs-nestedslotboxmalloc.md#how-many-threads-hold-partially-filled-slabs) give the two object sizes side by side. At 4 KiB, Cxlalloc placed 127, 96, 64 and 0 MiB inside for 1, 64, 128 and 256 producers. Boxes placed 127 MiB for each count. At 256 KiB both placed 64 MiB through 128 producers. A full slab has no spare positions to withhold. Joining the producers with their objects still live gave the same counts. When the producers first released everything, both placed 128 MiB inside at every count. These are 360 single-process observations, with three trials per setting. They measure temporary reach within a window and give no estimate of resident memory or permanent leakage.

## Choosing a fanout

[Runner](fanout-selection/run.py) · [Worker loop](fanout-selection/main.cpp) · [Flat double bitmap](fanout-selection/flat-bitmap/allocator.hpp) · [Model and packing bound](../doc/overleaf/sections/04-design.tex) · [All observations](results.csv)

### Does scanning more words erase the saving from one fewer level?

[Measured protocol] The single-path experiment uses one process pinned to logical processor zero. A full arena has exactly one leaf. At each ancestor one run occupies all available slots except the lowest one. The leaf holds eight-byte objects. An extra allocation must fail. Releasing one object leaves exactly one admissible position and disables the leaf prefix shortcut. Every subsequent allocation must return that offset. Each hit uses bit one of its word. Count words from the high end of the mask.

[Derived] At 128 MiB, a 64-slot tree descends three times and inspects one word per search. With 256 slots it descends twice and may inspect four words. Call the nanoseconds per descent α and the incremental time for a further word across both searches β. Full scanning favors 256 slots when α exceeds 3β. At depth three and a hit on word q the predicted time difference from 64 slots is (q − 1)β − α. The formula excludes retries and changes in the number of candidate boxes.

[Measured protocol] Calibrate on 32 slots at depths two through five and 512 slots at depth three with hits in words one through seven. The scan series excludes the lowest word, which carries the lock bit in the corresponding object-start mask. Fit each slope with an intercept per round. Freeze the two median slopes before measuring five held-out widths on 128 MiB. The 21 randomized rounds in each stage use new processes, 4,096 warmup pairs and 65,536 timed allocations per setting. Release and offset verification are outside each timed interval. The separate counted build checks one pass, one candidate and two reads per word position, once before and once under the lock.

[Measured] The fresh Core i9 path trials at `05a7091` gave 7.26 ns per descent and 1.47 ns per extra word position. The full 256-slot search was predicted to save 2.86 ns over 64. It took 0.53 ns longer by median paired difference, winning seven of 21 rounds. Both 256 and 1,024 slots descended twice and examined four words when the hit was at word four, yet their measured differences from 64 were +0.53 and +3.02 ns.

**Follow-up with a measured first-word baseline.** For each build we measured the first-word difference from 64 slots on new processes. The last column of `confirmation-report` includes the scan slope multiplied by the number of extra words. Read that column at word one for the baseline alone. Across the 19 multiword settings, the original prediction, the measured baseline alone and the combined prediction gave median absolute errors of 5.954, 7.605 and 0.670 ns, with 14, 3 and 18 correct signs. For 1,024 slots the observed and combined differences first became positive at word two.

The table follows increasing slot count for full scans. Times are medians of per-round means. Differences compare the same round with 64 slots, with inclusive quartiles in brackets. A negative difference means faster allocation.

| Slots ↑ | Levels | Words per search | Allocation (ns) | Predicted difference (ns) | Observed difference [Q1, Q3] (ns) |
|---|---:|---:|---:|---:|---:|
| 16 | 6 | 1 | 85.28 | +14.53 | +14.62 [+12.50, +16.30] |
| 64 | 4 | 1 | 70.42 | +0.00 | +0.00 [+0.00, +0.00] |
| 128 | 4 | 2 | 76.50 | +1.47 | +6.06 [+5.08, +6.73] |
| 256 | 3 | 4 | 70.90 | -2.86 | +0.53 [-0.15, +1.12] |
| 1024 | 3 | 16 | 92.33 | +14.74 | +21.78 [+20.71, +22.40] |

### How stable is choosing a width from three trials?

[Measured protocol] Each of ten new blocks uses seven rounds on all 15 short cases with all 29 configurations, following one separate verification round. Each round randomizes both case and implementation order. Each timing trial starts with a fresh heap and new workers. The first three rounds choose among the seven widths. The last four evaluate that choice without changing it. Ties favor smaller fanout. Fixed choices share the same validation measurements. Timing omits fill and drain and sums eight complete replacement epochs. There is no calibration cost in the reported rates.

Short calibration identified 96 of 150 validation leaders and fixed 64 identified 106. Against fixed 64, the selector won 16, tied 106 and lost 28. The median geometric change across blocks was -3.64% (95% block bootstrap interval -5.43 to +0.08%). Against fixed 256, the selector won 127, tied 5 and lost 18. The median geometric change across blocks was +73.17% (95% block bootstrap interval +67.16 to +80.86%).

Median million replacements/s by increasing worker count and width, then blocks led out of ten for two fixed choices.

| Workload | Workers ↑ | 16 | 32 | 64 | 128 | 256 | 512 | 1024 | 64 leads | 256 leads |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Boundary | 1 | 4.04 | 9.05 | 9.42 | 3.45 | 3.20 | 6.53 | 6.55 | 10 | 0 |
| Boundary | 8 | 3.16 | 8.11 | 9.26 | 3.50 | 2.10 | 3.99 | 4.40 | 8 | 0 |
| Boundary | 16 | 2.76 | 7.46 | 10.68 | 3.50 | 2.12 | 4.54 | 4.93 | 9 | 0 |
| Fixed | 1 | 8.10 | 9.70 | 10.17 | 7.30 | 8.97 | 8.46 | 7.85 | 7 | 1 |
| Fixed | 8 | 8.40 | 14.15 | 16.05 | 8.90 | 7.84 | 8.45 | 12.41 | 5 | 0 |
| Fixed | 16 | 6.71 | 12.23 | 16.12 | 10.34 | 5.26 | 8.32 | 12.69 | 10 | 0 |
| Rotation | 1 | 2.87 | 1.71 | 6.95 | 6.66 | 5.29 | 2.31 | 1.56 | 8 | 0 |
| Rotation | 8 | 4.20 | 4.16 | 7.05 | 6.21 | 4.46 | 3.45 | 2.43 | 7 | 0 |
| Rotation | 16 | 4.58 | 3.83 | 7.76 | 7.30 | 5.44 | 4.19 | 3.04 | 6 | 0 |
| Stable | 1 | 2.63 | 2.23 | 8.52 | 7.15 | 6.25 | 2.20 | 1.50 | 10 | 0 |
| Stable | 8 | 4.79 | 4.56 | 8.17 | 7.91 | 4.63 | 4.59 | 2.98 | 8 | 0 |
| Stable | 16 | 4.92 | 4.55 | 9.09 | 8.35 | 5.11 | 5.11 | 3.54 | 10 | 0 |
| Tensor | 1 | 6.90 | 6.30 | 6.57 | 7.30 | 6.76 | 4.58 | 4.71 | 2 | 2 |
| Tensor | 8 | 3.78 | 2.68 | 3.51 | 3.53 | 3.32 | 2.67 | 3.39 | 3 | 0 |
| Tensor | 16 | 2.41 | 2.13 | 2.68 | 2.37 | 2.52 | 1.98 | 2.37 | 3 | 1 |

### Reproduce the selection and path experiments

Use the [same dependencies and host settings](#reproduce-the-fanout-study). To inspect all 435 case and implementation combinations, individual block comparisons and all 24 held-out path settings, run from the repository root.

```sh
python3 benchmark/run.py check
python3 benchmark/fanout-selection/run.py repeat-report
python3 benchmark/fanout-selection/run.py selection-report
python3 benchmark/fanout-selection/run.py path-report
python3 benchmark/fanout-selection/run.py confirmation-report
```

For a fresh measurement use a new build directory. Calibration must precede prediction. The repeat and path series run separately. The repeat phase took 11 minutes 46 seconds on the test host. The four path series took about 22 seconds in total, excluding builds. The tracked observations remain in place. Compare the checked staging archive at `build/benchmark/results.csv` against them.

```sh
ulimit -c 0
python3 benchmark/fanout-selection/run.py build
python3 benchmark/fanout-selection/run.py repeat
python3 benchmark/fanout-selection/run.py path-build
python3 benchmark/fanout-selection/run.py calibrate
python3 benchmark/fanout-selection/run.py predict
python3 benchmark/fanout-selection/run.py baseline
python3 benchmark/fanout-selection/run.py confirm
python3 benchmark/fanout-selection/run.py archive-validation
```

- In `fanout-repetition`, `epoch` is the block number. Block zero is verification. Seeds 54000 through 54010 determine the orders. For each timed trial, `objects` gives the starting population. The fields `replacements` and `total_nanoseconds` sum all replacement epochs and exclude the initial fill. The report requires all four validation trials to form a block rate and all ten block rates for a cell. Incomplete cells retain completion counts and raw outcomes.
- In `fanout-path`, seeds 54101 and 54102 govern calibration and prediction. The separate baseline and confirmation runs use 54103 and 54104, with 21 new rounds each. The saturated usable range is `payload_bytes`. The enclosing root capacity is `logical_body_bytes`. Field `epoch` records the hit word in search order. Round zero carries counters only. Later rows store cumulative allocation time in nanoseconds and a repetition count.
- **Scope.** The controlled path revisits the same hole and measures hot metadata. It does not time a complete replacement or model the number of candidate boxes examined. The 29-configuration screen measures concurrent replacement. The two rates answer different questions.

### Search work on eight-process rotation

The first screen rotates 2,048 mixed objects for eight epochs. Widths increase across rows. Candidate and word counts are medians from three separate counted trials, per completed replacement. Rates are medians of validation runs 4–7.

| Slots ↑ | Depth | Candidates | Words | Million/s |
| --- | ---: | ---: | ---: | ---: |
| 16 | 6 | 38.75 | 39.62 | 2.58 |
| 32 | 5 | 50.42 | 51.29 | 2.77 |
| 64 | 4 | 16.27 | 17.18 | 5.24 |
| 128 | 4 | 16.78 | 34.46 | 2.74 |
| 256 | 3 | 36.77 | 147.96 | 3.67 |
| 512 | 3 | 30.14 | 242.27 | 3.60 |
| 1024 | 3 | 43.94 | 706.64 | 1.20 |

### Starting offsets at 96 MiB

In a separate follow-up on Ubuntu, all four builds completed payload verification, ten timings and three counted trials. The inputs use eight workers and 94,720 objects with a 128 MiB range, 64 slots and 16 rotation epochs. Rows descend by median million replacements/s. The last column gives the median paired rate relative to one latest offset.

| Offsets | Release | Million/s ↓ | Candidates/replacement | Rate ratio |
|---|---|---:|---:|---:|
| One | Latest | 8.718 | 29.42 | 1.000 |
| Grouped | Latest | 6.576 | 49.46 | 0.736 |
| One | Minimum | 6.308 | 52.83 | 0.701 |
| Grouped | Minimum | 0.844 | 468.02 | 0.094 |

For `pressure-offsets`, generate headers with the cluster driver's `experimental_header`. Begin each block with `original`, `recent`, `singleminimum` and `groupedlatest`. Shuffle with `random.Random(69700 + block)`, numbering blocks from one within each mode. Build each variant with the fanout driver, instrumenting only the counted binaries. Exclude epoch zero before dividing summed completions by summed elapsed time or summed candidate checks by summed completions. This driver counts checks at the run search. The regional driver counts child inspections at a different point.

### Cross-process and thread controls

Within each mode, rows descend by the median geometric ratio to its 64-slot control with 95% whole-block bootstrap intervals. Cases missing any of the 150 paired validation sets follow alphabetically without a ratio. Done counts timing trials out of 1,050. The five short rates are medians of ten validation medians at eight workers. The last three rates use separate rotation and wide trials. All rates are in millions of replacements/s. F denotes allocation failure, X abnormal exit, T timeout and U unsupported.

**Separate processes**

| Implementation | Ratio ↓ | Done | Pairs | Fixed | Stable | Rotating | Boundary | Tensor | 64 MiB | 96 MiB | Wide |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Cxlalloc | 2.425 [2.357, 2.502] | 1050 | 150 | 61.61 | 57.87 | 55.05 | 59.54 | 0.65 | 111.28 | 126.85 | 0.23 |
| Boxes 64 | 1.000 [1.000, 1.000] | 1050 | 150 | 16.05 | 8.17 | 7.05 | 9.26 | 3.51 | 1.44 | 0.84 | 1.84 |
| Boxes 128 | 0.717 [0.688, 0.749] | 1050 | 150 | 8.90 | 7.91 | 6.21 | 3.50 | 3.53 | 1.17 | 0.52 | 1.39 |
| Boost trees 32 | 0.693 [0.661, 0.751] | 1050 | 150 | 17.66 | 13.74 | 6.31 | 10.26 | 1.24 | 7.01 | 7.71 | F |
| Boxes 32 | 0.643 [0.609, 0.677] | 1050 | 150 | 14.15 | 4.56 | 4.16 | 8.11 | 2.68 | 0.44 | 0.29 | 1.39 |
| Bitmap 16 | 0.595 [0.571, 0.632] | 1050 | 150 | 19.99 | 17.65 | 8.21 | 15.38 | 0.24 | F | F | F |
| Boxes 256 | 0.557 [0.530, 0.590] | 1050 | 150 | 7.84 | 4.63 | 4.46 | 2.10 | 3.32 | 0.43 | 0.30 | 1.33 |
| Boxes 16 | 0.550 [0.525, 0.577] | 1050 | 150 | 8.40 | 4.79 | 4.20 | 3.16 | 3.78 | 0.37 | F | 1.15 |
| Boost trees 16 | 0.546 [0.507, 0.569] | 1050 | 150 | 11.74 | 9.31 | 4.68 | 7.15 | 0.83 | 5.95 | 5.93 | F |
| Boxes 512 | 0.541 [0.516, 0.557] | 1050 | 150 | 8.45 | 4.59 | 3.45 | 3.99 | 2.67 | 0.22 | 0.18 | 1.86 |
| Boxes 1024 | 0.511 [0.481, 0.554] | 1050 | 150 | 12.41 | 2.98 | 2.43 | 4.40 | 3.39 | 0.10 | 0.09 | 1.37 |
| Boost trees 8 | 0.392 [0.363, 0.415] | 1050 | 150 | 7.15 | 5.93 | 3.19 | 4.34 | 0.48 | 3.46 | 3.83 | F |
| Bitmap 8 | 0.350 [0.337, 0.366] | 1050 | 150 | 12.33 | 9.78 | 4.54 | 8.87 | 0.10 | F | F | F |
| Boost trees 4 | 0.275 [0.259, 0.295] | 1050 | 150 | 4.29 | 3.49 | 2.01 | 2.72 | 0.27 | 2.10 | 2.20 | 0.33 |
| Boost sequential | 0.240 [0.230, 0.250] | 1050 | 150 | 3.76 | 0.73 | 0.61 | 1.06 | 0.22 | T | T | 0.17 |
| Boost trees 2 | 0.208 [0.193, 0.218] | 1050 | 150 | 2.35 | 1.97 | 1.46 | 1.66 | 0.19 | 1.34 | 1.38 | 0.23 |
| Bitmap 4 | 0.204 [0.192, 0.209] | 1050 | 150 | 6.96 | 5.20 | 2.00 | 4.48 | 0.05 | F | F | F |
| Boost tree | 0.154 [0.148, 0.157] | 1050 | 150 | 1.22 | 1.06 | 0.92 | 0.95 | 0.16 | 0.90 | 0.91 | 0.12 |
| Bitmap 2 | 0.131 [0.119, 0.134] | 1050 | 150 | 4.39 | 3.47 | 1.09 | 2.54 | 0.03 | F | F | F |
| Binary buddy | 0.113 [0.109, 0.118] | 1050 | 150 | 0.86 | 0.85 | 0.85 | 0.88 | 0.26 | 0.75 | 0.81 | 0.07 |
| Bitmap 1 | 0.081 [0.076, 0.087] | 1050 | 150 | 2.85 | 2.47 | 0.55 | 1.33 | 0.02 | F | F | F |
| Bitmap 32 | -- | 840 | 120 | 29.84 | 27.76 | 16.68 | 24.39 | F | F | F | F |
| Lightning | -- | 910 | 130 | 4.43 | 4.16 | 4.34 | 4.63 | X | X | X | X |
| nOS-V | -- | 700 | 100 | 24.41 | 22.27 | 19.19 | 26.47 | U | X | X | U |

**Threads in one process**

| Implementation | Ratio ↓ | Done | Pairs | Fixed | Stable | Rotating | Boundary | Tensor | 64 MiB | 96 MiB | Wide |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| TCMalloc | 7.057 [6.800, 7.200] | 1050 | 150 | 155.82 | 166.33 | 142.51 | 151.68 | 1.42 | 233.40 | 188.89 | 0.17 |
| jemalloc | 6.818 [6.491, 7.363] | 1050 | 150 | 202.72 | 170.26 | 161.00 | 178.50 | 2.77 | 589.24 | 672.22 | 0.62 |
| glibc malloc | 2.551 [2.404, 2.631] | 1050 | 150 | 166.92 | 25.35 | 21.65 | 148.38 | 0.60 | 44.16 | 44.79 | 0.27 |
| mimalloc | 2.010 [1.908, 2.135] | 1050 | 150 | 60.09 | 81.64 | 56.86 | 56.27 | 0.13 | 61.31 | 64.87 | 0.03 |
| Boxes 64 | 1.000 [1.000, 1.000] | 1050 | 150 | 15.60 | 8.57 | 7.75 | 9.09 | 3.57 | 1.58 | 1.00 | 1.13 |

## Theoretical address-space test (Head only)

[Offset test](diagnostics/nestedslotboxmalloc/large-shared-memory.c) · [Runner](fanout-selection/run.py) · [Recorded trials](results.csv) under `question=theoretical-head-only`

**Theoretical test.** All capacities below describe logical offsets. No Body is mapped, reserved or accessed. The C allocator executes against a shared Head on a Core i9 with Ubuntu 22.04 and GCC 11.4. Each sparse run uses a 4 MiB pool plus 4,240 bytes of prefix through 512 slots or 6,288 at 1,024 slots. Its success establishes that this sparse shape fits that pool. A dense population of small objects can require far more metadata.

For fanout $N=2^b$ and depth $K$, the logical capacity is $B=8N^K$ bytes. With 64-bit byte counts the highest legal depth is $\lfloor 60/b\rfloor$. Rows are ordered by fanout. Each depth from 1 through the maximum has three trials for each of two index widths.

| Slots ↑ | Maximum depth | Largest logical Body | Passed trials |
|---:|---:|---:|---:|
| 16 | 15 | 8 EiB | 90/90 |
| 32 | 12 | 8 EiB | 72/72 |
| 64 | 10 | 8 EiB | 60/60 |
| 128 | 8 | 512 PiB | 48/48 |
| 256 | 7 | 512 PiB | 42/42 |
| 512 | 6 | 128 PiB | 36/36 |
| 1,024 | 6 | 8 EiB | 36/36 |

At each level process A holds the lower $N-1$ slots as one object and subdivides the highest slot until the final eight bytes are occupied. The $K+1$ disjoint objects cover the entire range. A further eight-byte request must fail. Process B releases the last object. Process C must recover exactly $B-8$, then repeats that release and allocation 32,768 times. After C drains the tree, A refills the root with two complementary objects. At 8 EiB the last start is 9,223,372,036,854,775,800. Offset zero is also checked.

For 64 slots the last four depths span 32 TiB, 2 PiB, 128 PiB and 8 EiB. The flat control would require $B/32$ bytes for its two dense masks alone, respectively 1 TiB, 64 TiB, 4 PiB and 256 PiB. These are arithmetic sizes. Only Nested Slot Boxes ran the offset test. The other adapters do not provide the same detached Head interface. No allocator ranking, memory bandwidth, device throughput or dense-capacity claim follows from these trials.

In the archive, `logical_body_bytes`, `head_bytes` and `highest_offset` are integer byte counts. Read them as integers to avoid losing the last eight bytes to floating-point rounding. `total_nanoseconds` covers only the successor's repeated metadata operations on a single path. Those times are excluded from all throughput tables.

## Head size for eight-byte objects

**Theoretical test and sizing model.** A minimum-size object occupies one eight-byte slot. A leaf covers $8N$ bytes, so a 64-slot leaf manages 512 bytes and can hold 64 such objects. It has two 64-bit mask words. The 16-byte pair belongs to a larger shared record. Counting one full record per object or per leaf would overestimate the Head.

The following sizes come from the two compiled layouts, ordered by signed index width at $N=64$. The [geometry table](../doc/n_analysis.csv) covers every fanout. A record can describe a parent or store a page of leaf pairs.

| Index width ↑ | Record size | Inline leaves | Pairs per extra record | Extra records for a full parent | Records per full level-two box |
|---:|---:|---:|---:|---:|---:|
| 32 bits | 384 B | 16 | 24 | 2 | 3 |
| 64 bits | 640 B | 32 | 40 | 1 | 2 |

For a signed index of $d$ bytes, the record size is $D=(d+2)N$. A level-two parent includes $I=d\min(N,64)/16$ inline leaves. The rest need $G=\lceil(N-I)/(4(d+2))\rceil$ additional records. A legal root of depth $K$ contains $N^K$ minimum-size objects in $N^{K-1}$ leaves. At $K=1$ the root needs one record. For $K\ge 2$ there are $M=N^{K-2}$ level-two parents. Counting those parents, their leaf pages and all ancestors gives

$$
P=\frac{M-1}{N-1}+M(1+G), \qquad
S=8\left\lceil\frac{P(D+h)}{8}\right\rceil, \qquad H=H_0+S.
$$

Here $P$ counts records, $S$ is the aligned record pool and $H_0$ is the fixed prefix from `nestedslotboxmalloc_metadata_size(0)`. For the block header $h$, try 2, 4 and 8 bytes in order. Select the first whose provisional capacity $\lfloor S/(D+2)\rfloor$ is below $2^{13}$, below $2^{29}$ or unrestricted, respectively. This follows `blocks_init_with_lock` in blockmalloc 0.2.2. The signed index admits $2^{8d-1}$ records including index zero. The calculation covers the final dense tree with no pending reclamation.

**Derived sizes for 64 slots, ordered by depth.** Head includes the current 4,240-byte Linux prefix. The denominator is Body bytes. Above 128 MiB the values are projections only. An index limit rules out this population, even if the sparse endpoint test succeeds.

| Depth ↑ | Logical Body | Records, 32-bit | Head, 32-bit | Head / Body | Records, 64-bit | Head, 64-bit | Head / Body |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 512 B | 1 | 4.523 KiB | 904.688% | 1 | 4.773 KiB | 954.688% |
| 2 | 32 KiB | 3 | 5.273 KiB | 16.479% | 2 | 5.398 KiB | 16.870% |
| 3 | 2 MiB | 193 | 76.898 KiB | 3.755% | 129 | 85.023 KiB | 4.152% |
| 4 | 128 MiB | 12,353 | 4.575 MiB | 3.574% | 8,257 | 5.075 MiB | 3.965% |
| 5 | 8 GiB | 790,593 | 292.544 MiB | 3.571% | 528,449 | 324.560 MiB | 3.962% |
| 6 | 512 GiB | 50,597,953 | 18.284 GiB | 3.571% | 33,820,737 | 20.285 GiB | 3.962% |
| 7 | 32 TiB | 3,238,268,993 | Index limit | — | 2,164,527,169 | 1.276 TiB | 3.986% |
| 8 | 2 PiB | 207,249,215,553 | Index limit | — | 138,529,738,817 | 81.643 TiB | 3.986% |
| 9 | 128 PiB | 13,263,949,795,393 | Index limit | — | 8,865,903,284,289 | 5.103 PiB | 3.986% |
| 10 | 8 EiB | 848,892,786,905,153 | Index limit | — | 567,417,810,194,497 | 326.571 PiB | 3.986% |

**Validation.** Every legal Body up to and including 128 MiB was filled through its Head, once for each of 48 combinations of fanout, depth and index type. All offsets were unique and eight-byte aligned. Each exact pool admitted one object per slot and refused an extra object. Reducing the pool by eight bytes prevented a full population in every case. At 128 MiB and 64 slots, the 32-bit layout required 4,792,968 pool bytes and held 16,777,216 objects. The smaller pool held 16,775,680. One missing page costs 24 leaves of 64 slots each. This test used no Body.

The archive records the index width, predicted record count, header width, aligned pool bytes and index feasibility under `record_index_bits`, `dense_records`, `dense_record_header_bytes`, `dense_pool_bytes` and `dense_indexable`. Only round one contains the additional full-population check, with `dense_head_bytes`, `dense_objects` and `short_pool_objects`. The recorded Head includes the width-dependent Linux prefix. Blank fields indicate that a dense check was not run. A zero for `dense_indexable` means that the predicted record count exceeds the chosen type.

## Reproduce the fanout study

From the repository root, stage dependencies as described in [Reproduce and verify](#reproduce-and-verify). Run in a fresh build directory. Each measurement writes its own staging file once. The standard process and thread comparisons used Ubuntu 22.04, an Intel Core i9-9900KF, GNU C and C++ 11.4, `-O3 -march=native -DNDEBUG` and Python 3.10. The timing data use the default 32-bit record indices. The theoretical action requires only the staged blockmalloc headers, a C11 compiler and Python. It also runs on macOS.

```sh
python3 benchmark/fanout-selection/run.py build
python3 benchmark/fanout-selection/run.py screen
python3 benchmark/fanout-selection/run.py pressure
python3 benchmark/fanout-selection/run.py wide
python3 benchmark/fanout-selection/run.py bitmap-replay
python3 benchmark/fanout-selection/run.py theoretical
python3 benchmark/fanout-selection/run.py archive
```

The archive command writes and checks `build/benchmark/results.csv`. To validate or summarize the tracked observations directly, run the following commands.

```sh
python3 benchmark/run.py check
python3 benchmark/fanout-selection/run.py report
```

Filter by `question=fanout-selection` for measured comparisons. The `experiment` field combines suite, workload and mode. Epoch zero is the excluded initial fill. Later epochs transfer a contiguous stripe to the next worker. In `time` mode the rate divides completed replacements by the sum of the intervals from first worker start to last worker finish in each replacement epoch. Each case has one separate payload check, seven timing runs, three latency runs and, for each box width, three counter runs. The seed is 50031. The runner records all scheduled outcomes, including failures and excluded runs. A failure in any mode suppresses the final rate. Calibration uses only verification and the first three timing runs.

## Concurrent replacement

[Rotating work across processes](process-handoff/README.md) measures six allocators at 1, 2, 4, 8 and 16 workers. Each epoch verifies, releases and replaces the previous worker's objects. At eight workers Nested Slot Boxes completed 5.149 million mixed replacements per second and Cxlalloc completed 7.251. Fixed 600-byte replacements gave 8.176 and 16.288 respectively. Separate trials measure individual allocation and release percentiles. A [controlled transfer](process-handoff/README.md#positions-and-allocation-rights) tests why a successor can miss available space. The [fixed-slab replay](process-handoff/README.md#fixed-slab-replay) holds slab membership constant and records 624 memory-limit trials and 24 address observations.

The earlier [shared regions under pressure study](process-handoff/README.md#shared-regions-under-pressure) compares boxes with 1, 2, 4, 8 and 16 independently locked Boost trees. At eight processes and 64 MiB of rotating mixed requests, boxes completed 5.945 million replacements per second against 3.569 for 16 trees. Boxes failed to grow to 112 MiB while all five tree configurations reached 128 MiB. Starting the tree search in the last released region narrowed the throughput gap.

## Repeated refill under a fixed budget

How much memory does the next writer need when a few objects from every batch stay live? Two producers alternate. A third process reads all live words, then releases the short-lived objects. All three stay alive. These are staged handoffs. See [parallel fresh batches](#allocation-through-release) for simultaneous workers and [offset reuse](#reuse-by-a-third-worker) for exact address matches.

Use the [peak charge plot](../doc/overleaf/extra/page-reuse.svg) for the independent 128 MiB budget series. The mixed batch contains 4,096 × 512, 3,456 × 600, 512 × 4,096 and 64 × 32,768 requested bytes.

At 32 MiB each layout has 24 trials. Rows descend by random completions, then prefix completions and name.

| Allocator | Random ↓ | Prefix |
| --- | ---: | ---: |
| Binary buddy | 24 | 24 |
| Boost sequential | 24 | 24 |
| Boost tree | 24 | 24 |
| Boxes | 24 | 24 |
| Cxlalloc | 0 | 24 |
| Lightning | 0 | 0 |

Mixed sizes, random survivors, seeds 301–312. Median nanoseconds per replacement in ascending order. The first time includes release, allocation and writing. The second adds verification. Coverage is cumulative payload pages through refill eight.

| Allocator | Time ↓ | Quartiles | With verification | Coverage MiB |
| --- | ---: | ---: | ---: | ---: |
| Boxes | 237.04 | [227.16, 240.56] | 359.90 | 14.69 |
| Cxlalloc | 299.30 | [289.69, 303.92] | 421.16 | 43.39 |
| Binary buddy | 372.03 | [360.75, 376.97] | 477.98 | 9.47 |
| Boost tree | 421.97 | [404.79, 437.01] | 514.75 | 8.27 |
| Lightning | 783.41 | [766.24, 790.53] | 899.55 | 14.81 |
| Boost sequential | 1,198.97 | [1,189.13, 1,221.99] | 1,278.05 | 8.13 |

### Evidence and replay

- Filter [results.csv](results.csv) by `question=shared-lifetime`. Use `experiment`, `allocator`, `request_bytes` (zero means mixed), `survival`, `seed`, `limit_mebibytes` and `round`. Blank limits mean uncapped. Round zero is the initial fill. A blank round records termination before any batch. The service status applies to the whole trial. `total_nanoseconds` sums the four original phases. Immediate rewrite is a separate column.
- `paired` covers 512, 600 and 4,096 bytes and mixed, two layouts, seeds 101–132. `six` covers those four workloads with random retention. `budget` measures mixed completion and peak charges. `rewrite` collects first-write and immediate-rewrite faults at 128 MiB for mixed and 4,096 bytes, both layouts, seeds 113–132. `macos` contains only the paired mixed random control from the Apple M4 port. It is preserved on Linux replay.
- The Ubuntu data and the M4 mixed random subset use allocator revision 05a7091 with blockmalloc 0.2.2.
- [The driver](shared-lifetime/main.cpp) regenerates the original forward shuffle from a 32-bit Mersenne Twister seed. [The study](shared-lifetime/study.py) checks fingerprints across implementations, separately regenerates the first 32 survivors out of 2,048 objects and compares the first 4,096-byte refill with the [slab model](../doc/overleaf/sections/03-model.tex). The original trials replayed saved indices. The consolidated runner generates them in the coordinator. Run the [reproduction commands](#reproduce-and-verify) to obtain a fresh sample.

## Earlier comparison workloads

The original two questions apply to eleven allocators. Seven allow another process to release a shared object. Four general-purpose heaps run as thread controls. Nested Slot Boxes participates in both groups with the same implementation. Read down a column within one group. Thread performance cannot establish cross-process performance.

## Allocation through release

Each sample starts a fresh executable. The controller creates all workers and waits for attachment. One group allocates the entire batch, then writes it. A disjoint group verifies every byte before releasing any object. There are no later allocations in the arena. An arrow separates the group sizes. At 16 → 16, 32 workers participate with at most 16 active in a phase.

Median million objects/s over twelve runs, with all four phases charged. Rows descend by the mixed 16-worker result in each mode. Each group of three columns varies the worker count.

**Separate processes**

| Allocator | Mixed 1 | 8 | 16 ↓ | 23 B 1 | 8 | 16 | 600 B 1 | 8 | 16 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Cxlalloc | 2.555 | 9.979 | 9.921 | 17.306 | 32.305 | 39.524 | 3.466 | 12.888 | 12.008 |
| Nested Slot Boxes | 1.962 | 4.198 | 4.850 | 7.088 | 12.414 | 14.488 | 2.005 | 5.911 | 6.144 |
| nOS-V | 1.769 | 2.606 | 1.256 | 17.897 | 18.364 | 11.115 | 2.009 | 6.352 | 6.041 |
| Binary buddy | 1.504 | 0.902 | 0.721 | 3.915 | 1.235 | 0.968 | 1.671 | 1.026 | 0.804 |
| Lightning | 0.617 | 0.647 | 0.614 | 1.025 | 0.943 | 0.881 | 0.774 | 0.726 | 0.719 |
| Boost tree | 1.891 | 0.597 | 0.567 | 7.714 | 0.895 | 0.723 | 2.375 | 0.556 | 0.556 |
| Boost sequential | 2.261 | 0.871 | 0.486 | 15.558 | 2.406 | 1.894 | 2.892 | 0.903 | 0.532 |

**Threads in one process**

| Allocator | Mixed 1 | 8 | 16 ↓ | 23 B 1 | 8 | 16 | 600 B 1 | 8 | 16 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| jemalloc | 2.634 | 10.443 | 10.102 | 14.125 | 48.597 | 38.518 | 4.032 | 14.951 | 14.156 |
| Nested Slot Boxes | 2.065 | 4.741 | 5.270 | 7.139 | 12.815 | 15.336 | 2.066 | 5.961 | 6.084 |
| TCMalloc | 3.044 | 5.709 | 4.184 | 21.262 | 7.782 | 6.383 | 3.476 | 3.921 | 3.658 |
| glibc malloc | 2.177 | 4.128 | 3.007 | 16.441 | 56.863 | 37.518 | 2.718 | 5.859 | 4.517 |
| mimalloc | 4.711 | 5.141 | 2.120 | 24.563 | 36.934 | 35.392 | 6.343 | 7.078 | 3.176 |

## Key and value cache tensor bodies

One allocation represents **one attention cache tensor for one layer and one sequence**. K means key and V means value. Each element uses two bytes in the bfloat16 format. The [size array](run.py) models contiguous, unsharded storage. It excludes tensor headers, indexer buffers, recurrent state and temporary activations.

**Qwen4-35B-A3B** has ten sparse attention layers and thirty linear attention layers. The sparse layers [cache K and V separately](https://github.com/huggingface/transformers/blob/7244d1e8328506e650b7d40a28312dcf29d77594/src/transformers/models/qwen4_moe/modeling_qwen4_moe.py#L1399-L1452). Each [tensor](https://modelscope.cn/models/Qwen/Qwen4-35B-A3B/resolve/master/config.json) has shape `[1, 2, T, 256]` for `T` cached tokens. Two heads × 256 elements × 2 bytes gives **1,024 bytes per token for K and another 1,024 for V**. A 4,096-token layer therefore makes two 4 MiB requests. The linear layers use recurrent state and contribute no entries to this test.

**DeepSeek-V4-Flash** uses the [same cached vector](https://modelscope.cn/models/deepseek-ai/DeepSeek-V4-Flash/resolve/master/inference/kernel.py) for both attention scores and the weighted sum of values. The [reference implementation](https://modelscope.cn/models/deepseek-ai/DeepSeek-V4-Flash/resolve/master/inference/model.py) reserves one tensor of shape `[1, positions, 512]` in the [inference default precision](https://modelscope.cn/models/deepseek-ai/DeepSeek-V4-Flash/resolve/master/inference/generate.py). Here `T` is the configured sequence capacity. All 43 [main layers](https://modelscope.cn/models/deepseek-ai/DeepSeek-V4-Flash/resolve/master/inference/config.json) reserve a 128-position sliding window. Two use only that window (131,072 bytes), 21 append `floor(T / 4)` compressed positions and 20 append `floor(T / 128)`. The window and compressed positions share one allocation.

### Requested bytes per tensor, ordered by token count

| Tokens ↑ | Qwen4 K | Qwen4 V | DeepSeek shared K/V, 4:1 | DeepSeek shared K/V, 128:1 |
|---:|---:|---:|---:|---:|
| 128 | 131,072 | 131,072 | 163,840 | 132,096 |
| 256 | 262,144 | 262,144 | 196,608 | 133,120 |
| 512 | 524,288 | 524,288 | 262,144 | 135,168 |
| 1,024 | 1,048,576 | 1,048,576 | 393,216 | 139,264 |
| 2,048 | 2,097,152 | 2,097,152 | 655,360 | 147,456 |
| 4,096 | 4,194,304 | 4,194,304 | 1,179,648 | 163,840 |
| 8,192 | 8,388,608 | 8,388,608 | 2,228,224 | 196,608 |
| 16,384 | 16,777,216 | 16,777,216 | 4,325,376 | 262,144 |
| 32,768 | 33,554,432 | 33,554,432 | 8,519,680 | 393,216 |
| 65,536 | 67,108,864 | 67,108,864 | 16,908,288 | 655,360 |
| 131,072 | 134,217,728 | 134,217,728 | 33,685,504 | 1,179,648 |
| 262,144 | 268,435,456 | 268,435,456 | 67,239,936 | 2,228,224 |
| 524,288 | 536,870,912 | 536,870,912 | 134,348,800 | 4,325,376 |
| 1,048,576 | 1,073,741,824 | 1,073,741,824 | 268,566,528 | 8,519,680 |

The sweep varies the configured token capacity, including the DeepSeek reference default of 4,096. It also includes Qwen4 slices of 1, 16, 32 and 64 tokens. Equal byte counts share a benchmark case. Separate K and V tensors of the same size therefore appear once in the size array. The model shapes supply request lengths for synthetic payloads. The benchmark does not execute inference.

The 36 distinct lengths each run once per supported allocator with one producer and one consumer. A batch contains at most 32,768 objects and up to 128 MiB of requested data, or one object if it is larger. Six shared allocators cover all lengths. The [nOS-V slab allocator](https://github.com/bsc-pm/nos-v/blob/f6ac6d3eb64b8fb73b8e76fc22ad609c48831d37/src/include/memory/slab.h) covers the 15 lengths up to 512 KiB. All 231 observations passed allocation, full writes, cross-process verification and release. The Ubuntu host had a prior memory discrepancy. An independent macOS check verified all 36 lengths with Nested Slot Boxes, including simultaneously live Qwen4 K and V allocations. Single runs establish coverage only. See [capacity by allocator](cxlalloc-vs-nestedslotboxmalloc.md#key-and-value-cache-capacity).

## Reuse by a third worker

This untimed test counts matching starting positions during one refill. Each sample uses three distinct workers on logical processors 0, 1 and 2. They stay alive through cleanup.

1. The first worker allocates and fills 32,768 equal-sized objects.
2. The second verifies every byte. It releases all objects, or keeps every 64th or every eighth object starting at index zero.
3. The third allocates one replacement for every release. It holds every replacement live, writes distinct markers and verifies the survivors and replacements. We count matches between released and replacement offsets or, within a process heap, addresses.

The three columns request **32,768**, **32,256** and **28,672** replacements. Cells give median matching counts over three runs. Parentheses give the minimum and maximum when they differ. All requests succeeded. A low count says nothing by itself about leaks, resident memory or how long reuse takes.

Median matching starts over three repeats. Rows descend by the one-in-64 retention result, with ties by name.

### 23 bytes

**Separate processes**

| Allocator | None kept | Keep 1 in 64 ↓ | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| Binary buddy | 32,768 | 32,256 | 28,672 |
| Boost sequential | 32,768 | 32,256 | 28,672 |
| Boost tree | 32,768 | 32,256 | 28,672 |
| Lightning | 32,768 | 32,256 | 28,672 |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| nOS-V | 32,768 | 32,256 | 28,672 |
| Cxlalloc | 32,760 | 0 | 0 |

**Threads in one process**

| Allocator | None kept | Keep 1 in 64 ↓ | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| TCMalloc | 4,128 | 32,246 | 28,662 |
| mimalloc | 28,518 | 28,070 | 24,961 |
| glibc malloc | 0 | 0 | 0 |
| jemalloc | 0 | 0 | 0 |

### 600 bytes

**Separate processes**

| Allocator | None kept | Keep 1 in 64 ↓ | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| Binary buddy | 32,768 | 32,256 | 28,672 |
| Boost sequential | 32,768 | 32,256 | 28,672 |
| Boost tree | 32,768 | 32,256 | 28,672 |
| Lightning | 32,768 | 32,256 | 28,672 |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| nOS-V | 32,768 | 32,256 | 28,672 |
| Cxlalloc | 32,724 | 5,076 | 0 |

**Threads in one process**

| Allocator | None kept | Keep 1 in 64 ↓ | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| TCMalloc | 31,952 | 32,256 | 28,672 |
| mimalloc | 32,542 | 32,033 | 28,474 |
| glibc malloc | 0 | 0 | 0 |
| jemalloc | 0 | 0 | 0 |

## Fresh-batch and offset-reuse protocol

The two-level layout is `benchmark/<question>/<allocator>/`. [Allocation through release](allocation-through-release/main.cpp) and [released offset reuse](released-offset-reuse/main.cpp) each define one workload. Each second-level directory selects an adapter. Relative links let the refill experiment use exactly the same allocator code. Both questions share [worker creation, synchronization and byte checks](common/workload.hpp). The two Boost algorithms share the [Boost.Interprocess adapter](common/boost-interprocess.hpp). The four general-purpose heaps share the [process heap adapter](common/process-heap.hpp).

- The controller generates a mixed sequence once per observation with 32-bit xorshift, seed 123456789 and shifts left 13, right 17 and left 5. Each output modulo 13 indexes 8, 23, 64, 128, 256, 504, 505, 512, 513, 600, 1024, 2048 and 4096 bytes, in that order. The other repeated patterns request 23 or 600 bytes throughout. Key and value cache sizes run separately.
- Each producer and the corresponding consumer cover the same consecutive index range. Producer index `i` runs on logical processor `i` and consumer index `i` on `(i + 1) % 16`. A 64-bit offset identifies one shared object. The first four bytes store the object identifier and the remaining bytes contain its low byte. Allocation-through-release identifiers start at one so that even a single large object receives a nonzero pattern.
- In the cache tensor run, each worker has 7 TiB of reserved virtual address space with explicit page population disabled. Cxlalloc makes its own reservations. The other shared allocators inherit a reservation from the parent. The 8 GiB arena size is unchanged. The original timing and reuse rows predate the reservation and chunked verification changes.
- The controller uses a monotonic clock across the two barriers of each phase. No measured arena is warmed up. Timing includes page faults, offset conversion and synchronization. It excludes worker creation, attachment and teardown. Allocator order rotates one position per round. The timing schedule also rotates group sizes and requests.
- The test host ran Ubuntu 22.04.5 on Linux 6.8.0-149-generic with an Intel Core i9-9900KF, eight physical cores and sixteen logical processors. GNU C and C++ 11.4.0 use `-O3 -march=native -DNDEBUG`. Cxlalloc uses Rust 1.88.0 and its release profile. All shared tests use local coherent memory.
- Each shared implementation receives an **8 GiB** range or initial heap argument. Per-processor 2 MiB pages across the mixed size classes in nOS-V can exceed 128 MiB. The next legal nested Body size is 8 GiB. The test does not fill this range or equalize resident memory. Thread-only heaps follow their native growth policy.

| Implementation ↑ | Storage and synchronization |
| --- | --- |
| Binary buddy | External metadata, eight-byte unit, inherited address and process-shared mutex. |
| Boost.Interprocess 1.74.0 | Tree best fit and sequential fit use managed external buffers, segment handles and process-shared locks. Metadata shares the range. |
| Cxlalloc | Shared-memory backend, distinct worker identities and default recovery. Other mappings can grow. Only the standalone recovery executable is excluded from the source workspace. |
| General-purpose controls | glibc 2.35, gperftools TCMalloc 2.9.1, Microsoft mimalloc 3.7.2 and jemalloc 5.2.1. |
| Lightning | Extracted allocator with a shared lock and undo logs. The range follows the store header. The table has 65,536 entries. Two corrections limit initialization to 40 free-list heads and avoid forming a pointer from a negative index. |
| Nested Slot Boxes | Separate Body and Head with a 4 MiB record pool plus prefix. One lock bit per box. |
| [nOS-V](https://github.com/bsc-pm/nos-v/tree/f6ac6d3eb64b8fb73b8e76fc22ad609c48831d37/src/memory) | The original page and slab sources run on an inherited mapping. Each worker uses its pinned processor's bucket and supplies the original length on release. Scheduler and instrumentation are excluded. |

## Reproduce and verify

Run from a clean checkout on Ubuntu 22.04 x86-64 with logical processors 0–15 available, shared memory mounted at `/dev/shm`, GNU C and C++, CMake, Python 3.10, curl, Git, GitHub CLI, jq and Rust 1.88.0 through rustup. Preserve symbolic links when copying the checkout. The dependency script uses the Ubuntu archive and pinned source revisions. It creates a fresh build directory without installing packages system-wide.

```bash
./ci/deps.sh
bash benchmark/prepare.sh
python3 benchmark/run.py build
python3 benchmark/run.py measure
python3 benchmark/run.py check
```

The lifetime runs require a user systemd manager with delegated cgroup v2 memory accounting, `memory.peak` and swap control. They intentionally exercise group limits. Run the setup commands once. Add `--lifetime-only` to both `build` and `measure` to repeat only this study, preserving the original workloads and macOS control. Use `--handoff-only` for concurrent replacement. Measurement checks the entire output before replacing `build/benchmark/results.csv`. Every measurement preserves both research archives. The checker verifies the SHA-256 digest of each archive. The tracked archive stays unchanged.

Run `python3 benchmark/run.py check` or `python3 benchmark/run.py report` on the tracked archive without building any dependencies. The checker verifies schedules, coverage, timing sums and shared survivor sets. The report prints group peaks per round, first-refill matches, refill quartiles, paired savings and rewrite diagnostics. Its timing vectors contain refill, checked refill, touched MiB, release, allocation and write, in that order. The rewrite vectors contain first write, repeat write and the two minor-fault totals. The final section lists handoff throughput and median trial call percentiles by size and worker count, highest rate first.

The original portion contains 1,296 repeated timing observations, 216 refill observations and 231 key and value cache observations. Group rows by question, execution mode, allocator, worker count, request size and retention stride. Zero request bytes denotes the mixed trace, zero stride releases all objects and blank fields are inapplicable. For the repeated timing rows with request sizes 0, 23 or 600 compute `1000 × objects / total_nanoseconds`. Sort the twelve rates and take the median of each half for the quartiles. The refill fraction is `reused_positions / replacements`.

## Earlier experiments

The [snapshot at 953d2d0](https://github.com/array2d/nestedslotboxmalloc/tree/953d2d0d2f3cb4c0d4ad2a63afe0916ec454b3ea/benchmark) preserves all nine previous CSV files, their original drivers and reproduction instructions. Their work units and timers differ from this campaign. They are excluded from the current rankings. The [standalone diagnostics](diagnostics/) remain available for development, including the 8 GiB integrity workload.

# Who can reuse the previous worker's space?

[Driver](main.cpp) · [Schedule and validation](run.py) · [Recorded trials](../results.csv) · [Model](../../doc/overleaf/sections/03-model.tex) · [Evaluation](../../doc/overleaf/sections/07-evaluation.tex)

A worker takes the next stripe, verifies the bytes, releases each object and fills its replacement. The local rerun uses the current grouped starting offsets and blockmalloc 0.2.2.

## Concurrent replacement

Rates in million replacements/s divide 16,384 replacements by median elapsed time over six trials. Rows descend by eight-worker rate.

### Mixed sizes

| Allocator | 1 | 2 | 4 | 8 ↓ | 16 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cxlalloc | 3.345 | 3.563 | 5.150 | 7.251 | 4.570 |
| Boxes | 1.611 | 2.360 | 3.719 | 5.149 | 6.209 |
| Lightning | 2.718 | 2.350 | 2.068 | 1.679 | 1.389 |
| Boost tree | 2.200 | 1.687 | 1.338 | 1.032 | 0.725 |
| Binary buddy | 1.017 | 0.741 | 0.788 | 0.825 | 0.659 |
| Boost sequential | 3.491 | 1.412 | 0.823 | 0.672 | 0.419 |

### Fixed 600-byte objects

| Allocator | 1 | 2 | 4 | 8 ↓ | 16 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cxlalloc | 4.206 | 7.947 | 12.528 | 16.288 | 10.449 |
| Boxes | 2.566 | 4.023 | 5.978 | 8.176 | 7.497 |
| Boost sequential | 3.454 | 5.808 | 3.710 | 2.669 | 1.951 |
| Lightning | 3.585 | 3.456 | 3.045 | 2.418 | 2.083 |
| Boost tree | 2.648 | 1.860 | 1.513 | 1.173 | 0.807 |
| Binary buddy | 1.433 | 0.839 | 0.910 | 0.870 | 0.597 |

### Time inside each call

Eight workers, mixed sizes. Median of six trial percentiles in nanoseconds, ordered by increasing allocation 99th percentile. Each percentile uses separate runs.

| Allocator | Allocate 50th | 99th ↑ | 99.9th | Release 50th | 99th | 99.9th |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Cxlalloc | 32.5 | 94.5 | 1,277.5 | 78.5 | 170 | 388 |
| Boxes | 260.5 | 1,779 | 3,901 | 153.5 | 395.5 | 618 |
| Binary buddy | 2,193 | 20,548.5 | 33,330 | 2,023 | 21,158 | 38,768.5 |
| Boost tree | 1,720.5 | 21,055.5 | 51,591 | 1,782.5 | 21,193.5 | 55,634.5 |
| Boost sequential | 1,665.5 | 36,193 | 68,313 | 1,868.5 | 38,119.5 | 72,620.5 |
| Lightning | 65 | 52,458.5 | 156,906 | 77.5 | 104,584 | 209,178 |

## Protocol and reproduction

Use the [common setup](../README.md#reproduce-and-verify) and the same [six adapters](../shared-lifetime/). The host ran Ubuntu 22.04.5 on an Intel Core i9-9900KF with Linux 6.8.0-149, 4 KiB pages, GNU C and C++ 11.4 at `-O3 -march=native -DNDEBUG` and the Cxlalloc release library at `eba659a2`. Each service uses a fresh 512 MiB memory control group without swap and the same 128 MiB range or initial heap argument. Cxlalloc controls its own mappings. The library runs on local coherent shared memory. No test uses a physical Compute Express Link device.

```bash
python3 benchmark/run.py build --handoff-only
python3 benchmark/run.py measure --handoff-only
python3 benchmark/run.py check
python3 benchmark/run.py report
```

The first two commands rebuild the drivers and write a validated archive to `build/benchmark/results.csv`. The last two read the checked-in archive. Select `question=process-handoff`. The 360 cases each yield four rows from two executions. The `elapsed` row records whole epochs. The `median`, `percentile-99` and `percentile-99.9` rows share a second execution and its peak. They are three statistics from the same samples. The runner rotates the order of allocators and alternates which execution goes first. A service error stops the run before the output replaces the prior archive.

The driver pins workers to logical processors starting at zero. It partitions 2,048 positions equally. Position sizes repeat 23, 64, 128, 256, 600, 1,024, 2,312 and 4,096 bytes for `request_bytes=0`. Each position retains its size. After the initial fill, each worker advances one stripe per epoch. The coordinator checks for overlapping requested intervals between epochs and waits for all children after the final drain. Elapsed time sums eight intervals from the earliest start to the latest finish. It excludes initial fill, coordinator checks, final drain and process setup.

## Positions and allocation rights

A separate research experiment replays SQLite memory callbacks with three externally assigned processes. The producer fills the table. A second worker performs the first deletion. Both stop after a controlled transfer. The third worker handles the remaining replacements and drain. The prototype can restore exact free positions to the first worker's bitmap, transfer linked slabs to the successor, do both or do neither. These changes require a quiescent handoff and cooperation from the predecessors. They do not describe a public Cxlalloc option.

**Sorted by smallest tested limit with six of six completions, then median peak at 192 MiB, both ascending.** All limits and peaks are in MiB. The lower column reports completions one MiB below the displayed limit. The last two columns come from separate observations and count only old positions in the selected cohort and all newly touched payload pages, respectively.

| Policy | Limit ↑ | Lower | At 32 | Peak | Positions reused | New pages |
|---|---:|---:|---:|---:|---:|---:|
| Boost tree best fit | 21 | 5/6 | 6/6 | 20.43 | — | — |
| Nested Slot Boxes | 22 | 0/6 | 6/6 | 21.60 | — | — |
| Cxlalloc, both | 27 | 0/6 | 6/6 | 26.98 | 2,578 | 100 |
| Cxlalloc, neither | 39 | 0/6 | 0/6 | 38.54 | 0 | 3,051 |
| Cxlalloc, original | 39 | 0/6 | 0/6 | 38.63 | — | — |
| Cxlalloc, rights only | 39 | 5/6 | 0/6 | 38.67 | 0 | 3,016 |
| Cxlalloc, positions only | 39 | 0/6 | 0/6 | 38.70 | 0 | 3,051 |

All 2,578 candidates were 2,312-byte requests in a 4,096-byte class. All twelve instrumented trials agreed on the 15,068 pre-transfer allocation offsets. The joint intervention reused 5,960,272 distinct bytes of old payload. This closes 12 of the observed 18 MiB gap to the tree under the six-completion criterion. It leaves 6 MiB unexplained. A page here is a 4 KiB interval of offsets. Its presence does not establish physical residency. The [paper](../../doc/overleaf/sections/06-implementation.tex) distinguishes these measurements from the public concurrent runner. The experimental Rust build, trace and 252 budget trials are held separately from the checked-in archive.

## Fixed-slab replay

The first transfer above moved 23 slabs when positions were hidden and 49 after restoration. To keep membership constant, we captured the sets before changing the experimental Cxlalloc bitmap. We used the same SQLite trace and stopped both predecessors before the successor began. See [the protocol](../../doc/overleaf/sections/06-implementation.tex) and [Table 1](../../doc/overleaf/sections/07-evaluation.tex).

1. Identify the 28 target slabs by heap and index. They contain all 2,578 selected holes. Two already occur on the predecessors' lists. The 21 other listed slabs form a disjoint set.
2. With all application allocation calls paused, optionally restore the selected bits, reconcile remote counts and relink newly available slabs.
3. Rebuild the sized lists in identifier order. Transfer the target set, the other set, both or neither. Assign ownership even when no bits are visible. Only slabs with visible space enter the lists. Check ownership at all selected positions.
4. After both predecessors stop, replay 120,797 allocations in the successor. Record page intervals separately from the memory-limit trials.

**Sorted by the lowest tested limit with six completions, then median peak at 192 MiB, both ascending.** Limits and peaks use MiB. The 38 MiB column shows how often an adjacent limit succeeded. All configurations completed six runs at 39 MiB.

| Restored positions | Slabs transferred | Limit ↑ | Peak ↑ | Completed at 38 | Reused positions | New pages |
|---|---|---:|---:|---:|---:|---:|
| Yes | All 49 | 27 | 27.20 | 6/6 | 2,578 | 100 |
| Yes | Targets | 27 | 27.35 | 6/6 | 2,578 | 106 |
| Yes | Others | 39 | 38.14 | 5/6 | 0 | 2,917 |
| No | Others | 39 | 38.20 | 4/6 | 0 | 2,917 |
| No | All 49 | 39 | 38.58 | 5/6 | 0 | 3,016 |
| Yes | None | 39 | 38.70 | 0/6 | 0 | 3,051 |
| No | None | 39 | 38.77 | 0/6 | 0 | 3,051 |
| No | Targets | 39 | 38.92 | 0/6 | 0 | 3,150 |

All 24 instrumented trials agreed on the offsets and slab identifiers of the first 15,068 allocations. For the same 49 slabs, restoration avoided 2,818 first touches in slabs with no prior payload and 98 in target slabs. The remaining 99 new pages in previously touched slabs outside the two sets did not change. Reusing a position changes later placement decisions. The 12 MiB budget difference includes these effects and control-group charges. All selected holes came from one size class, so the result cannot establish a gain across sizes.

Select `question=fixed-slab-handoff` in [results.csv](../results.csv). The three parts of `experiment` give the observation type (`budget` or `offsets`), position state (`restored` or `unrestored`) and transfer set (`none`, `targets`, `others` or `all`). Each setting has six budget trials per limit at 24–29, 32, 36–40 and 192 MiB. Of 624 trials, 242 completed and 382 ended in a control-group memory kill. Killed services have no reported peak. Compute the peak column from successful budget trials at 192 MiB only.

Each setting also has three instrumented trials at 192 MiB. Here `objects` counts selected holes, `replacements` counts successor requests, `reused_positions` counts distinct selected positions used again, `payload_bytes` counts distinct old payload bytes covered and `touched_bytes` counts newly touched 4 KiB page intervals in bytes. The public runner preserves this archive. Repeating the intervention requires the separate experimental library and trace driver.

## Shared regions under pressure

Can several ordinary trees offer the same parallelism when every process can claim free space? We divided the same shared budget among 1, 2, 4, 8 or 16 independent Boost.Interprocess best-fit trees. Each tree has a process-shared lock. No worker owns a region. This comparison tests a particular tree implementation and placement policy. It cannot isolate the cost of recursion from the choice of index or synchronization primitives.

### Changing the size at every replacement

Eight processes take turns replacing groups of eight objects. Each moves the size sequence by one position per epoch. The histogram stays constant. The table shows millions of verified replacements per second, **sorted by the 64 MiB column descending**. The first column uses 2,048 objects. Later columns give targets in MiB of requested live data. Each cell requires five complete timing runs. A failed growth step ends that run.

| Allocator | 2,048 objects | 32 | 64 ↓ | 80 | 96 | 112 | 120 | 128 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Nested Slot Boxes | 9.226 | 6.171 | 5.945 | 6.157 | 5.971 | Failed | — | — |
| Boost, 16 regions | 3.946 | 3.571 | 3.569 | 3.783 | 3.799 | 3.812 | 3.868 | 3.880 |
| Boost, 8 regions | 3.070 | 2.794 | 2.794 | 2.932 | 2.835 | 3.015 | 3.060 | 3.065 |
| Boost, 4 regions | 2.238 | 2.037 | 2.031 | 2.154 | 2.169 | 2.170 | 2.216 | 2.231 |
| Boost, 2 regions | 1.552 | 1.333 | 1.343 | 1.438 | 1.466 | 1.475 | 1.490 | 1.490 |
| Boost, 1 region | 1.001 | 0.827 | 0.834 | 0.932 | 0.954 | 0.964 | 0.997 | 1.007 |

At the 64 MiB target, one worker completed 1.309 million replacements per second with boxes and 1.612 with 16 trees. Eight workers reversed that ordering. In three separate instrumented runs at eight workers, median trial 99th percentiles for allocation and release were 11,170 and 280 ns for boxes, versus 5,804 and 5,911 ns for 16 trees. Higher throughput coexisted with slower tail allocations. Keeping the same sizes at each position lowered the corresponding allocation percentile for boxes to 212 ns.

### Starting in the last released region

In the main experiment the tree search starts at a hash of the public allocation ordinal and wraps around all regions. Boxes already retain the offset of the latest release in a shared access record. After the first measurements we repeated the comparison with a tree search starting in the region of the just-released object. Initial growth kept the hashed start. We reran boxes in the same experiment. Each value is the median of five eight-process rates at 64 MiB, in millions of replacements per second. Rows follow **the box rate descending**.

| Sequence | Nested Slot Boxes ↓ | Boost, 16 regions | Boost, 8 regions | Boxes / 16 regions |
|---|---:|---:|---:|---:|
| Fixed 600 | 12.398 | 8.437 | 6.087 | 1.47× |
| Stable mixed | 9.399 | 6.579 | 4.977 | 1.43× |
| Boundary rotation | 7.682 | 5.138 | 3.865 | 1.50× |
| Mixed rotation | 5.973 | 3.913 | 2.962 | 1.53× |
| Variable rotation | 3.810 | 2.487 | 1.948 | 1.53× |

### How much fits before the first failure?

A producer fills roughly 64 MiB of requests. A second process releases three quarters of the objects. Both stay alive outside the allocator as a third process continues allocating until the first unsatisfied request. The table keeps the first eight objects in each group of 32. The archive also includes prefix retention. Values are requested MiB at the first failure, **sorted by box capacity descending**. The last column caps the entire tree budget at 128 MiB.

| Sequence | Nested Slot Boxes ↓ | Boost, 16 regions | Boost, 16 regions at 128 MiB |
|---|---:|---:|---:|
| Mixed | 116.26 | 130.80 | 126.84 |
| Variable | 112.48 | 131.18 | 127.19 |
| Fixed 504 | 110.25 | 129.93 | 125.99 |
| Boundary | 95.56 | 127.27 | 123.35 |
| Fixed 600 | 75.00 | 130.26 | 126.31 |

Boxes rounded each 600-byte request to 1,024 bytes and filled all 128 MiB of data at 75 MiB of requests. With 504-byte requests the metadata pool instead reached its limit of 10,810 records. Mixed requests failed on a 4,096-byte allocation with 4,161 records in use. Free bytes in different boxes cannot form one run. This is a first failure for one sequence, not an upper bound for every sequence.

### Measurement and archive

The same Ubuntu host and compiler settings as above were used with Boost 1.74, 8-byte minimum alignment, no page population and no private free-space caches. The shared budget is 128 MiB of data plus a 4 MiB record pool and 2,192 bytes of fixed metadata. The primary trees can use this entire budget, with each equal region rounded down to an 8-byte boundary. A block cannot span regions. The largest request here is 4,096 bytes. The driver and its verification buffers are outside this budget.

The mixed sequence is the eight sizes above. Boundary requests are 503, 504, 505, 511, 512, 513, 514 and 1,025 bytes. Variable sizes are 8 plus the SplitMix64 output for index plus 1,234,567 modulo 4,089. Growth rounds the object count up to a multiple of 64. Workers on distinct physical cores process every live object at least once per stage, repeating whole epochs until at least 32,768 replacements have run. The time spans the earliest start to the latest finish in each epoch and includes verification, release, allocation and writing. The driver checks live intervals and contents after each stage and drains the remaining objects even after failure.

Select `question=shared-region-pressure` in [results.csv](../results.csv). The 350 capacity endpoints use `capacity-{counted|elapsed|equal-body}-{sequence}-{regions}`. The status records the failed request length in bytes. The main four sequences have one counted run and five timing runs per retention pattern and allocator. Fixed 504 is a capacity diagnostic. Each tree also has one 128 MiB control per sequence and retention pattern. The 2,502 parallel stage records use `{ordinal|previous}-{elapsed|latency}-{sequence}-{regions}-{target}`. Zero regions identifies boxes and target zero identifies the initial 2,048 objects. For complete stages, divide `replacements` by `total_nanoseconds` and multiply by 1,000 for millions per second. Latency rows contain per-trial 99th percentiles. The one-worker control has three timing runs. The archive retains growth and replacement failures. The public runner preserves the observations. Separate research drivers collected them.

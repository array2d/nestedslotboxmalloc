# Who can reuse the previous worker's space?

[Driver](main.cpp) · [Schedule and validation](run.py) · [Recorded trials](../results.csv) · [Model](../../doc/overleaf/sections/03-model.tex) · [Evaluation](../../doc/overleaf/sections/07-evaluation.tex)

A worker takes the next stripe of objects, checks every requested byte, frees the old objects and installs replacements. At eight workers, Nested Slot Boxes led on the mixed sequence and Cxlalloc led on fixed 600-byte objects. Faster individual calls did not always yield faster replacement. First writes, reading the old data and delays between workers all affect throughput.

## Concurrent replacement

Each row gives millions of verified replacements per second. Both tables are sorted by **eight workers, descending**. Each cell divides 16,384 replacements by the median elapsed time across six fresh services. A single worker is a local control. Sixteen workers share eight physical cores.

### Mixed sizes

| Allocator | 1 | 2 | 4 | 8 ↓ | 16 |
|---|---:|---:|---:|---:|---:|
| Nested Slot Boxes | 2.487 | 4.665 | 6.298 | 9.248 | 7.044 |
| Cxlalloc | 2.833 | 3.775 | 4.617 | 7.529 | 5.558 |
| Lightning | 2.651 | 2.385 | 2.019 | 1.331 | 1.074 |
| Binary buddy | 0.930 | 0.797 | 0.833 | 0.873 | 0.510 |
| Boost sequential fit | 2.963 | 1.483 | 0.868 | 0.664 | 0.505 |
| Boost tree best fit | 2.234 | 1.963 | 1.338 | 0.479 | 0.643 |

At eight workers, the six runs ranged from 1.602 to 9.841 for Nested Slot Boxes and 7.024 to 7.863 for Cxlalloc. Their median group peaks were 5.71 and 15.91 MiB. The ordering of medians does not imply a win in every run.

### Fixed 600-byte objects

| Allocator | 1 | 2 | 4 | 8 ↓ | 16 |
|---|---:|---:|---:|---:|---:|
| Cxlalloc | 4.414 | 7.547 | 12.255 | 14.884 | 8.004 |
| Nested Slot Boxes | 3.664 | 5.039 | 9.612 | 11.467 | 7.567 |
| Lightning | 3.593 | 3.485 | 2.579 | 2.381 | 1.487 |
| Boost sequential fit | 5.259 | 5.053 | 3.329 | 2.018 | 1.124 |
| Boost tree best fit | 2.221 | 1.679 | 1.431 | 1.125 | 0.498 |
| Binary buddy | 1.447 | 0.892 | 0.927 | 0.868 | 0.522 |

### Time inside each call

Eight workers, mixed sizes, nanoseconds. Rows follow **allocation 99th percentile, ascending**. A separate service measures each call. Each cell is the median of six nearest-rank percentiles, each computed over 16,384 operations. These measurements include clock overhead and exclude payload verification and writes.

| Allocator | Allocate 50th | 99th ↑ | 99.9th | Release 50th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| Cxlalloc | 32 | 93 | 1,124 | 79.5 | 166 | 388.5 |
| Nested Slot Boxes | 96 | 292.5 | 761.5 | 103 | 281 | 520 |
| Binary buddy | 2,144 | 21,364.5 | 33,578.5 | 2,556 | 21,774 | 36,055 |
| Boost tree best fit | 2,025.5 | 22,646 | 54,908 | 1,985.5 | 22,960 | 59,687 |
| Boost sequential fit | 1,568.5 | 44,004.5 | 79,775.5 | 1,844 | 46,751 | 85,148 |
| Lightning | 100 | 53,241 | 178,471 | 126.5 | 106,255 | 220,677.5 |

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

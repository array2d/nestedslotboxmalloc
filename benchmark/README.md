# Allocation, release and reuse

[All observations](results.csv) · [Runner](run.py) · [Dependency build](prepare.sh) · [Experimental design](../doc/overleaf/sections/04-experimental-design.tex) · [Evaluation](../doc/overleaf/sections/05-evaluation.tex)

The same two questions apply to eleven allocators. Seven allow another process to release a shared object. Four general-purpose heaps run as thread controls. Nested Slot Boxes participates in both groups with the same implementation. Read down a column within one group. Thread performance cannot establish cross-process performance.

## Allocation through release

Each sample starts a fresh executable. The controller creates all workers and waits for attachment. One group allocates the entire batch, then writes it. A disjoint group verifies every byte before releasing any object. There are no later allocations in the arena. An arrow separates the group sizes. At 16 → 16, 32 workers participate with at most 16 active in a phase.

All throughput tables report **millions of objects per second** as median (lower–upper quartile) over twelve runs. All four phases count toward a completed object.

### Shared processes

| Allocator | Mixed, 1 → 1 | Mixed, 16 → 16 | 600 bytes, 1 → 1 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 2.174 (2.159–2.198) | 5.521 (5.057–5.960) | 2.176 (2.137–2.186) |
| Binary buddy | 1.528 (1.518–1.540) | 0.794 (0.785–0.805) | 1.705 (1.689–1.710) |
| Cxlalloc | 2.635 (2.365–2.656) | 10.758 (9.269–11.049) | 3.633 (3.537–3.677) |
| Lightning | 0.593 (0.575–0.619) | 0.499 (0.442–0.587) | 0.743 (0.733–0.760) |
| Boost tree best fit | 1.947 (1.922–1.963) | 0.457 (0.397–0.568) | 2.531 (2.445–2.583) |
| Boost sequential fit | 2.311 (2.274–2.326) | 0.788 (0.650–0.861) | 3.043 (2.964–3.103) |
| nOS-V | 1.784 (1.743–1.798) | 1.439 (1.224–1.471) | 2.058 (2.021–2.092) |

In the mixed 16 → 16 test, Nested Slot Boxes finished second. Cxlalloc completed 1.95 times as many objects per second. Isolating allocation gives a ratio of 5.87 and isolating release gives 1.77. The two allocator phases together give 4.09. Each combined rate uses that run's object count divided by the sum of its two intervals.

| Allocator | Allocate | Write | Verify | Release | Allocate and release |
| --- | ---: | ---: | ---: | ---: | ---: |
| Nested Slot Boxes | 18.512 (16.480–19.259) | 14.895 (13.801–15.651) | 27.298 (26.456–28.514) | 65.426 (55.074–75.123) | 13.871 (11.434–15.158) |
| Binary buddy | 1.554 (1.550–1.571) | 13.270 (11.415–13.544) | 22.456 (22.211–22.964) | 2.066 (1.988–2.073) | 0.882 (0.874–0.895) |
| Cxlalloc | 108.692 (97.427–119.226) | 24.384 (23.927–25.147) | 30.168 (28.421–30.518) | 116.076 (112.254–124.023) | 56.733 (49.641–58.373) |
| Lightning | 0.767 (0.644–0.867) | 14.845 (13.914–15.193) | 24.232 (21.963–24.566) | 1.886 (1.594–2.244) | 0.531 (0.474–0.625) |
| Boost tree best fit | 0.929 (0.814–1.134) | 24.079 (22.960–24.826) | 25.247 (23.885–30.317) | 0.980 (0.824–1.237) | 0.474 (0.412–0.596) |
| Boost sequential fit | 2.098 (1.697–2.330) | 24.484 (23.303–25.478) | 33.950 (24.996–36.304) | 1.400 (1.153–1.563) | 0.836 (0.713–0.914) |
| nOS-V | 1.691 (1.498–1.708) | 19.271 (17.323–21.016) | 32.550 (29.931–33.670) | 99.706 (66.491–113.187) | 1.641 (1.462–1.676) |

The next two tables time just the last phase, after verification. The first uses 600-byte objects and the second uses 23-byte objects.

| Allocator | 1 → 1 | 8 → 8 | 16 → 16 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 29.414 (29.179–29.985) | 139.003 (123.585–151.144) | 82.613 (72.169–100.035) |
| Binary buddy | 11.643 (11.270–11.679) | 3.123 (3.030–3.186) | 2.206 (2.186–2.245) |
| Cxlalloc | 39.608 (38.511–40.139) | 142.377 (130.815–149.130) | 136.797 (68.911–150.126) |
| Lightning | 4.147 (4.096–4.180) | 2.848 (2.147–3.330) | 2.029 (1.673–2.230) |
| Boost tree best fit | 14.042 (13.322–14.614) | 1.118 (0.862–2.262) | 0.939 (0.799–1.399) |
| Boost sequential fit | 18.534 (17.908–19.802) | 0.392 (0.332–0.467) | 1.410 (1.074–1.633) |
| nOS-V | 17.565 (17.271–18.228) | 66.977 (55.687–71.864) | 79.888 (47.368–92.126) |

| Allocator | 1 → 1 | 8 → 8 | 16 → 16 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 31.107 (30.988–31.262) | 151.122 (124.658–169.120) | 90.055 (73.987–121.092) |
| Binary buddy | 13.768 (13.692–13.896) | 3.301 (3.213–3.342) | 2.525 (2.488–2.579) |
| Cxlalloc | 46.755 (46.090–48.207) | 58.467 (54.981–65.320) | 76.534 (62.405–81.047) |
| Lightning | 4.707 (4.569–4.782) | 2.515 (1.662–2.853) | 2.096 (1.514–3.111) |
| Boost tree best fit | 32.614 (32.330–32.767) | 1.004 (0.966–1.373) | 0.982 (0.830–1.173) |
| Boost sequential fit | 56.593 (55.562–58.425) | 0.583 (0.465–1.020) | 1.634 (1.379–2.113) |
| nOS-V | 62.684 (62.269–66.221) | 76.171 (73.870–79.666) | 82.388 (68.071–99.568) |

At 8 → 8, Nested Slot Boxes leads on 23-byte release alone. The complete transfer reaches 22.489 million objects per second for Nested Slot Boxes and 32.012 for Cxlalloc. Each allocator retains its own ownership, synchronization and first-touch costs. The timings cannot isolate a single mechanism.

### Thread controls

The four process heaps cannot directly release objects from another process's heap. We run identical phases in separate producer and consumer threads. The runner starts each trial with a clean preload selection and checks which library supplies both `malloc` and `free`. The nested implementation uses the same process-shared Head as above.

| Allocator | Mixed, 1 → 1 | Mixed, 16 → 16 | 600 bytes, 1 → 1 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 2.274 (2.226–2.296) | 6.300 (6.076–6.633) | 2.279 (2.262–2.296) |
| glibc malloc | 2.283 (2.251–2.299) | 4.006 (3.834–4.100) | 2.867 (2.802–2.909) |
| gperftools TCMalloc | 3.136 (3.081–3.200) | 5.893 (5.546–6.126) | 3.666 (3.509–3.728) |
| Microsoft mimalloc | 4.895 (4.809–5.028) | 1.699 (1.641–1.872) | 6.903 (6.850–7.017) |
| jemalloc | 2.708 (2.685–2.728) | 10.022 (8.595–11.191) | 4.170 (4.094–4.230) |

The Microsoft allocator led both 1 → 1 columns. jemalloc led on mixed 16 → 16. TCMalloc here is the minimal library shipped by [gperftools](https://github.com/gperftools/gperftools), a separate implementation from [Google TCMalloc](https://github.com/google/tcmalloc).

## Reuse by a third worker

This untimed test counts matching starting positions during one refill. Each sample uses three distinct workers on logical processors 0, 1 and 2. They stay alive through cleanup.

1. The first worker allocates and fills 32,768 equal-sized objects.
2. The second verifies every byte. It releases all objects, or keeps every 64th or every eighth object starting at index zero.
3. The third allocates one replacement for every release. It holds every replacement live, writes distinct markers and verifies the survivors and replacements. We count matches between released and replacement offsets or, within a process heap, addresses.

The three columns request **32,768**, **32,256** and **28,672** replacements. Cells give median matching counts over three runs. Parentheses give the minimum and maximum when they differ. All requests succeeded. A low count says nothing by itself about leaks, resident memory or how long reuse takes.

### Process results

**600 bytes**

| Allocator | None kept | Keep 1 in 64 | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| Binary buddy | 32,768 | 32,256 | 28,672 |
| Cxlalloc | 32,724 | 5,076 | 0 |
| Lightning | 32,768 | 32,256 | 28,672 |
| Boost tree best fit | 32,768 | 32,256 | 28,672 |
| Boost sequential fit | 32,768 | 32,256 | 28,672 |
| nOS-V | 32,768 | 32,256 | 28,672 |

**23 bytes**

| Allocator | None kept | Keep 1 in 64 | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| Binary buddy | 32,768 | 32,256 | 28,672 |
| Cxlalloc | 32,760 | 0 | 0 |
| Lightning | 32,768 | 32,256 | 28,672 |
| Boost tree best fit | 32,768 | 32,256 | 28,672 |
| Boost sequential fit | 32,768 | 32,256 | 28,672 |
| nOS-V | 32,768 | 32,256 | 28,672 |

Cxlalloc uses [size classes](https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/size/small.rs#L39-L68) and a [remote release counter](https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/heap.rs#L369-L407). A 32,768-byte slab holds 54 blocks of 600 bytes. The batch fills 606 slabs with 44 objects left in a partial slab. The 512 survivors at stride 64 occupy distinct full slabs. The other (606 − 512) × 54 = 5,076 positions account for the observed 15.74% reuse. At stride 8 every full slab retains an object. A 23-byte request occupies 24 bytes, so both strides leave survivors in every full slab. The experiment leaves the thread-local allocator and default recovery intact.

### Thread results

**600 bytes**

| Allocator | None kept | Keep 1 in 64 | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| glibc malloc | 0 | 0 | 0 |
| gperftools TCMalloc | 31,940 | 32,256 | 28,672 |
| Microsoft mimalloc | 32,542 (32,541–32,543) | 32,032 (32,031–32,032) | 28,473 (28,473–28,474) |
| jemalloc | 0 | 0 | 0 |

**23 bytes**

| Allocator | None kept | Keep 1 in 64 | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| glibc malloc | 0 | 0 | 0 |
| gperftools TCMalloc | 3,872 | 32,246 | 28,662 |
| Microsoft mimalloc | 28,522 (28,506–28,522) | 28,072 (28,060–28,074) | 24,953 (24,948–24,960) |
| jemalloc | 0 | 0 | 0 |

## Protocol

The two-level layout is `benchmark/<question>/<allocator>/`. [Allocation through release](allocation-through-release/main.cpp) and [released offset reuse](released-offset-reuse/main.cpp) each define one workload. Each second-level directory selects an adapter. Relative links let the refill experiment use exactly the same allocator code. Both questions share [worker creation, synchronization and byte checks](common/workload.hpp). The two Boost algorithms share the [Boost.Interprocess adapter](common/boost-interprocess.hpp). The four general-purpose heaps share the [process heap adapter](common/process-heap.hpp).

- The controller generates a mixed sequence once per observation with 32-bit xorshift, seed 123456789 and shifts left 13, right 17 and left 5. Each output modulo 13 indexes 8, 23, 64, 128, 256, 504, 505, 512, 513, 600, 1024, 2048 and 4096 bytes, in that order. The other patterns request 23 or 600 bytes throughout.
- Each producer and the corresponding consumer cover the same consecutive index range. Producer index `i` runs on logical processor `i` and consumer index `i` on `(i + 1) % 16`. The 64-bit handoff value identifies one object. Its first four bytes store the full index and all remaining requested bytes contain the low byte of the index.
- The controller uses a monotonic clock across the two barriers of each phase. No measured arena is warmed up. Timing includes page faults, offset conversion and synchronization. It excludes worker creation, attachment and teardown. Allocator order rotates one position per round. The timing schedule also rotates group sizes and requests.
- The test host ran Ubuntu 22.04.5 on Linux 6.8.0-149-generic with an Intel Core i9-9900KF, eight physical cores and sixteen logical processors. GNU C and C++ 11.4.0 use `-O3 -march=native -DNDEBUG`. Cxlalloc uses Rust 1.88.0 and its release profile. All shared tests use local coherent memory.
- Each shared implementation receives an **8 GiB** range or initial heap argument. Per-processor 2 MiB pages across the mixed size classes in nOS-V can exceed 128 MiB. The next legal nested Body size is 8 GiB. The test does not fill this range or equalize resident memory. Thread-only heaps follow their native growth policy.

| Implementation | Storage and synchronization |
| --- | --- |
| Nested Slot Boxes | Separate Body and Head with a 4 MiB record pool plus prefix. One lock bit per box. |
| Binary buddy | External metadata, eight-byte unit, inherited address and process-shared mutex. |
| Cxlalloc | Shared-memory backend, distinct worker identities and default recovery. Other mappings can grow. Only the standalone recovery executable is excluded from the source workspace. |
| Lightning | Extracted allocator with a shared lock and undo logs. The range follows the store header. The table has 65,536 entries. Two corrections limit initialization to 40 free-list heads and avoid forming a pointer from a negative index. |
| Boost.Interprocess 1.74.0 | Tree best fit and sequential fit use managed external buffers, segment handles and process-shared locks. Metadata shares the range. |
| [nOS-V](https://github.com/bsc-pm/nos-v/tree/f6ac6d3eb64b8fb73b8e76fc22ad609c48831d37/src/memory) | The original page and slab sources run on an inherited mapping. Each worker uses its pinned processor's bucket and supplies the original length on release. Scheduler and instrumentation are excluded. |
| General-purpose controls | glibc 2.35, gperftools TCMalloc 2.9.1, Microsoft mimalloc 3.7.2 and jemalloc 5.2.1. |

## Reproduce and verify

Run from a clean checkout on Ubuntu 22.04 x86-64 with logical processors 0–15 available, shared memory mounted at `/dev/shm`, GNU C and C++, CMake, Python 3.10, curl, Git, GitHub CLI, jq and Rust 1.88.0 through rustup. Preserve symbolic links when copying the checkout. The dependency script uses the Ubuntu archive and pinned source revisions. It creates a fresh build directory without installing packages system-wide.

```bash
./ci/deps.sh
bash benchmark/prepare.sh
python3 benchmark/run.py build
python3 benchmark/run.py measure
python3 benchmark/run.py check
```

Run the first two steps once. Rebuild after changing source. Measurement replaces [results.csv](results.csv) only after the entire matrix validates. The check command also works on macOS without the benchmark dependencies. It verifies the adapter sets, exact schedule, total times, sample counts and reuse bounds. It rejects missing, duplicated or out-of-order observations.

The file contains 1,296 timing observations and 216 refill observations. Group rows by question, execution mode, allocator, worker count, request size and retention stride. Zero request bytes denotes the mixed trace, zero stride releases all objects and blank fields are inapplicable. For each timing row compute `1000 × objects / total_nanoseconds`. Sort the twelve rates and take the median of each half for the quartiles. The refill fraction is `reused_positions / replacements`.

## Earlier experiments

The [snapshot at 953d2d0](https://github.com/array2d/nestedslotboxmalloc/tree/953d2d0d2f3cb4c0d4ad2a63afe0916ec454b3ea/benchmark) preserves all nine previous CSV files, their original drivers and reproduction instructions. The paper uses those records for fixed-budget capacity, lock comparisons, the historical six-way chart and duration controls. Their work units and timers differ from this campaign. They are excluded from the current rankings. The [standalone diagnostics](diagnostics/) remain available for development, including the 8 GiB integrity workload.

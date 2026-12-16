# Cross-process page reuse, allocation and release

[All observations](results.csv) · [Runner](run.py) · [Cxlalloc vs Nested Slot Boxes](cxlalloc-vs-nestedslotboxmalloc.md) · [Dependency build](prepare.sh) · [Experimental design](../doc/overleaf/sections/06-implementation.tex) · [Evaluation](../doc/overleaf/sections/07-evaluation.tex)

## Concurrent replacement

[Rotating work across processes](process-handoff/README.md) measures six allocators at 1, 2, 4, 8 and 16 workers. Each epoch verifies, releases and replaces the previous worker's objects. At eight workers Nested Slot Boxes completed 9.248 million mixed replacements per second and Cxlalloc completed 7.529. Fixed 600-byte replacements reversed that order, at 11.467 and 14.884 respectively. Separate trials measure individual allocation and release percentiles. A [controlled transfer](process-handoff/README.md#positions-and-allocation-rights) tests why a successor can miss available space. The [fixed-slab replay](process-handoff/README.md#fixed-slab-replay) holds slab membership constant and records 624 memory-limit trials and 24 address observations.

[Shared regions under pressure](process-handoff/README.md#shared-regions-under-pressure) compares boxes with 1, 2, 4, 8 and 16 independently locked Boost trees. At eight processes and 64 MiB of rotating mixed requests, boxes completed 5.945 million replacements per second against 3.569 for 16 trees. Boxes failed to grow to 112 MiB while all five tree configurations reached 128 MiB. Starting the tree search in the last released region narrowed the throughput gap.

## Repeated refill under a fixed budget

How much memory does the next writer need when a few objects from every batch stay live? Two producers alternate. A third process reads all live words, then releases the short-lived objects. All three stay alive. These are staged handoffs. See [parallel fresh batches](#allocation-through-release) for simultaneous workers and [offset reuse](#reuse-by-a-third-worker) for exact address matches.

![Group peak memory with random and prefix survivors](../doc/overleaf/extra/page-reuse.svg)

The mixed batch contains 4,096 × 512, 3,456 × 600, 512 × 4,096 and 64 × 32,768 requested bytes. Each refill retains another 1/64 of the original count per size, choosing from the objects that have not already survived. The prefix takes the first eligible indices. The random trace samples without replacement. Eight refills leave 1/8 retained. All layouts end each round with 8,128 objects and 8,365,056 requested bytes.

**Completion, sorted by random successes descending and first peak ascending.** Each test gets a fresh Linux control group, no swap and the same memory limit for the coordinator and all workers combined. The two 32 MiB series use seeds 101–112 and 121–132. Peak columns are medians from separate 128 MiB random trials, in MiB. The plot shows the first series.

| Allocator | Random at 32 MiB ↓ | Prefix at 32 MiB | First peak | Repeat peak |
|---|---:|---:|---:|---:|
| Boost sequential fit | 24/24 | 24/24 | 10.64 | 10.63 |
| Boost tree best fit | 24/24 | 24/24 | 10.92 | 10.93 |
| Nested Slot Boxes | 24/24 | 24/24 | 17.29 | 17.35 |
| Binary buddy | 24/24 | 24/24 | 20.52 | 20.28 |
| Lightning | 0/24 | 0/24 | 47.81 | 48.00 |
| Cxlalloc | 0/24 | 24/24 | 48.08 | 48.07 |

At 32 MiB the kernel terminated each random Cxlalloc service after the fourth refill and before a fifth result. Lightning stopped before recording its initial fill. The result is an operating-system group kill. No allocator failure code can be inferred. All groups completed at 64 MiB (first series only) and 128 MiB. Peak group charges include private pages, bookkeeping and kernel costs. The driver also holds sets of touched pages.

**Refill time, fastest median first.** The independent six-allocator series used seeds 301–312, random retention and no imposed limit. Divide total release, allocation and write time across refills 1–8 by their total replacement count. The checked column adds all verification time. Quartiles use inclusive interpolation. All times are nanoseconds per replacement. The last column counts distinct pages intersecting requested bytes over all nine batches, expressed in MiB.

| Allocator | Refill ↓ | Quartiles | Checked | Payload pages |
|---|---:|---:|---:|---:|
| Nested Slot Boxes | 207.98 | 187.87–434.41 | 322.26 | 14.44 |
| Cxlalloc | 376.54 | 297.72–647.97 | 501.36 | 43.39 |
| Boost tree best fit | 456.28 | 371.00–584.12 | 553.75 | 8.27 |
| Binary buddy | 468.11 | 362.31–827.21 | 588.00 | 9.47 |
| Lightning | 761.13 | 732.38–842.67 | 871.63 | 14.81 |
| Boost sequential fit | 1,477.90 | 1,380.23–1,585.82 | 1,560.45 | 8.13 |

Cxlalloc was faster on the allocator calls. A [separate paired study](cxlalloc-vs-nestedslotboxmalloc.md#repeated-refill-and-the-first-write) shows where writing reverses the ordering and where the advantage disappears. The Apple M4 comparison did not establish the same speed gain. The Linux tests used local memory on one Intel Core i9-9900KF. They do not measure a physical Compute Express Link device.

### Evidence and replay

- Filter [results.csv](results.csv) by `question=shared-lifetime`. Use `experiment`, `allocator`, `request_bytes` (zero means mixed), `survival`, `seed`, `limit_mebibytes` and `round`. Blank limits mean uncapped. Round zero is the initial fill. A blank round records termination before any batch. The service status applies to the whole trial. `total_nanoseconds` sums the four original phases. Immediate rewrite is a separate column.
- `paired` covers 512, 600 and 4,096 bytes and mixed, two layouts, seeds 101–132. `six` covers those four workloads with random retention. `budget` measures mixed completion and peak charges. `rewrite` collects first-write and immediate-rewrite faults at 128 MiB for mixed and 4,096 bytes, both layouts, seeds 113–132. `macos` contains only the paired mixed random control from the Apple M4 port. It is preserved on Linux replay.
- These records use [27331229](https://github.com/array2d/nestedslotboxmalloc/tree/27331229a0b3e1de487bda3e7543631cf297b9e8) and blockmalloc v0.2.1. The adapters share a 128 MiB arena or initial heap argument. Nested Slot Boxes adds a separate 4 MiB pool plus the Head prefix. Cxlalloc manages its own reservations. Its Linux release library had SHA-256 `6fef70915902fc1de927bad0515bddbfdfe9b0627d76367f69342c49f3f5142a`. The benchmark uses the shared-memory backend without explicit page population. Workers are unpinned. Each worker times its phase locally. Pipe handoffs are outside the timer.
- [The driver](shared-lifetime/main.cpp) regenerates the original forward shuffle from a 32-bit Mersenne Twister seed. [The study](shared-lifetime/study.py) checks fingerprints across implementations, separately regenerates the first 32 survivors out of 2,048 objects and compares the first 4,096-byte refill with the [slab model](../doc/overleaf/sections/03-model.tex). The original trials replayed saved indices. The consolidated runner generates them in the coordinator. Run the [reproduction commands](#reproduce-and-verify) to obtain a fresh sample.

## Earlier comparison workloads

The original two questions apply to eleven allocators. Seven allow another process to release a shared object. Four general-purpose heaps run as thread controls. Nested Slot Boxes participates in both groups with the same implementation. Read down a column within one group. Thread performance cannot establish cross-process performance.

## Allocation through release

Each sample starts a fresh executable. The controller creates all workers and waits for attachment. One group allocates the entire batch, then writes it. A disjoint group verifies every byte before releasing any object. There are no later allocations in the arena. An arrow separates the group sizes. At 16 → 16, 32 workers participate with at most 16 active in a phase.

All throughput tables report **millions of objects per second** as median (lower–upper quartile) over twelve runs. All four phases count toward a completed object.

### Shared processes

| Allocator | Mixed, 1 → 1 | Mixed, 16 → 16 ↓ | 600 bytes, 1 → 1 |
| --- | ---: | ---: | ---: |
| Cxlalloc | 2.635 (2.365–2.656) | 10.758 (9.269–11.049) | 3.633 (3.537–3.677) |
| Nested Slot Boxes | 2.174 (2.159–2.198) | 5.521 (5.057–5.960) | 2.176 (2.137–2.186) |
| nOS-V | 1.784 (1.743–1.798) | 1.439 (1.224–1.471) | 2.058 (2.021–2.092) |
| Binary buddy | 1.528 (1.518–1.540) | 0.794 (0.785–0.805) | 1.705 (1.689–1.710) |
| Boost sequential fit | 2.311 (2.274–2.326) | 0.788 (0.650–0.861) | 3.043 (2.964–3.103) |
| Lightning | 0.593 (0.575–0.619) | 0.499 (0.442–0.587) | 0.743 (0.733–0.760) |
| Boost tree best fit | 1.947 (1.922–1.963) | 0.457 (0.397–0.568) | 2.531 (2.445–2.583) |

In the mixed 16 → 16 test, Nested Slot Boxes finished second. Cxlalloc completed 1.95 times as many objects per second. Isolating allocation gives a ratio of 5.87 and isolating release gives 1.77. The two allocator phases together give 4.09. Each combined rate uses that run's object count divided by the sum of its two intervals.

| Allocator | Allocate | Write | Verify | Release | Allocate and release ↓ |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cxlalloc | 108.692 (97.427–119.226) | 24.384 (23.927–25.147) | 30.168 (28.421–30.518) | 116.076 (112.254–124.023) | 56.733 (49.641–58.373) |
| Nested Slot Boxes | 18.512 (16.480–19.259) | 14.895 (13.801–15.651) | 27.298 (26.456–28.514) | 65.426 (55.074–75.123) | 13.871 (11.434–15.158) |
| nOS-V | 1.691 (1.498–1.708) | 19.271 (17.323–21.016) | 32.550 (29.931–33.670) | 99.706 (66.491–113.187) | 1.641 (1.462–1.676) |
| Binary buddy | 1.554 (1.550–1.571) | 13.270 (11.415–13.544) | 22.456 (22.211–22.964) | 2.066 (1.988–2.073) | 0.882 (0.874–0.895) |
| Boost sequential fit | 2.098 (1.697–2.330) | 24.484 (23.303–25.478) | 33.950 (24.996–36.304) | 1.400 (1.153–1.563) | 0.836 (0.713–0.914) |
| Lightning | 0.767 (0.644–0.867) | 14.845 (13.914–15.193) | 24.232 (21.963–24.566) | 1.886 (1.594–2.244) | 0.531 (0.474–0.625) |
| Boost tree best fit | 0.929 (0.814–1.134) | 24.079 (22.960–24.826) | 25.247 (23.885–30.317) | 0.980 (0.824–1.237) | 0.474 (0.412–0.596) |

The next two tables time just the last phase, after verification. The first uses 600-byte objects and the second uses 23-byte objects.

| Allocator | 1 → 1 | 8 → 8 ↓ | 16 → 16 |
| --- | ---: | ---: | ---: |
| Cxlalloc | 39.608 (38.511–40.139) | 142.377 (130.815–149.130) | 136.797 (68.911–150.126) |
| Nested Slot Boxes | 29.414 (29.179–29.985) | 139.003 (123.585–151.144) | 82.613 (72.169–100.035) |
| nOS-V | 17.565 (17.271–18.228) | 66.977 (55.687–71.864) | 79.888 (47.368–92.126) |
| Binary buddy | 11.643 (11.270–11.679) | 3.123 (3.030–3.186) | 2.206 (2.186–2.245) |
| Lightning | 4.147 (4.096–4.180) | 2.848 (2.147–3.330) | 2.029 (1.673–2.230) |
| Boost tree best fit | 14.042 (13.322–14.614) | 1.118 (0.862–2.262) | 0.939 (0.799–1.399) |
| Boost sequential fit | 18.534 (17.908–19.802) | 0.392 (0.332–0.467) | 1.410 (1.074–1.633) |

| Allocator | 1 → 1 | 8 → 8 ↓ | 16 → 16 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 31.107 (30.988–31.262) | 151.122 (124.658–169.120) | 90.055 (73.987–121.092) |
| nOS-V | 62.684 (62.269–66.221) | 76.171 (73.870–79.666) | 82.388 (68.071–99.568) |
| Cxlalloc | 46.755 (46.090–48.207) | 58.467 (54.981–65.320) | 76.534 (62.405–81.047) |
| Binary buddy | 13.768 (13.692–13.896) | 3.301 (3.213–3.342) | 2.525 (2.488–2.579) |
| Lightning | 4.707 (4.569–4.782) | 2.515 (1.662–2.853) | 2.096 (1.514–3.111) |
| Boost tree best fit | 32.614 (32.330–32.767) | 1.004 (0.966–1.373) | 0.982 (0.830–1.173) |
| Boost sequential fit | 56.593 (55.562–58.425) | 0.583 (0.465–1.020) | 1.634 (1.379–2.113) |

At 8 → 8, Nested Slot Boxes leads on 23-byte release alone. The complete transfer reaches 22.489 million objects per second for Nested Slot Boxes and 32.012 for Cxlalloc. Each allocator retains its own ownership, synchronization and first-touch costs. The timings cannot isolate a single mechanism.

### Thread controls

The four process heaps cannot directly release objects from another process's heap. We run identical phases in separate producer and consumer threads. The runner starts each trial with a clean preload selection and checks which library supplies both `malloc` and `free`. The nested implementation uses the same process-shared Head as above.

| Allocator | Mixed, 1 → 1 | Mixed, 16 → 16 ↓ | 600 bytes, 1 → 1 |
| --- | ---: | ---: | ---: |
| jemalloc | 2.708 (2.685–2.728) | 10.022 (8.595–11.191) | 4.170 (4.094–4.230) |
| Nested Slot Boxes | 2.274 (2.226–2.296) | 6.300 (6.076–6.633) | 2.279 (2.262–2.296) |
| gperftools TCMalloc | 3.136 (3.081–3.200) | 5.893 (5.546–6.126) | 3.666 (3.509–3.728) |
| glibc malloc | 2.283 (2.251–2.299) | 4.006 (3.834–4.100) | 2.867 (2.802–2.909) |
| Microsoft mimalloc | 4.895 (4.809–5.028) | 1.699 (1.641–1.872) | 6.903 (6.850–7.017) |

The Microsoft allocator led both 1 → 1 columns. jemalloc led on mixed 16 → 16. TCMalloc here is the minimal library shipped by [gperftools](https://github.com/gperftools/gperftools), a separate implementation from [Google TCMalloc](https://github.com/google/tcmalloc).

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

### Process results

**600 bytes**

| Allocator | None kept | Keep 1 in 64 ↓ | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| Binary buddy | 32,768 | 32,256 | 28,672 |
| Boost sequential fit | 32,768 | 32,256 | 28,672 |
| Boost tree best fit | 32,768 | 32,256 | 28,672 |
| Lightning | 32,768 | 32,256 | 28,672 |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| nOS-V | 32,768 | 32,256 | 28,672 |
| Cxlalloc | 32,724 | 5,076 | 0 |

**23 bytes**

| Allocator | None kept | Keep 1 in 64 ↓ | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| Binary buddy | 32,768 | 32,256 | 28,672 |
| Boost sequential fit | 32,768 | 32,256 | 28,672 |
| Boost tree best fit | 32,768 | 32,256 | 28,672 |
| Lightning | 32,768 | 32,256 | 28,672 |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| nOS-V | 32,768 | 32,256 | 28,672 |
| Cxlalloc | 32,760 | 0 | 0 |

Cxlalloc uses [size classes](https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/size/small.rs#L39-L68) and a [remote release counter](https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/heap.rs#L369-L407). A 32,768-byte slab holds 54 blocks of 600 bytes. The batch fills 606 slabs with 44 objects left in a partial slab. The 512 survivors at stride 64 occupy distinct full slabs. The other (606 − 512) × 54 = 5,076 positions account for the observed 15.74% reuse. At stride 8 every full slab retains an object. A 23-byte request occupies 24 bytes, so both strides leave survivors in every full slab. The experiment leaves the thread-local allocator and default recovery intact.

### Thread results

**600 bytes**

| Allocator | None kept | Keep 1 in 64 ↓ | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| gperftools TCMalloc | 31,940 | 32,256 | 28,672 |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| Microsoft mimalloc | 32,542 (32,541–32,543) | 32,032 (32,031–32,032) | 28,473 (28,473–28,474) |
| glibc malloc | 0 | 0 | 0 |
| jemalloc | 0 | 0 | 0 |

**23 bytes**

| Allocator | None kept | Keep 1 in 64 ↓ | Keep 1 in 8 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| gperftools TCMalloc | 3,872 | 32,246 | 28,662 |
| Microsoft mimalloc | 28,522 (28,506–28,522) | 28,072 (28,060–28,074) | 24,953 (24,948–24,960) |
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

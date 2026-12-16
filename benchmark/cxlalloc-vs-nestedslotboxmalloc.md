# Cxlalloc vs Nested Slot Boxes

**Process A allocates, B frees, and C needs space. Does A have to run again?** Both allocators support cross-process release. Nested Slot Boxes exposes a suitable hole to C as soon as B releases it. In Cxlalloc, C can keep allocating while A stays idle, but reclaiming a specific block can depend on what happens to its neighbors.

- **Cxlalloc** serves requests up to 512 KiB from slabs, regions divided into equal-sized blocks. A thread can often allocate by changing a bitmap in a slab it owns. A remote release updates a count, so individual holes in a partly occupied slab can remain unavailable to C. Larger objects follow a separate mapping path.
- **Nested Slot Boxes** returns the object's slots to a shared bitmap. Any process can compete for a suitable run of slots immediately after release. The next request can still land elsewhere. Searching and coordinating access to shared boxes costs time.

This comparison covers [Cxlalloc at `eba659a`][cxl] and the [Nested Slot Boxes header](../include/nestedslotboxmalloc/nestedslotboxmalloc.h) with 64 slots per box. The tests used local shared memory on one Linux host. They do not measure a Compute Express Link (CXL) device or a multi-host fabric.

## How many threads hold partially filled slabs?

One thread can still use the spare positions in its own slabs while another thread has to extend the heap. To isolate this effect from remote release, we kept all 256 initial objects live. Across one fresh heap per run, producers divided those objects round-robin and paused outside the allocator. One new thread requested enough additional objects to bring live payload to 128 MiB. We counted the new payload placed in the 128 MiB Body for Nested Slot Boxes and in the 128 MiB starting at the lowest initial Cxlalloc address. Both object sizes match their allocation classes exactly. The Cxlalloc large heap could grow and served every remaining request beyond the window.

**Observed successor payload inside the window, in MiB.** Rows follow increasing producer count. All three repetitions agreed. Each column pair uses a separate fixed object size.

| Producers ↑ | Cxlalloc, 4 KiB | Nested Slot Boxes, 4 KiB | Cxlalloc, 256 KiB | Nested Slot Boxes, 256 KiB |
|---:|---:|---:|---:|---:|
| 1 | 127 | 127 | 64 | 64 |
| 2 | 127 | 127 | 64 | 64 |
| 4 | 126 | 127 | 64 | 64 |
| 8 | 124 | 127 | 64 | 64 |
| 16 | 120 | 127 | 64 | 64 |
| 32 | 112 | 127 | 64 | 64 |
| 64 | 96 | 127 | 64 | 64 |
| 128 | 64 | 127 | 64 | 64 |
| 192 | 32 | 127 | 32 | 64 |
| 256 | 0 | 127 | 0 | 64 |

Joining the producers with their objects live gave the same counts. When producers instead released all objects before exiting, the successor placed 128 MiB inside the window for every configuration. We checked non-overlap and the first and last word of each live object. The measurement describes placement. It does not count resident pages or show a permanent leak.

Each [512 KiB slab][large] holds 128 blocks of 4 KiB or two blocks of 256 KiB. With 256 producers and one 4 KiB block each, the other 127 positions per slab remain outside the successor's lists. At 128 producers and two 256 KiB objects each, all slabs are full and the two designs tie. Empty-slab caching was already disabled by [default][defaults].

For a multi-host service, count distinct owners in each shared pool and size class. Many requests may share one allocation identity. The tested revision [limits identifiers to 0 through 511][thread-limit] per heap. The [paper's model](../doc/overleaf/sections/03-model.tex) treats larger owner counts as hypothetical. Nested Slot Boxes forbids exclusive free-space reserves for both threads and processes. Its 32 borrowed access records limit concurrent entry and hold no free blocks.

## Repeated refill and the first write

The [fixed-budget experiment](README.md#repeated-refill-under-a-fixed-budget) holds live bytes constant while changing which objects stay live. The following uncapped paired Linux series uses seeds 101–132. Rows follow median refill time ascending within each layout. Times are nanoseconds per replacement. Each column has its own median.

| Mixed survivors | Allocator | Release | Allocate | Write | Refill ↓ | Checked |
|---|---|---:|---:|---:|---:|---:|
| Prefix | Cxlalloc | 33.73 | 19.33 | 151.67 | 203.65 | 310.29 |
| Prefix | Nested Slot Boxes | 64.73 | 92.38 | 89.70 | 248.39 | 381.02 |
| Random | Nested Slot Boxes | 53.98 | 72.08 | 126.30 | 251.99 | 372.91 |
| Random | Cxlalloc | 30.90 | 21.96 | 329.73 | 381.80 | 500.26 |

For random survivors, Nested Slot Boxes saved a median **36.81%** on refill across seed pairs. The original writer can stay idle because individual holes are published in the shared bitmap. For prefix survivors, Cxlalloc used less time overall. On the Apple M4 port the random comparison gave −1.86% with the 10th and 23rd observations at −6.39% and 4.07%.

A separate immediate-rewrite experiment tested whether writing the same addresses twice changes the result. In the random mixed workload, first writes took 408.71 ns for Nested Slot Boxes and 1,159.89 ns for Cxlalloc. Repeat writes took 159.57 and 152.50 ns. Median minor faults fell from 4,620 and 14,112 to zero for both. Caching and translations also change on the second pass. The test cannot assign the entire difference to faults.

For a 4,096-byte request the tested Cxlalloc class packs 128 objects per slab. Keeping 32 of the initial 2,048 objects at the front can pin a single slab. Spreading them can pin many. The [first-refill calculation](../doc/overleaf/sections/03-model.tex) matched the page totals in all 64 paired first refills. Later rounds and mixed sizes do not satisfy the same assumptions.

## Follow a 600-byte object

1. **A allocates.** Cxlalloc fits 54 blocks of 600 bytes into a 32,768-byte slab. Nested Slot Boxes uses two adjacent 512-byte slots, so a box of the same size fits 32 objects. Cxlalloc packs this particular request more densely.
2. **B releases one object while its neighbors survive.** Cxlalloc's [remote release][remote] decrements the slab counter without setting that block's bit in the owner's free bitmap. Nested Slot Boxes locks the affected box, restores the two bits and releases the lock. Neither operation requires A to run.
3. **C requests 600 bytes.** Cxlalloc can serve C from another slab. The released block alone does not give C a place on its own allocation list. In Nested Slot Boxes the released pair is already a candidate, even if no other object in that box has been freed.
4. **The last neighbor leaves.** In Cxlalloc, the remote release that takes the counter to zero can claim a detached slab and return it to circulation. In Nested Slot Boxes an empty child closes to new searches, waits for allocator readers to leave its range and returns its slot to the parent. This can repeat up the tree.

### How often did C get the same positions?

In the [three-process test](released-offset-reuse/main.cpp), A filled 32,768 objects and stayed alive. B verified them and released a subset. C allocated the same number of replacements, kept them all live and checked every payload. The table shows median counts of replacements starting at offsets B had released, over three runs. Rows are ordered by **matches with one survivor in 64, descending**.

| Allocator | None kept (32,768 requests) | Keep 1 in 64 (32,256) ↓ | Keep 1 in 8 (28,672) |
|---|---:|---:|---:|
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 |
| Cxlalloc | 32,724 | 5,076 | 0 |

**Why exactly 5,076?** The first batch fills 606 slabs and leaves 44 objects in a final slab. Keeping indices 0, 64, 128 and so on places 512 survivors in 512 different full slabs. This leaves 94 full slabs with no survivors. Their `94 × 54 = 5,076` positions account for the observed matches. At stride eight every full slab retains a live object.

All replacements succeeded. Zero matches means C used different starting positions during this refill. The test measures neither elapsed time nor a permanent loss of memory.

## What each allocator shares

| Mechanism | Cxlalloc | Nested Slot Boxes |
|---|---|---|
| Allocation state | The [C wrapper][wrapper] gives each thread an allocator handle. The [mapped metadata][owned] includes per-thread lists and shared slab structures. Ownership controls who can allocate from a slab. Other processes can still access its live data. | The Head holds all allocation state. Shared access records remember recent offsets as search hints. No thread or process owns a private reserve of free slots. |
| Contention | An owner can [take a block][pop] from a size-class list without a shared tree search. Obtaining slabs and releasing another owner's blocks require coordination. | An operation borrows one of 32 shared access records. Searches can skip busy boxes. A slot change locks the affected box. Creating or removing a child also changes its parent, and allocating or returning metadata records uses the pool mutex. |
| Failure handling | The [recovery code][recover] handles recorded allocator transitions. The benchmark leaves recovery enabled. | On Linux, detecting the death of a robust mutex owner marks the Head untrustworthy. Users must stop and rebuild from consistent state. |
| Memory budget | The [adapter](allocation-through-release/cxlalloc/allocator.hpp) passes 8 GiB to the [small heap][init]. Large and huge allocations have separate mappings. | The [adapter](allocation-through-release/nestedslotboxmalloc/allocator.hpp) supplies a fixed 8 GiB Body and a separate Head with a 4 MiB node pool. Either suitable Body space or metadata can run out. |
| Object identity | The adapter converts between pointers and offsets for handoff. | Allocation returns a Body-relative byte offset. Zero is valid. The offset stays fixed until release. |

The pinned Cxlalloc build [defaults to zero cached unassigned slabs][defaults]. That limit applies to spare slabs. A thread still owns its lists of partially used slabs, and remote releases still follow the counter path.

Nested Slot Boxes runs only when called. It has no background compactor and never moves live objects to join separated holes. The application supplies both the metadata region (Head) and the payload region (Body), as separate mappings or as one contiguous allocation. With 64 slots per box, the Body must hold exactly `8 × 64ⁿ` bytes for a positive integer `n`.

Both designs require the application to finish reading an object before it is freed. A reused offset can name a new object. The allocator's internal reader protection does not extend the lifetime of application data.

## Which one finishes sooner?

### Fresh batches

The [historical results](results.csv) from [`78b704c`][baseline] cover a mixed distribution, 23 bytes and 600 bytes with 1, 8 or 16 workers per group. Cxlalloc led on complete transfers in all nine conditions. The table shows the **mixed** case with 16 producers followed by 16 consumers. Rates are median **millions of objects per second** over twelve runs, sorted by complete transfer throughput.

| Allocator | Allocate | Release | Allocate and release | Complete transfer ↓ |
|---|---:|---:|---:|---:|
| Cxlalloc | 108.692 | 116.076 | 56.733 | 10.758 |
| Nested Slot Boxes | 18.512 | 65.426 | 13.871 | 5.521 |

Including writes and verification reduces Cxlalloc's lead from 4.09× for allocator calls to 1.95× for complete transfers. This experiment changes the whole allocator, so it cannot isolate the speedup attributable to slab ownership.

### Earlier single refill after remote release

A [separate experiment][refill] used Nested Slot Boxes at `582bdca`. A created 32,768 objects of 4,096 bytes each. B kept 4,096 alive and freed the rest. A then allocated and wrote 28,672 replacements, or 112 MiB. Only the locations of the survivors changed. Rows are ordered by median **release + allocation + rewrite time**, fastest first within each layout.

| Survivors | Allocator | Refill time in milliseconds ↓ | Reused starts | Minor page faults during rewrite |
|---|---|---:|---:|---:|
| First 4,096 | Cxlalloc | 5.621 | 28,672 | 0 |
| First 4,096 | Nested Slot Boxes | 10.276 | 28,672 | 0 |
| Every eighth | Nested Slot Boxes | 7.880 | 28,672 | 0 |
| Every eighth | Cxlalloc | 35.209 | 0 | 28,672 |

With dispersed survivors, A rewrote pages it had already touched in Nested Slot Boxes. Cxlalloc recorded a median of one minor page fault per replacement. The advantage narrowed when a third process did the writing. Under the same dispersed layout the third process took 26.331 milliseconds with Nested Slot Boxes and 35.036 milliseconds with Cxlalloc.

Across all 24 conditions, Nested Slot Boxes led Cxlalloc in six on refill time and four when creation and both verification passes were included. These counts use median within-round ratios over twelve rounds per condition. Treat these timings as exploratory. The [experiment record][refill] documents two interrupted runs and a later byte mismatch that also reproduced on the same backing page without an allocator.

## Key and value cache capacity

The [cache workload](README.md#key-and-value-cache-tensor-bodies) models one layer and one sequence in bfloat16. Qwen4-35B-A3B stores the key (K) and value (V) in two equal-sized tensors. The DeepSeek-V4-Flash reference implementation stores one shared K/V tensor containing a 128-position window and, where applicable, compressed history. Each row describes **one allocation**. For Qwen4, double the row's byte counts to get the pair.

Both configurations reserve 7 TiB of virtual address space per worker and leave explicit page population off. The table compares object capacities, excluding metadata, unoccupied slab space, mapping costs and allocator fragmentation.

At 64 slots per box, Nested Slot Boxes uses the smallest width `w = 8 × 64ᵏ`, starting at `k = 0`, for which `ceil(bytes / w) ≤ 63`. It reserves that many adjacent slots. Cxlalloc rounds [small requests][small] through 1,016 bytes to multiples of eight, [larger requests][large] through 524,288 bytes to powers of two, and [huge requests][huge] to multiples of 4,096 bytes. Cxlalloc capacities below are calculated from those rules. Nested Slot Boxes capacities were checked with `nestedslotboxmalloc_allocated_size`.

| Cache tensor | Tokens | Requested bytes ↑ | Cxlalloc bytes | Nested Slot Boxes bytes |
|---|---:|---:|---:|---:|
| Qwen4 K or V | 16 | 16,384 | 16,384 | 16,384 |
| DeepSeek window only | 4,096 | 131,072 | 131,072 | 131,072 |
| DeepSeek shared K/V, 128:1 | 4,096 | 163,840 | 262,144 | 163,840 |
| DeepSeek shared K/V, 4:1 | 4,096 | 1,179,648 | 1,179,648 | 1,179,648 |
| DeepSeek shared K/V, 4:1 | 8,192 | 2,228,224 | 2,228,224 | 4,194,304 |
| Qwen4 K or V | 4,096 | 4,194,304 | 4,194,304 | 4,194,304 |
| DeepSeek shared K/V, 4:1 | 524,288 | 134,348,800 | 134,348,800 | 268,435,456 |
| DeepSeek shared K/V, 4:1 | 1,048,576 | 268,566,528 | 268,566,528 | 402,653,184 |
| Qwen4 K or V | 1,048,576 | 1,073,741,824 | 1,073,741,824 | 1,073,741,824 |

**The window can double the slot count.** At 4,096 tokens with 128:1 compression, the 160 KiB request fits five 32 KiB slots exactly. Cxlalloc rounds it to 256 KiB. At 524,288 tokens with 4:1 compression, the history alone fits one 128 MiB slot. The window adds 128 KiB, so the combined request occupies two 128 MiB slots in Nested Slot Boxes. Cxlalloc's [huge mapping][mapping] accepts the page-aligned length exactly. Neither result establishes a speed ranking.

## Choosing a design

Prefer Cxlalloc when the workload resembles the fresh batches above and benefits from dense size classes or page-rounded large cache tensors. Favor Nested Slot Boxes when a fixed shared region must make individual holes available across processes without waiting for slab ownership to change. For a deployment decision, hold the physical memory budget fixed, reproduce the application's survivor distribution and measure failed requests, resident bytes and end-to-end time together.

[cxl]: https://github.com/nwtnni/cxlalloc/tree/eba659a27ebd580cc72069dfb0bce625ef0580ca
[wrapper]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc-static/src/lib.rs#L32-L49
[owned]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/raw.rs#L341-L373
[pop]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/heap.rs#L201-L287
[remote]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/heap.rs#L328-L438
[thread-limit]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/thread.rs#L13-L17
[defaults]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/lib.rs#L60-L67
[init]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc-static/src/lib.rs#L128-L155
[recover]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/recover.rs#L12-L30
[small]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/size/small.rs#L26-L68
[large]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/size/large.rs#L23-L55
[huge]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/allocator.rs#L370-L420
[mapping]: https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/huge.rs#L213-L236
[baseline]: https://github.com/array2d/nestedslotboxmalloc/tree/78b704cfb060be7a60ab74f649263f29e722c765
[refill]: https://github.com/array2d/nestedslotboxmalloc/blob/5c6a0a5760c5a7a01095ec5cc67056720c441941/benchmark/README.md#timed-refill-after-cross-process-release

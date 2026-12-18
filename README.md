# nestedslotboxmalloc

[![Build and test](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml/badge.svg)](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml) · [C11 header](include/nestedslotboxmalloc/nestedslotboxmalloc.h) · [Examples](tutorial/01_basic.c) · [Benchmarks](benchmark/README.md) · [License](LICENSE)

Nested Slot Boxes is a header-only C11 allocator for shared memory. The supplied [C wrapper](src/nestedslotboxmalloc.c) also builds a shared library. **One process can release an object and a different process can reuse the hole while the original writer is idle.**

The Head holds shared allocation state. The Body contains only application data. Pass a byte offset across processes even when each maps the Body at a different address. The application owns the data and decides when the last reader has finished. The allocator never moves live objects or reserves free space for a particular worker.

[Choosing an allocator](#choosing-an-allocator) · [Paper and figures](doc/README.md) · [Choosing a fanout](benchmark/README.md#choosing-a-fanout) · [Dynamic tensors](benchmark/README.md#dynamic-tensor-allocation-and-release) · [Use the allocator](#use-the-allocator) · [Allocation and release animations](#allocation-and-release-in-motion) · [Concurrent handoff](benchmark/process-handoff/README.md) · [Reproduce the study](benchmark/README.md#repeated-refill-under-a-fixed-budget)

## Choosing an allocator

**Who needs the next free block?** A thread that repeatedly allocates small objects benefits from keeping a few blocks close at hand. If a producer goes idle and another process needs those blocks, the same policy can leave usable space out of reach. Then ask which sizes stay live together. A few long-lived tensors can determine whether the next allocation fits even when most calls request small buffers.

### Threads in one process

These general-purpose heaps serve ordinary single-process programs, including multithreaded ones. Our [thread benchmarks](benchmark/README.md#dynamic-tensor-allocation-and-release) use each heap within one process. Rows in both tables follow allocator name.

| Allocator | Workload to try | How it reuses space |
| --- | --- | --- |
| glibc malloc | General Linux applications using the system heap | Per-thread caches serve small requests, with arenas behind them. |
| jemalloc | Concurrent services with recurring size classes | Thread caches and multiple arenas reduce contention. |
| mimalloc | Frequent small allocations, including frees by another thread | Thread-local heaps use page-local free lists and collect remote frees. |
| TCMalloc (gperftools) | Many short-lived objects of similar sizes | The tested version caches small objects per thread and transfers batches to and from central lists. |

### Processes sharing a memory pool

| Allocator or index | Workload to try | What to check |
| --- | --- | --- |
| Binary buddy | Buffers close to powers of two | Free buddies can merge into a larger block. Crossing a size boundary can nearly double the space charged. |
| Boost sequential fit | A small live set with a short free list | It touched few pages in the refill test. Searching a long list can be expensive. |
| Boost tree best fit | Mixed lengths with little space to spare | It sustained a larger live set than boxes in our rotation test. Each request must fit in one partition. |
| [Cxlalloc](benchmark/cxlalloc-vs-nestedslotboxmalloc.md) | Shared objects with frequent reuse by the allocating thread | The tested version serves up to 512 KiB from thread-owned slabs. Another process can free an object, yet a new owner may be unable to reuse that hole while neighbors remain live. |
| Flat bitmap | Fixed-size cache blocks or short runs of equal units | One bit can track a unit. Long requests need consecutive free bits. |
| Lightning | Shared allocation where logging is required | The tested design adds logging to a buddy allocator. We did not test recovery. |
| **Nested Slot Boxes** | Tensor buffers passed between processes in a fixed pool | No thread or process owns a reserve of free space. Any worker can claim a suitable run, but the run must fit inside one box. |
| nOS-V | Small, bounded requests in a shared runtime | Check the maximum request size. Our largest tensor buffers exceeded the tested implementation's limit. |

**What does sharing change?** In the [producer experiment](benchmark/cxlalloc-vs-nestedslotboxmalloc.md#how-many-threads-hold-partially-filled-slabs), 256 threads each kept one 4 KiB object live and paused. A new thread placed another 127 MiB inside the original 128 MiB window with Nested Slot Boxes. Cxlalloc served all the new requests outside that window. Neither allocator had to move a live object.

**When do tensor sizes fit exactly?** With 64 slots per box, one slot spans $8 \times 64^n$ bytes for $n=0,1,2,\ldots$ up to the root. A buffer that occupies 1 through 63 whole slots at its chosen level needs no padding. For example, a tensor of shape `[16384, 4096]` with two bytes per element occupies exactly one 128 MiB slot. Adding one row requests just 8 KiB more but requires a second 128 MiB slot. Removing one row from another tensor leaves it in its original slot.

In the [changing-shape experiment](benchmark/README.md#a-constant-number-of-bytes-with-changing-tensor-shapes), we repeated this change across 24 pairs in an 8 GiB logical pool. Each completed pair kept total demand at 6 GiB. Four of seven slot counts failed on pair 17. In the [full decoder replay](benchmark/README.md#dynamic-tensor-allocation-and-release), Cxlalloc led at one and sixteen processes. At eight, it did not complete every timing run. Use the sizes that coexist in your application and the order in which they change hands to choose a design.

## What happens when a few objects stay live?

Two processes take turns writing the same volume of data. A third checks the contents and frees short-lived objects. If the survivors are scattered, a new writer may have to touch more pages even though the live payload stays fixed.

![With a 128 MiB process-group limit, peak charge after eight mixed refills was 17.40 MiB for Nested Slot Boxes and 47.88 MiB for Cxlalloc under random retention. Prefix retention narrowed the gap.](doc/overleaf/extra/page-reuse.svg)

In a separate **32 MiB** Linux process-group test with random survivors, Nested Slot Boxes, binary buddy and both Boost policies completed all 24 trials. Cxlalloc and Lightning completed none. Keeping the same number of survivors at the front of each size group let Cxlalloc complete all 24. The Linux limit does not transfer directly to other operating systems.

In the [six-allocator timing study](benchmark/README.md#repeated-refill-under-a-fixed-budget) on the same host, the median mixed random refill cost was **237.04 ns per replacement** for Nested Slot Boxes and **299.30 ns** for Cxlalloc. Cxlalloc spent less time allocating and freeing. The difference came from writing the replacements. The prefix control reversed the timing order. On the M4, even the random-survivor comparison favored Cxlalloc by median refill time. These staged handoffs measure a different workload from [parallel fresh allocation](benchmark/README.md#allocation-through-release).

## How a nested slot box works

The **Head** stores the allocation tree. The **Body** contains only application data. Each box divides its interval into $N$ equal slots. A slot can hold a smaller box. An object can occupy up to $N-1$ adjacent slots in one box.

**Each arena has one immutable slot count.** Initialization records $N$ in the shared Head. Every level and every process uses that value until the arena is destroyed. Changing it would change the path implied by each byte offset. The current build selects $N$ at compile time. The default is 64.

For a tree with $k \ge 1$ levels, the Body holds $8N^k$ bytes. At level $j$, a slot holds $8N^{j-1}$ bytes. The following example uses $N=64$.

![The blue Head has a root nodehead and a child nodehead. In the orange Body, nodebody 0 spans 32 KiB and nodebody 1 covers its first 512 bytes. A requests 23 bytes (24 occupied) at offset 488. B requests 600 bytes (1024 occupied) at offset 31744.](doc/overleaf/extra/slot-tree.svg)

A blue `nodehead` describes an orange `nodebody`. The lower orange row magnifies root slot 0. Parentheses show the occupied length after padding.

| Object | Requested (occupied) bytes | Placement | Body offset |
| --- | ---: | --- | ---: |
| A | 23 (24) | Three 8-byte slots in the child | 488 |
| B | 600 (1,024) | Two 512-byte slots in the root | 31,744 |

The allocator chooses the smallest slot width that fits a request in at most $N-1$ slots and [rounds up to a multiple of that width](doc/overleaf/extra/request-rounding.svg). For B, 75 eight-byte slots would be required, so the allocator uses two 512-byte slots. At $N=128$, the same request fits in 75 leaf slots (600 bytes).

The search reads open children one bitmap word at a time. At level two, a second bitmap marks leaves containing an object that takes more than half the slots. Two such objects cannot fit in the same leaf. Large requests skip these leaves, while smaller requests can still use their remaining space. Releasing the large object clears its bit even when smaller objects survive. The bitmap fits in the existing record. Closing an empty box still waits for protected traversals.

The remaining 424 bytes can fit another object at 128 slots. If every request is for 600 bytes, those bytes cannot help, and the extra leaf records reduce capacity. In our [two-size experiment](benchmark/README.md#when-smaller-objects-fit-the-gaps), adding 424-byte objects reverses which slot count holds more 600-byte objects.

### Allocation and release in motion

Each animation shows **one call** in a 32 KiB arena. The first frame shows the existing allocations. Blue tracks the shared Head, and orange shows the Body intervals. The numbers in parentheses give occupied bytes. Only the application reads and writes object data.

#### Allocation

**An existing leaf has room.** A occupies leaf slots 61–63 and B occupies root slots 62–63. The first candidate accepts C on the first try. One leaf lock suffices. The root stays unlocked.

![A single 8-byte request claims slot 60 at offset 480 without creating a child or retrying.](doc/gif/malloc/allocate-in-leaf.gif)

<details>
<summary>Empty root · Create the first leaf for A</summary>

![A 23-byte request creates a leaf in slot 0, reserves 24 bytes and returns offset 488.](doc/gif/malloc/create-leaf.gif)

</details>

<details>
<summary>Existing leaf · Place B directly in two root slots</summary>

![A remains in its leaf while a 600-byte request reserves 1,024 bytes at offset 31,744.](doc/gif/malloc/allocate-root-run.gif)

</details>

<details>
<summary>Returned root slot · Build a fresh leaf for D</summary>

![With B still live and slot 0 free again, an 8-byte request creates a new leaf and returns 504.](doc/gif/malloc/reuse-root-slot.gif)

</details>

#### Release

**Other objects remain in the leaf.** Freeing C restores slot 60. A stays in the same leaf, so the allocator leaves the parent slot and child link intact.

![Release C at offset 480 under the leaf lock. A and B keep their offsets.](doc/gif/free/release-from-leaf.gif)

<details>
<summary>Last object in a leaf · Close the entrance and return the parent slot</summary>

![Release A at 488, wait for protected traversals to leave the interval and detach the empty leaf. B remains live.](doc/gif/free/release-last-object.gif)

</details>

<details>
<summary>Object in the root · Return both slots without touching the leaf</summary>

![Release B at 31,744 and return root slots 62 and 63. The leaf under slot 0 still holds D.](doc/gif/free/release-root-run.gif)

</details>

Run [the generator](doc/gif/generate.py) with Python 3 and Pillow. It uses Arial on macOS or DejaVu Sans on Linux.

```sh
python3 doc/gif/generate.py
```

See [metadata, locking and reuse](doc/README.md#how-the-head-stores-leaves) for the bitmap layout and the exact point at which a remote release becomes visible.

## Use the allocator

Both builds require C11, lock-free shared 64-bit atomics, POSIX threads and both [blockmalloc 0.2.2](https://github.com/array2d/blockmalloc/tree/v0.2.2) headers, `blockmalloc.h` and `lock.h`. From the repository root, use `jq` and the authenticated GitHub command-line tool (`gh`) to fetch the version pinned in [deps.json](deps.json).

```sh
./ci/deps.sh
```

When developing the two repositories together, run `./ci/deps.sh ../blockmalloc` to stage both headers from the local checkout. Repeat after changing either header.

Choose `NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE` from `16, 32, 64, 128, 256, 512, 1024`. For example, pass `-DNESTEDSLOTBOXMALLOC_SLOTS_PER_NODE=128` to the C compiler or to CMake at configuration time. Set `NESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE` to `int32_t` (default) or `int64_t` with the same compiler or CMake option syntax. For example, use `-DNESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE=int64_t` when more than $2^{31}$ pool records are needed. Every process sharing a Head must use matching settings. A mismatched build rejects the Head before traversal. Body offsets remain 64 bits wide.

At 64 slots a leaf covers 512 bytes in either build. Its two masks take 16 bytes. A pool record holds multiple leaf descriptions or describes an internal box. Its size is 384 bytes with 32-bit indices and 640 bytes with 64-bit indices, plus a separate pool header per record. See [Head sizing for eight-byte objects](benchmark/README.md#head-size-for-eight-byte-objects) before selecting the index type.

### Header-only

Define `BLOCKMALLOC_IMPLEMENTATION` and `NESTEDSLOTBOXMALLOC_IMPLEMENTATION` in exactly one C source file before including `<nestedslotboxmalloc/nestedslotboxmalloc.h>`. In all other source files, include the header without those definitions. For the single-file example, pass both definitions to the compiler.

```sh
cc -std=c11 -D_POSIX_C_SOURCE=200809L -pthread -Iinclude -Ibuild/dependencies/include \
  -DBLOCKMALLOC_IMPLEMENTATION -DNESTEDSLOTBOXMALLOC_IMPLEMENTATION \
  tutorial/01_basic.c -o build/nestedslotboxmalloc-example
./build/nestedslotboxmalloc-example
```

### Shared library

[`src/nestedslotboxmalloc.c`](src/nestedslotboxmalloc.c) defines both macros and includes the same header. CMake compiles this file into `libnestedslotboxmalloc.so` on Linux or `libnestedslotboxmalloc.dylib` on macOS. Applications include the public header without either macro and link against `nestedslotboxmalloc`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target nestedslotboxmalloc 01_basic
./build/tutorial/01_basic
```

With the default of 64 slots, both builds produce the same output for the two memory layouts.

```text
separate    A 23 (24) at 488    B 600 (1024) at 31744    replacement at 504
contiguous  A 23 (24) at 488    B 600 (1024) at 31744    replacement at 504
```

## Choose a layout

Call `nestedslotboxmalloc_initialize(memory, memory_size, body_size, layout, placement)` once on a fresh, zeroed, eight-byte-aligned Head. Success returns `0`, failure returns `-1`. Use `nestedslotboxmalloc_metadata_size(node_pool_size)` to compute the Head length on the target platform.

| Layout | `memory_size` | Body location |
| --- | --- | --- |
| `NESTEDSLOTBOXMALLOC_CONTIGUOUS` | Total length, divisible by eight | Last `body_size` bytes of the region |
| `NESTEDSLOTBOXMALLOC_SEPARATE` | Head length | Independent mapping supplied by the application |

In contiguous mode the Head occupies the low prefix and the Body occupies the high suffix. Each process computes its local Body base as `(uint8_t *)memory + (memory_size - body_size)`. Only the creator initializes the Head. See the [two-layout example](tutorial/01_basic.c) and [cross-process handoff](tutorial/05_multiprocess.c).

## Choose a placement policy

Pass `NESTEDSLOTBOXMALLOC_BIN_PACKING` for general use. The examples use this policy. The creator sets the fifth argument once for the whole arena. There is no need to predict the smallest or largest request.

After rounding, an object occupies $m$ consecutive slots in its target box. Each shared access record remembers one starting offset for each group $g=\lfloor\log_2 m\rfloor$. With 64 slots, the six groups cover 1, 2–3, 4–7, 8–15, 16–31 and 32–63 slots. A successful allocation updates only its group's starting point. Releasing an object moves any higher starting points in the borrowed record back to the freed offset.

For example, a 512 KiB buffer and a 28.5 MiB buffer use the same level at 256 slots, but occupy 1 and 57 slots respectively. Separating their starting points lets a stream of small allocations leave the larger search in place. No group owns a box. Every process can still search all eligible space.

`NESTEDSLOTBOXMALLOC_SPREAD` advances a single starting point to the next box at the allocation level, wrapping at the end of the Body. A release resets that starting point to the freed offset. Select this policy when replaying your workload shows a benefit. [Placement measurements](benchmark/README.md#placement-in-new-runs) show why the number of levels alone cannot decide.

`NESTEDSLOTBOXMALLOC_FIRST_FIT` starts at box zero on every search. It visits open children in ascending order and takes the highest fitting address in the first suitable box. It keeps no search history.

`NESTEDSLOTBOXMALLOC_SIBLING_BEST_FIT` compares free runs in open children of the same parent at the target level. It chooses the shortest run that fits. Ties favor the lower child index, then the higher address within that child. For example, given holes of six and three slots in that order, a three-slot request uses the second hole. The next six-slot request can still fit. The search can stop on an exact fit.

The parent uses one existing byte per child to bound the longest free run. The allocator rounds both the bound and the request up to groups of slots. It skips a child only when the bound is smaller, and only for a request at that child's level. Smaller objects can still use descendants. Under the child lock, the scan computes the longest run left after the chosen placement. It tightens the bound only when the child has no descendants. Opening a descendant consumes a slot and closing it can at most restore that slot. Releasing a directly placed object invalidates the bound under the same lock.

The ranking is local and provisional. No positions are reserved during the scan. The allocator protects the chosen child again, checks the open mask and selects the run under the existing box lock. A competing allocation can change the result. Both policies use the same metadata budget as grouped search. Comparing siblings costs extra bitmap reads. Check [completion and latency](benchmark/README.md#comparing-placement-in-one-executable) at the intended occupancy before choosing a policy.

### Optional live object histogram

Set `-DNESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM=ON` when configuring CMake, or define `NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM` in every translation unit for a header-only build. The default is off. All participants must use the same setting. The two layouts have distinct signatures. Size each new Head with `nestedslotboxmalloc_metadata_size`.

With the option enabled, `nestedslotboxmalloc_live_count(head, level, slots)` reads one shared 64-bit counter. Levels and slot counts start at one. An invalid Head or an index outside the compiled ranges returns `UINT64_MAX`. Each successful allocation adds one to its rounded size bin. A valid release removes one even in a different process. Internal boxes have no entry. Reservations made through the allocation interface do count. A set of concurrent reads can span several updates. Read after a barrier to obtain the exact live distribution.

With fanout N on a 64-bit system the extra bytes are `8 × (N − 1) × floor(60 / log2(N))`. This costs 5,040 bytes at 64 slots and 14,280 at 256. A fixed Head therefore leaves fewer records. Every enabled placement policy updates the counts.

Only `NESTEDSLOTBOXMALLOC_LIVE_WEIGHTED_FIT` uses those counts to rank runs. For an allocation of s slots, it weights the loss of capacity for each size m by the number of live objects of that size at the target level. It prefers the lowest loss, breaking ties by the sibling best-fit rule. The weights never exclude a hole. This policy is experimental. Long-lived objects can dominate their bins even when few replacements of that size arrive.

In the [live histogram experiment](benchmark/README.md#can-the-live-histogram-guide-placement), the ordinary and counted shortest-run rules each completed 140 of 140 serial traces on both hosts. Weighting by live counts completed 92. Counting alone reduced median paired eight-process throughput by 8.5% on the Core i9 and 6.1% on the M4. The histogram remains opt-in.

## Share an object safely

1. Call `nestedslotboxmalloc_allocate(head, size)`. Check for `NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE`. Offset zero is valid.
2. Obtain a local pointer with `nestedslotboxmalloc_data_pointer(body, offset)`. Write the object and publish the offset through a synchronized channel.
3. Wait for the last reader before calling `nestedslotboxmalloc_free(head, offset)`. An offset can be reused. `nestedslotboxmalloc_allocated_size` returns rounded capacity and gives no lifetime guarantee.
4. After all users stop, call `nestedslotboxmalloc_destroy(head)` once and release the original mappings.

**The allocator synchronizes the Head. The application synchronizes all Body access and object lifetimes.** Share a Head only across compatible library and platform layouts. A process that dies during a mutation can leave an inconsistent arena. On Linux, robust access and pool mutexes detect abandoned locks when acquired. A worker waiting on a box checks the access records periodically. Detection marks the Head unusable and aborts the caller. An unrelated operation can run before detection. On macOS a waiter can remain blocked. Supervise participants and rebuild from consistent data after a failure.

## Run the test suite

After configuring CMake as shown above, build all targets and run the tests.

```sh
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/tutorial/18_model_check 8 50000
```

[Model checks](tutorial/18_model_check.c) exercise search-group boundaries, release rewind, all compiled placement policies and both index types at all seven slot counts, every legal leaf interval, three-process reuse of the only free run, reuse after fragmentation, the deepest legal tree, page recycling and concurrent allocation. The default configuration also checks slot zero, independent parent and child progress, concurrent recycling, metadata exhaustion, fragmentation and overlapping objects. The [benchmark guide](benchmark/README.md) describes how to build all cases, run the workloads and check the results.

**Migration.** Rebuild all callers and the library together. Nested Slot Boxes uses shared library ABI 2. The initializer now requires five arguments, including the layout and placement policy. Recompile header-only clients and relink shared library clients against the new version. Create a fresh Head with the new library. Heads created with blockmalloc 0.2.1 lack a defined pool lock mode and cannot be reused. The 32-bit and 64-bit record indices use `nestedslotbox:lock4` and `nestedslotbox:lock8` respectively. To migrate live data, stop writers, read the original arena with the old build, copy the objects into the new arena and update published offsets before switching users.

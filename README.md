# nestedslotboxmalloc

[![Build and test](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml/badge.svg)](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml) · [C11 header](include/nestedslotboxmalloc/nestedslotboxmalloc.h) · [Examples](tutorial/01_basic.c) · [Benchmarks](benchmark/README.md) · [License](LICENSE)

A header-only C11 allocator for shared memory with nested slot boxes and stable byte offsets. Compile the included C wrapper to build a shared library (.so on Linux).

One process can allocate an object and pass its offset to another process. The second process can read and release the object even if it maps the shared region at a different address. The offset stays fixed until release.

[One lock bit per box](doc/overleaf/sections/03-allocation-isolation-and-failure.tex) lets processes update independent boxes concurrently. The [paper](doc/overleaf/main.tex) explains how a search skips busy leaves and how release safely returns an empty box to its parent.

## Shared-memory performance

In a [paired experiment](doc/overleaf/sections/05-evaluation.tex) with 16 producers followed by 16 consumers, the revised search and release paths raised combined allocator throughput from 9.305 to 11.702 million mixed-size objects per second against an intermediate build. The [median paired change](doc/overleaf/extra/shared-memory-throughput.svg) was +9.5% across 36 pairs. The interval for the full batch included zero. With 600-byte objects the full-batch median fell by 2.7%.

The table below reports the earlier implementation at [78b704c](https://github.com/array2d/nestedslotboxmalloc/tree/78b704c). Every producer finishes allocating before any consumer releases an object. Producers fill the entire batch of 32,768 objects. A separate process group verifies every byte and releases the objects. Only one group works at a time. The arrow shows the two group sizes.

| Allocator | Mixed, 1 → 1 | Mixed, 16 → 16 | 600 bytes, 1 → 1 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 2.174 | 5.521 | 2.176 |
| Binary buddy | 1.528 | 0.794 | 1.705 |
| Cxlalloc | 2.635 | 10.758 | 3.633 |
| Lightning | 0.593 | 0.499 | 0.743 |
| Boost tree best fit | 1.947 | 0.457 | 2.531 |
| Boost sequential fit | 2.311 | 0.788 | 3.043 |
| nOS-V | 1.784 | 1.439 | 2.058 |

Median millions of objects per second over twelve runs on one Intel Core i9-9900KF. Each shared allocator receives an 8 GiB arena or initial heap argument. Binary buddy uses a process-shared mutex. Lightning and nOS-V use their extracted allocators.

[All measurements](benchmark/results.csv) · [Protocol and memory budgets](benchmark/README.md) · [Thread controls including glibc, TCMalloc, mimalloc and jemalloc](benchmark/README.md#thread-controls) · [Reuse by a third worker](benchmark/README.md#reuse-by-a-third-worker)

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

### How the Head stores leaves

Each leaf stores two $N$-bit maps in $N/4$ bytes. Only bit zero of the first word of the start map acts as the box lock. A run spanning several words still takes one lock.

At $N=64$, a 512-byte leaf uses two 64-bit words. One marks free slots. The other marks object starts in slots 1–63 and uses bit zero as the box lock. An object cannot cross a box boundary. Slot zero therefore starts an object exactly when it is occupied and contains no child. For A, slots 61–63 are occupied and only bit 61 marks a start. A lookup ends at the next start, free slot or box boundary. In a parent box, a child slot also ends a run.

Parent records and groups of leaf masks share one `blockmalloc` pool. In a 32 KiB box, the space used for 64 four-byte child indices at higher levels holds 16 pairs of masks for slots 0–15. Slots 16–39 and 40–63 each draw one additional record on demand. When the last leaf in a group is detached, the group returns to the pool for either role. No pool split is fixed at initialization.

In general a pool record holds $6N$ bytes. A level-two box stores the first $\min(N/4,16)$ leaves inline and groups the rest into pages of up to 24 leaves. Total Head space includes the root, block headers, access records and unused positions in each page.

A new leaf allocates from the high end, leaving a single free interval at the low end. Its parent uses one spare byte per leaf to bound the length of that interval. A search can skip an undersized leaf before entering it. Under the leaf lock, the allocator checks the boundary word to locate the actual end. The first release can create a hole, so subsequent searches use the full bitmap until that leaf is rebuilt.

### What an operation locks

Each operation borrows one of 32 shared access records. The most recent offset guides searches at every level. A separate offset protects the current path. Before descending into a different child, the worker publishes an offset inside it and checks that the entrance is still open. The worker follows existing links without locking ancestors. If all access records are busy, the caller waits.

Allocation tries another candidate when a box is busy, including when it needs a parent slot for a new child. It rechecks the selected run under the box lock. A failed search retries before reporting exhaustion. It keeps searching if a candidate was busy or if the sum of completed changes across access records has changed since the previous pass. A release or capacity query waits for the unique box containing its object. The node pool has a separate mutex. [blockmalloc lock operations](https://github.com/array2d/blockmalloc/blob/v0.2.1/include/blockmalloc/lock.h) implement the shared mutexes, packed slot locks and wait loop. Nested Slot Boxes selects the record and box, publishes protected offsets and decides when an empty box can be detached.

A lookup walks down the tree once. Release retraces the path only when a box becomes empty. An empty non-root box stops accepting allocations. Release closes its entrance, then checks only access records that have ever been borrowed. Registration lasts until the arena is destroyed, so a fully used arena still checks up to 31 other records. Release waits for traversals whose protected offsets fall inside the closing box. Its parent slot stays reserved during this wait. The worker then locks the parent, detaches the child and restores the slot. This repeats up the path until a nonempty box or the root is reached. A suspended traversal can delay recycling. There is no bound on wait time.

## Use the allocator

Both builds require C11, lock-free shared 64-bit atomics, POSIX threads and both [blockmalloc](https://github.com/array2d/blockmalloc) headers, `blockmalloc.h` and `lock.h`. From the repository root, use `jq` and the authenticated GitHub command-line tool (`gh`) to fetch the version pinned in [deps.json](deps.json).

```sh
./ci/deps.sh
```

When developing the two repositories together, run `./ci/deps.sh ../blockmalloc` to stage both headers from the local checkout. Repeat after changing either header.

Choose `NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE` from `16, 32, 64, 128, 256, 512, 1024`. For example, pass `-DNESTEDSLOTBOXMALLOC_SLOTS_PER_NODE=128` to the C compiler or to CMake at configuration time. Build every participant with the same setting. A mismatched build rejects the Head before traversing it. The four-argument initializer is unchanged.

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

Call `nestedslotboxmalloc_initialize(memory, memory_size, body_size, layout)` once on a fresh, zeroed, eight-byte-aligned Head. Success returns `0`, failure returns `-1`. Use `nestedslotboxmalloc_metadata_size(node_pool_size)` to compute the Head length on the target platform.

| Layout | `memory_size` | Body location |
| --- | --- | --- |
| `NESTEDSLOTBOXMALLOC_SEPARATE` | Head length | Independent mapping supplied by the application |
| `NESTEDSLOTBOXMALLOC_CONTIGUOUS` | Total length, divisible by eight | Last `body_size` bytes of the region |

In contiguous mode the Head occupies the low prefix and the Body occupies the high suffix. Each process computes its local Body base as `(uint8_t *)memory + (memory_size - body_size)`. Only the creator initializes the Head. See the [two-layout example](tutorial/01_basic.c) and [cross-process handoff](tutorial/05_multiprocess.c).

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

[Model checks](tutorial/18_model_check.c) exercise all seven slot counts, every legal leaf interval, reuse after fragmentation, the deepest legal tree, page recycling and concurrent allocation. The default configuration also checks slot zero, independent parent and child progress, concurrent recycling, metadata exhaustion, fragmentation and overlapping objects. The [benchmark guide](benchmark/README.md) describes how to build all cases, run both experiments and check the results.

**Migration.** The `nestedslotbox:range` Head cannot reopen earlier arenas, including `nestedslotbox:width` and the layout at `78b704c`. Recompute the Head size on the target platform. Stop writers, read live objects with the original library and copy them into a newly initialized arena. Update published offsets before switching users. Rebuild the library and callers together. Both memory layouts use the same four-argument initializer.

<details>
<summary>Regenerate the GitHub previews from the paper’s TikZ sources</summary>

The [renderer](doc/render-figures.cjs) reads the four TikZ sources in [overleaf/](doc/overleaf/) and writes the matching SVG previews to [overleaf/extra/](doc/overleaf/extra/). The throughput chart compares the paired changes for allocation plus release and the complete four-phase batch. To update the previews from the repository root, run the following commands.

```bash
npm install --prefix build/figures --no-save --package-lock=false node-tikzjax@1.0.5 @resvg/resvg-js@2.6.2 svgo@3.3.5
NODE_PATH="$PWD/build/figures/node_modules" node doc/render-figures.cjs
```

</details>

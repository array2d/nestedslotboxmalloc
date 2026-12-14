# nestedslotboxmalloc

[![Build and test](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml/badge.svg)](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml) · [C11 header](include/nestedslotboxmalloc/nestedslotboxmalloc.h) · [Examples](tutorial/01_basic.c) · [Benchmarks](benchmark/README.md) · [License](LICENSE)

A header-only C11 allocator for shared memory with nested slot boxes and stable byte offsets. Compile the included C wrapper to build a shared library (.so on Linux).

One process can allocate an object and pass its offset to another process. The second process can read and release the object even if it maps the shared region at a different address. The offset stays fixed until release.

[One lock bit per box](doc/overleaf/sections/03-allocation-isolation-and-failure.tex) lets processes update independent boxes concurrently. The [paper](doc/overleaf/main.tex) explains how slot zero supplies the lock bit, when records can be recycled and where synchronization still limits progress.

## Shared-memory performance

Every producer finishes allocating before any consumer releases an object. Producers fill the entire batch of 32,768 objects. A separate process group verifies every byte and releases the objects. Only one group works at a time. The arrow shows the two group sizes.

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

The **Head** stores the allocation tree. The **Body** contains only application data. A box divides its interval into 64 equal slots. One slot can hold a smaller box, or an object can occupy up to 63 adjacent slots.

![The blue Head has a root nodehead and a child nodehead. In the orange Body, nodebody 0 spans 32 KiB and nodebody 1 covers its first 512 bytes. A requests 23 bytes (24 occupied) at offset 488. B requests 600 bytes (1024 occupied) at offset 31744.](doc/overleaf/extra/slot-tree.svg)

A blue `nodehead` describes an orange `nodebody`. The lower orange row magnifies root slot 0. Parentheses show the occupied length after padding.

| Object | Requested (occupied) bytes | Placement | Body offset |
| --- | ---: | --- | ---: |
| A | 23 (24) | Three 8-byte slots in the child | 488 |
| B | 600 (1,024) | Two 512-byte slots in the root | 31,744 |

The smallest Body is 512 bytes. Each additional level multiplies its size by 64. The allocator chooses the smallest slot width that fits a request in at most 63 slots and [rounds up to a multiple of that width](doc/overleaf/extra/request-rounding.svg). For B, 75 eight-byte slots would be required, so the allocator uses two 512-byte slots.

### How the Head stores leaves

A 512-byte leaf uses two 64-bit words. One marks free slots. The other marks object starts in slots 1–63 and uses bit zero as the box lock. An object cannot cross a box boundary. Slot zero therefore starts an object exactly when it is occupied and contains no child. For A, slots 61–63 are occupied and only bit 61 marks a start. A lookup ends at the next start, free slot or box boundary. In a parent box, a child slot also ends a run.

Parent records and groups of leaf masks share one `blockmalloc` pool. In a 32 KiB box, the space used for 64 four-byte child indices at higher levels holds 16 pairs of masks for slots 0–15. Slots 16–39 and 40–63 each draw one additional record on demand. On a failed search, reclamation returns empty groups to the pool for either role. No pool split is fixed at initialization.

The two masks cost 16 bytes per leaf. The total also includes parent records, block headers and any unused positions in a group. A 512-byte Body still reserves one root record.

### What an operation locks

An allocation, release or size query borrows one of 32 shared access records for the duration of its tree traversal. Each record stores a process-shared mutex and recent Body offsets for the lowest three levels. Any worker can use any record. These offsets guide the search and confer no ownership. When all records are busy, additional callers wait.

A worker follows child links and locks the target box by atomically setting its lock bit. It checks the selected run under that lock. A child can still serve requests while its parent is locked. A failed search can take a parent lock to subdivide a free slot. The allocator publishes a new child only after initializing it. The node pool has its own lock. A release restores slots locally and leaves empty boxes attached.

If the search fails across the arena, the caller gives up its access record, acquires all records in index order, recycles empty boxes and retries once. This pauses other operations during reclamation and prevents a record from changing roles during traversal. A search near exhaustion may visit every active box.

## Use the allocator

Both builds require C11, lock-free shared 64-bit atomics, POSIX threads and the [blockmalloc header](https://github.com/array2d/blockmalloc). From the repository root, use `jq` and the authenticated GitHub command-line tool (`gh`) to fetch the version pinned in [deps.json](deps.json).

```sh
./ci/deps.sh
```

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

Both builds produce the same output for the two memory layouts.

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

[Model checks](tutorial/18_model_check.c) cover slot zero, independent parent and child progress, concurrent recycling, metadata exhaustion, fragmentation and overlapping objects. The [benchmark guide](benchmark/README.md) describes how to build all cases, run both experiments and check the results.

**Migration.** The box-lock Head is incompatible with the single-mutex compact layout and v0.2.0. Recompute the Head size on the target platform. Stop writers, read live objects with the original library and copy them into a newly initialized arena. Update published offsets before switching users. Rebuild the library and callers together. Both memory layouts use the same four-argument initializer.

<details>
<summary>Regenerate the GitHub previews from the paper’s TikZ sources</summary>

The [renderer](doc/render-figures.cjs) reads the four TikZ sources in [overleaf/](doc/overleaf/) and writes the matching SVG previews to [overleaf/extra/](doc/overleaf/extra/). The throughput chart illustrates the [historical six-way controls](https://github.com/array2d/nestedslotboxmalloc/tree/953d2d0d2f3cb4c0d4ad2a63afe0916ec454b3ea/benchmark), whose workers can recycle storage. To update the previews from the repository root, run the following commands.

```bash
npm install --prefix build/figures --no-save --package-lock=false node-tikzjax@1.0.5 @resvg/resvg-js@2.6.2 svgo@3.3.5
NODE_PATH="$PWD/build/figures/node_modules" node doc/render-figures.cjs
```

</details>

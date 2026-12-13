# nestedslotboxmalloc

[![Build and test](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml/badge.svg)](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml) · [C11 implementation](include/nestedslotboxmalloc/nestedslotboxmalloc.h) · [Worked example](tutorial/01_basic.c) · [Model checks](tutorial/18_model_check.c) · [Benchmarks](benchmark/README.md) · [License](LICENSE)

**The Nested Slot Box Model**

**Abstract.** Treat the entire data region as one box. Divide it into equal slots. A slot may hold a smaller box governed by the same rule, and an object may occupy several consecutive slots. The allocator records these choices in a separate region. For a 128 MiB box this lets one 8-byte object and one 126 MiB object coexist without placing any allocator metadata next to either object.

## 1. One Head and one Body

**Concurrency boundary.** nestedslotboxmalloc synchronizes access to the Head across processes and threads. The caller owns every read and write in the Body, including publication, synchronization and object lifetime.

The **Body** stores only application bytes. The **Head** stores the allocation state, including the root box and a description of every nested box. The [original model](doc/n-slots-box-obj-model.md) makes this separation explicit. Creating a nested box changes the Head. The bytes it describes stay exactly where they were in the Body.

Let $N$ be the number of slots per box. The smallest unit is eight bytes. Each level groups $N$ units of the previous level into a box.

$$
B_0 = 8, \qquad B_k = N B_{k-1} = 8 N^k.
$$

The implementation uses $N=64$. A Body must have size $B_k$ for an integer $k \ge 1$. Initialization takes the Head address and both lengths. Allocation, size queries and release need only the Head and a size or offset. Only the caller needs a Body address to access an object. This lets processes map the same Body at different addresses.

### Two objects in 32 KiB

The root box has 64 slots of 512 bytes. A slot can be free, belong to an object or contain a nested box of 64 smaller slots. New boxes take the lowest free slot. Objects take the highest starting position where the entire run fits.

![Root slot 0 expands into 64 smaller slots. The first object occupies child slots 61 through 63. The second occupies root slots 62 and 63.](doc/slot-tree.svg)

**Figure 1. The nested boxes after requests for 23 and 600 bytes.** Each row numbers its own slots from zero. The lower row magnifies just the first 512 bytes of the upper row. [Figure source](doc/slot-tree.tex)

| Operation | Placement | Byte offset | Reserved bytes |
| --- | --- | ---: | ---: |
| Allocate 23 bytes | Split root slot 0, use child slots 61–63 | 61 × 8 = 488 | 24 |
| Allocate 600 bytes | Use root slots 62–63 | 62 × 512 = 31744 | 1024 |
| Free the first object | Return child slots 61–63 | 488 | 0 |
| Allocate 8 bytes | Reuse child slot 63 | 63 × 8 = 504 | 8 |

The [example](tutorial/01_basic.c) writes a pattern to the second object and checks both ends after reuse. The second object stays at offset 31744. Each process adds that offset to its own data base address. The offset is valid only for the lifetime of that allocation.

**Reading the tree backwards.** Drop the three alignment bits of 488 to obtain 61. In two groups of six bits this is `000000 111101`. The first group selects root slot 0. The second selects child slot 61. The start marker in the Head records a length of three, so `nestedslotboxmalloc_allocated_size` returns 24. Offset 496 reaches the next slot, which has no start marker, and the size query returns zero.

## 2. Why one more byte can double the reservation

At level $l$ a slot spans $w_l = 8 \cdot 64^{l-1}$ bytes. For a positive request of $r$ bytes, choose the lowest level starting at one where the object fits in at most 63 slots. The length occupies six bits in the node's capacity summary. A full group of 64 slots has the same width as one slot at the next level.

$$
m_l = \left\lceil \frac{r}{w_l} \right\rceil,
\qquad m_l \le 63,
\qquad C(r) = m_l w_l.
$$

![From 481 through 504 bytes the reservation rises by eight bytes per step. Requests from 505 through 512 reserve 512 bytes. At 513 the reservation jumps to 1024.](doc/request-rounding.svg)

**Figure 2. The level changes at 505 bytes. The large jump comes eight bytes later.** The vertical axis skips part of the interval from 512 to 1024. [Figure source](doc/request-rounding.tex)

At 504 bytes the object fills 63 small slots. At 505 bytes it moves up a level and occupies one 512-byte slot, wasting seven bytes. At 513 bytes it needs two such slots, leaving **511 bytes** unused inside the allocation. For the 600-byte object in Figure 1 the unused portion is 424 bytes. The allocator retains the rounded capacity, so callers that need the original length must store it themselves.

## 3. How the Head describes the Body

A single blockmalloc pool in the Head supplies fixed-size nodes. Each node describes one box using two 64-bit masks, slot states, child indices and capacity summaries. A child index identifies another node in the Head. An object offset identifies bytes in the Body.

![On Ubuntu the 4272-byte Head contains 72 bytes of control state, a 64-byte blockmalloc record, a 40-byte cache and a 4096-byte node pool.](doc/node-pool.svg)

**Figure 3. Head layout on Ubuntu 22.04, x86-64.** The process-shared mutex has a platform-dependent size. On macOS arm64 the same example uses 4296 bytes. Use `nestedslotboxmalloc_metadata_size` on the target system. The lower row expands the pool. Widths are schematic. The numbered blocks hold tree nodes, and application data lives outside this drawing. [Figure source](doc/node-pool.tex)

[blockmalloc v0.2.0](https://github.com/array2d/blockmalloc/releases/tag/v0.2.0) fits eight 480-byte nodes and eight 2-byte headers in 4096 bytes. The headers occupy bytes 0–15. The node array begins at $4096 - 8 \times 480 = 256$, leaving a 240-byte gap. The implementation asks `block_payload_offset` for the start of the array when opening the tree. Each child index then selects an ordinary array element.

The root occupies node 0. Figure 1 uses one more node to subdivide root slot 0, leaving six nodes for further subdivisions. This budget limits which requests can succeed. In a **2 MiB** data region an 8-byte allocation needs a root, an intermediate node and a leaf. A pool with room for only two nodes can still allocate 512 bytes, but it cannot represent that 8-byte object.

## 4. Search, reuse and concurrency

**Finding a run.** A free bit marks an available slot. A second mask identifies slots that point to children. For a run of two slots, intersecting the free mask with itself shifted right by one leaves a bit at each possible start. Repeated shifts and intersections extend the test to longer runs. The highest surviving bit gives the placement in Figure 1.

**Skipping subtrees.** Each parent records the largest capacity advertised by each child as a level and a slot count. One slot at the next level is larger than 63 at the current level, so comparing the packed integers preserves capacity order. Attaching a child consumes a parent slot and can shorten the parent's longest free run. The allocator propagates a changed capacity up the tree until an ancestor's summary stays the same.

**Reusing a path.** The Head stores a recently used box index and its Body offset at each of the first three levels. A release updates this hint so that any process can reuse the newly available space. Freeing an object restores its slots and can leave the empty child available for reuse. After an unsuccessful search, the allocator can reclaim empty boxes from the root and retry if it recovered space. A lookup follows at most one path. An allocation may visit several subtrees or reclaim an entire tree.

**The root follows the same rule.** A 128 MiB Body has 64 root slots of 2 MiB each. An 8-byte object fits inside nested boxes in slot 0. A second object can use all 63 remaining slots, or 126 MiB. Free the small object and request 2 MiB. The allocator recovers the empty boxes and returns offset zero while the 126 MiB object stays in place. The [root test](tutorial/18_model_check.c) exercises this sequence without allocating a Body buffer.

### How processes share a Head

**The allocator handles contention in the Head. The application handles all concurrent reads and writes in the Body.** A size query is a snapshot. It gives the caller no lease on the object. The same byte offset can refer to a different object after a release.

| Operation | Who synchronizes it? |
| --- | --- |
| Initialize the Head once, then make it available to other processes | The application, before any workers start |
| Allocate, look up a capacity or release an offset | The allocator, under one process-shared mutex in the Head |
| Write object bytes, publish the offset and coordinate readers | The application, using its own synchronization protocol |
| Wait for the last reader before freeing an object | The application |
| Destroy the Head after every user has stopped | The application calls `nestedslotboxmalloc_destroy(head)` once |

A producer allocates an offset, writes the object and publishes the offset through a synchronized channel. A consumer obtains the offset, adds it to its own Body base and reads the bytes. Only after the final reader has finished may the owner free the offset. In the [handoff test](tutorial/05_multiprocess.c), the parent publishes objects before creating the children and waits for them before reading their replacements. Each child remaps both regions at different addresses.

**Contention.** Each operation holds the mutex for its metadata work, including any updates to parent capacities. A busy caller briefly retries with exponentially increasing pauses, then waits in `pthread_mutex_lock`. All participants share the same tree, available slots and box hints. There is no process-local reserve. The lock serializes mutations and gives no strict ordering guarantee. In the [shared-memory measurements](benchmark/README.md), eight processes completed 6.94 million replacement pairs per second, up from 3.30 million with the previous spin lock and lookup path. Single-thread mixed-size throughput fell from 12.01 to 9.74 million.

**Interrupted updates.** Linux uses a robust process-shared mutex. If its owner dies, the next locker cannot know which tree updates completed. It leaves the mutex permanently unusable and aborts with a diagnostic. Stop all users and reconstruct a fresh Head from consistent application state. The Body contains no allocation records for recovery. On macOS the process-shared mutex lacks owner-death detection. A process killed while holding it can leave waiters blocked. The application must supervise workers and replace the affected arena. Share a Head only between processes with matching library and platform layouts.

## 5. Choosing the number of slots

The [parameter study](doc/n_analysis.csv) compares five choices of $N$. Its [calculator](doc/analyze_n.py) estimates the small-object allocation cost as the number of levels to descend plus the number of 64-bit words in a free-slot bitmap. Larger boxes shorten the path and widen the bitmap.

| Slots per box | Bitmap bytes | Estimated steps at 1 GiB | Estimated steps at 32 GiB |
| ---: | ---: | ---: | ---: |
| 2 | 1 | 22 | 27 |
| 16 | 2 | 5 | 7 |
| **64** | **8** | **4** | **5** |
| 256 | 32 | 6 | 7 |
| 1024 | 128 | 17 | 18 |

Among these candidates, 64 minimizes this estimate for both sizes and fits a bitmap in one 64-bit word. The study allows a partially populated top level. Its 1 GiB and 32 GiB examples are theoretical comparison points. The current implementation accepts complete boxes such as 32 KiB, 2 MiB, 128 MiB and 8 GiB. The [alternative design with compaction](doc/n-slots-box-obj-model-withgc.md) considers the additional cost of moving data. This implementation leaves live objects in place.

## 6. Reproducing the results

From the repository root, use a C11 compiler, `jq` and an authenticated GitHub CLI. The [dependency script](ci/deps.sh) extracts only the header pinned in [deps.json](deps.json). Define both implementation macros in exactly one translation unit. No separate blockmalloc library is needed. On Linux expose the POSIX.1-2008 declarations before including any system header in the implementation file.

```sh
./ci/deps.sh
cc -std=c11 -D_POSIX_C_SOURCE=200809L -pthread -Iinclude -Ibuild/dependencies/include \
  -DBLOCKMALLOC_IMPLEMENTATION -DNESTEDSLOTBOXMALLOC_IMPLEMENTATION \
  tutorial/01_basic.c -o build/nestedslotboxmalloc-example
./build/nestedslotboxmalloc-example
```

```text
first=488 second=31744 replacement=504
```

Use `nestedslotboxmalloc_metadata_size(node_pool_size)` to compute the length of the Head. Supply zeroed, 8-byte-aligned memory and call `nestedslotboxmalloc_initialize(head, head_size, body_size)` once before sharing it. Check the return value for zero. The Body can be mapped independently.

Check `nestedslotboxmalloc_allocate` against `NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE` before calling `nestedslotboxmalloc_data_pointer(body, offset)`. Offset zero is valid. The pointer helper adds the offset to the supplied base without checking ownership. Pass the original live offset to `nestedslotboxmalloc_free`.

**Migration.** Include `<nestedslotboxmalloc/nestedslotboxmalloc.h>` and rebuild callers with the full `nestedslotboxmalloc_` names. The new node array and process-shared mutex change the metadata format. Initialization rejects an old signature. Migrate live objects using the original reader before switching to a fresh arena.

### Checking the implementation

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/tutorial/18_model_check 8 50000
```

| Question | Reproducible check |
| --- | --- |
| Does rounding agree with the model? | [Request boundaries](tutorial/18_model_check.c) allocates and frees every size from 1 through 32,256 in a 32 KiB region, then checks that 32,257 fails. |
| Do node indices stay inside the pool? | [Node pools](tutorial/18_model_check.c) checks alignment, the last array boundary, and both 2-byte and 4-byte block headers. |
| Can the tree report stale capacity? | [Capacity propagation](tutorial/18_model_check.c) fills a leaf with 64 small objects, then checks the parent's remaining run after the 65th allocation opens a second leaf. |
| Can live objects overlap? | The [concurrent model](tutorial/18_model_check.c) claims each 8-byte unit independently and verifies ownership. The [integrity test](tutorial/17_data_integrity.c) checks stored patterns. |

<details>
<summary>Regenerate the figures or reuse them in LaTeX</summary>

Load `\usepackage{tikz}` and `\usepackage{graphicx}`. Each source file contains a complete TikZ picture. For example, place `\resizebox{\linewidth}{!}{\input{doc/slot-tree.tex}}` inside a figure environment.

The [renderer](doc/render-figures.cjs) converts text to paths for GitHub. Run these commands with Node.js from the repository root.

```sh
npm install --prefix build/figures --no-save --package-lock=false node-tikzjax@1.0.5 @resvg/resvg-js@2.6.2 svgo@3.3.5
NODE_PATH="$PWD/build/figures/node_modules" node doc/render-figures.cjs
```

</details>

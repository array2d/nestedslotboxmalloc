# nestedslotboxmalloc

[![Build and test](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml/badge.svg)](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml) · [C11 implementation](include/nestedslotboxmalloc/nestedslotboxmalloc.h) · [Worked example](tutorial/01_basic.c) · [Model checks](tutorial/18_model_check.c) · [Benchmarks](benchmark/README.md) · [License](LICENSE)

**The Nested Slot Box Model**

**Abstract.** A box divides a range of bytes into equal slots. One slot can contain a smaller box, and one object can occupy several adjacent slots. The allocator keeps the descriptions of all boxes in the **Head**. The **Body** contains only application bytes. The two regions can live in separate mappings or at opposite ends of a single allocation. Both layouts give the same object offsets.

## 1. How one box describes another

In a 32 KiB Body, allocate **A 23 (24) bytes** and then **B 600 (1024) bytes**. The first number is the requested size. **Parentheses show the total bytes occupied after padding.**

For every request, nestedslotboxmalloc rounds the size up to a multiple of the slot width $8N^n$ bytes. With $N=64$, it chooses the smallest $n\ge 0$ that fits the object in at most 63 slots.

* **A** occupies three 8-byte slots in a child box inside root slot 0. The last slot holds seven data bytes and one padding byte.
* **B** would need 75 slots of 8 bytes, so it uses two 512-byte root slots. The second slot holds 88 data bytes and 424 padding bytes.

![The blue Head has a root nodehead and a child nodehead. In the orange Body, nodebody 0 spans 32 KiB and nodebody 1 covers its first 512 bytes. A requests 23 bytes (24 occupied) at offset 488. B requests 600 bytes (1024 occupied) at offset 31744.](doc/slot-tree.svg)

**Figure 1. Separate mappings, one nested structure.** Each dashed arrow pairs a blue `nodehead` with the orange `nodebody` it describes. The lower orange row magnifies slot 0 of the upper row. Both rows refer to the same bytes. [TikZ source](doc/slot-tree.tex) · [Worked example](tutorial/01_basic.c)

| Term | Meaning in the [original model](doc/n-slots-box-obj-model.md) | Example |
| --- | --- | --- |
| **nodehead** | A fixed-size record in the Head. It stores slot states, child indices and capacity summaries. | Record 0 identifies record 1 as the child of slot 0. |
| **nodebody** | The interval in the Body covered by that box. Subdivision assigns a finer interpretation to existing bytes. | The root covers $[0,32768)$. Its child covers $[0,512)$. |

**Concurrency boundary.** The allocator synchronizes the Head across processes and threads. The application controls every Body read and write, including when to publish an offset and when it is safe to free it.

### From slot numbers to byte offsets

Let $N=64$ and let $B_k$ denote the span of a level-$k$ box. Level zero is an eight-byte unit. Every higher level consists of $N$ equal slots, each as wide as a box one level below.

$$
B_0=8,\qquad B_k=N B_{k-1}=8N^k.
$$

New child boxes take the lowest free slot. An object takes the highest starting slot where its whole run fits. If a box starts at Body offset $b$ and the run starts at slot $s$, the object begins at $b+sB_{k-1}$. A nested path adds one such term per level.

$$
\begin{aligned}
o_A &= 0\cdot512 + 61\cdot8 = 488,\\
o_B &= 62\cdot512 = 31744.
\end{aligned}
$$

| Operation | Placement | Body offset | Requested (occupied) bytes | Padding bytes |
| --- | --- | ---: | ---: | ---: |
| Allocate A | Child slots 61–63 | 488 | 23 (24) | 1 |
| Allocate B | Root slots 62–63 | 31744 | 600 (1024) | 424 |
| Free A | Return child slots 61–63 | 488 | — | — |
| Allocate 8 bytes | Reuse child slot 63 | 504 | 8 (8) | 0 |

To reverse the calculation for A, drop the three alignment bits from 488. The remaining slot indices, written in two groups of six bits, are `000000 111101`. The first group selects root slot 0. The second selects child slot 61. Its start marker gives a length of three slots. A size query at offset 488 returns 24. At offset 496 it returns zero because that slot lies inside A.

## 2. Two ways to place Head and Body

Choose the layout at initialization. Both entry points use the same Head format and the same allocation, size and release operations. No layout flag or Body pointer is stored in the Head.

| Layout | Initialization call | Success | Failure |
| --- | --- | --- | --- |
| Separate | `nestedslotboxmalloc_initialize(head, head_size, body_size)` | Zero | −1 |
| Contiguous | `nestedslotboxmalloc_initialize_contiguous(region, region_size, body_size)` | Local Body base | `NULL` |

### Separate mappings

The caller supplies an independent base address for each region. The allocator needs only the length of the Body, so a process can manage space without mapping any object bytes. For example, a process can put the Head in one shared file and the Body in another.

```c
uint8_t body[32768];
size_t head_size = nestedslotboxmalloc_metadata_size(4096);
void *head = calloc(1, head_size);
if (nestedslotboxmalloc_initialize(head, head_size, sizeof(body)))
    return EXIT_FAILURE;
```

### One contiguous mapping

Let $L$ be the low address, $T$ the region length, $R=L+T$ the exclusive end and $B$ the requested Body size. Reserve the **Head upward from the low end** and the **Body downward from the high end**. The two regions meet at $R-B$.

$$
\begin{aligned}
H &= T-B,\\
\mathrm{Head} &= [L,L+H),\\
\mathrm{Body} &= [R-B,R).
\end{aligned}
$$

![Blue Head extends right from the low address and orange Body extends left from the high end. They meet at R minus B. The lower diagram expands the Head and locates nodes 0 and 1.](doc/node-pool.svg)

**Figure 2. One allocation on Ubuntu x86-64.** The arrows show how the caller's region is divided at initialization. The boundary stays fixed. Slot selection within a box follows Figure 1 in both layouts. Widths are schematic. [TikZ source](doc/node-pool.tex)

```c
const size_t body_size = 32768;
size_t head_size = nestedslotboxmalloc_metadata_size(4096);
size_t region_size = head_size + body_size;
uint8_t *region = calloc(1, region_size);
uint8_t *body = nestedslotboxmalloc_initialize_contiguous(region, region_size, body_size);
if (!body) return EXIT_FAILURE;
void *head = region;
```

Supply an eight-byte-aligned region with a length divisible by eight. The wrapper checks the bounds, computes $H$ and invokes the separate initializer on the prefix. All remaining bytes after reserving the Body belong to the Head. With a 37,040-byte region and a 32,768-byte Body, the first Body byte is at 4,272. Object A begins at byte $4272+488=4760$ of the mapping. Its **Body offset remains 488**.

On attachment, use the local mapping's base and the same lengths to obtain `body = region + (region_size - body_size)`. Only the creator initializes the Head. A consumer can then use `nestedslotboxmalloc_data_pointer(body, offset)` in either layout. The [cross-process test](tutorial/05_multiprocess.c) remaps each layout at a different virtual address.

### Inside the blue region

The [blockmalloc v0.2.0](https://github.com/array2d/blockmalloc/releases/tag/v0.2.0) pool stores nodeheads. Its own two-byte headers in Figure 2 track the pool's blocks. Every byte of that pool, including its payload array, belongs to the Head.

A pool of $P=4096$ bytes has room for $C$ records of 480 bytes with two-byte block headers. Let $D$ be the start of the record array relative to the pool.

$$
C=\left\lfloor\frac{4096}{480+2}\right\rfloor=8,\qquad
D=P-480C=256.
$$

The pool starts at byte 176 on this host. The eight block headers occupy 16 bytes, followed by a 240-byte gap. Record $i$ begins at $176+D+480i$ relative to the Head. The two active records start at 432 and 912. The process-shared mutex changes size across platforms. On macOS arm64 the same pool needs a 4,296-byte Head. Always compute the size on the target platform.

The node budget limits subdivision independently of free data space. In a 2 MiB Body, an eight-byte allocation needs a root, an intermediate box and a leaf. A two-node pool can still represent a 512-byte object, but cannot represent that eight-byte object.

## 3. Why one more byte can double the reservation

For a positive request of $r$ bytes, choose the lowest level $k\ge1$ at which the request fits in at most 63 slots. A full group of 64 slots has exactly the width of one slot at the next level.

$$
m_k = \left\lceil \frac{r}{B_{k-1}} \right\rceil,
\qquad 1\le m_k\le 63,
\qquad C(r)=m_k B_{k-1}.
$$

![From 481 through 504 bytes the reservation rises by eight bytes per step. Requests from 505 through 512 reserve 512 bytes. At 513 the reservation jumps to 1024.](doc/request-rounding.svg)

**Figure 3. The level changes at 505 bytes. The large jump comes eight bytes later.** The vertical axis skips part of the interval from 512 to 1024. [Figure source](doc/request-rounding.tex)

At 504 bytes the object fills 63 small slots. At 505 bytes it moves up a level and occupies one 512-byte slot, wasting seven bytes. At 513 bytes it needs two such slots, leaving **511 bytes** unused inside the allocation. For any request, padding is $C(r)-r$ bytes. In Figure 1, A has $24-23=1$ byte of padding and B has $1024-600=424$. The allocator retains the rounded capacity, so callers that need the original length must store it themselves.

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
separate    A 23 (24) at 488    B 600 (1024) at 31744    replacement at 504
contiguous  A 23 (24) at 488    B 600 (1024) at 31744    replacement at 504
```

Both layouts require a fresh, zeroed, eight-byte-aligned Head. In the examples above, call `nestedslotboxmalloc_destroy(head)` after all users have stopped, then free the original allocation. In contiguous mode, `body` points inside `region` and must never be freed separately.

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
| Do the layouts agree? | [Basic example](tutorial/01_basic.c) checks identical offsets, capacity and reuse. [Layout checks](tutorial/18_model_check.c) verify both boundaries and that allocator operations leave the Body untouched. |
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

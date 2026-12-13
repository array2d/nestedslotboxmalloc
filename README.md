# slotsboxmalloc

[![Build and test](https://github.com/array2d/slotsboxmalloc/actions/workflows/ci.yml/badge.svg)](https://github.com/array2d/slotsboxmalloc/actions/workflows/ci.yml) · [C11 implementation](include/slotsboxmalloc/slotsboxmalloc.h) · [Worked example](tutorial/01_basic.c) · [Model checks](tutorial/18_model_check.c) · [License](LICENSE)

**Variable-size allocation with stable byte offsets in a 64-way tree**

**Abstract.** How can two processes find the same object when they map its storage at different addresses? slotsboxmalloc gives each object a byte offset into a caller-owned data region. A separate tree records which ranges are occupied. Each node divides a range into 64 equal slots, so six bits of an offset select the next slot. We trace two allocations through this tree and show where the design spends space. A 513-byte request reserves 1024 bytes, and even an empty data region can reject an 8-byte request if the tree runs out of nodes.

## 1. Two objects in 32 KiB

Start with 32,768 bytes of data. The root divides them into 64 slots of 512 bytes each. A node can give a slot to a child, which subdivides it again, or give consecutive slots to an object. New children take the lowest free slot. Objects take the highest starting position where their entire run fits.

![Root slot 0 expands into 64 smaller slots. The first object occupies child slots 61 through 63. The second occupies root slots 62 and 63.](doc/slot-tree.svg)

**Figure 1. The tree after requests for 23 and 600 bytes.** Each row numbers its own slots from zero. The lower row magnifies just the first 512 bytes of the upper row. [Figure source](doc/slot-tree.tex)

| Operation | Placement | Byte offset | Reserved bytes |
| --- | --- | ---: | ---: |
| Allocate 23 bytes | Split root slot 0, use child slots 61–63 | 61 × 8 = 488 | 24 |
| Allocate 600 bytes | Use root slots 62–63 | 62 × 512 = 31744 | 1024 |
| Free the first object | Return child slots 61–63 | 488 | 0 |
| Allocate 8 bytes | Reuse child slot 63 | 63 × 8 = 504 | 8 |

The [example](tutorial/01_basic.c) writes a pattern to the second object and checks both ends after reuse. The second object stays at offset 31744. Each process adds that offset to its own data base address. The offset is valid only for the lifetime of that allocation.

**Reading the tree backwards.** Drop the three alignment bits of 488 to obtain 61. In two groups of six bits this is `000000 111101`. The first group selects root slot 0. The second selects child slot 61. The start marker there records a length of three, so `slotsboxmalloc_allocated_size` returns 24. Offset 496 reaches the next slot, which has no start marker, and the size query returns zero.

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

## 3. How much metadata buys a tree?

The caller supplies two disjoint regions. The data region holds application bytes. The metadata region holds the allocator settings, a block allocator record and lock for each shard, and a pool of tree nodes per shard. A node contains two 64-bit masks, slot states, child indices and capacity summaries. All nodes have the same size regardless of the data range they describe.

![A 4264-byte metadata region contains 40 bytes of settings, two 64-byte records and a 4096-byte pool. Headers start at zero and the eight nodes start at offset 256 within that pool.](doc/node-pool.svg)

**Figure 3. Metadata for the example on 64-bit macOS and Ubuntu.** The lower row expands the pool. Widths are schematic. The numbered blocks hold tree nodes, and application data lives outside this drawing. [Figure source](doc/node-pool.tex)

[blockmalloc v0.2.0](https://github.com/array2d/blockmalloc/releases/tag/v0.2.0) fits eight 480-byte nodes and eight 2-byte headers in 4096 bytes. The headers occupy bytes 0–15. The node array begins at $4096 - 8 \times 480 = 256$, leaving a 240-byte gap. The implementation asks `block_payload_offset` for the start of the array once per shard context. Each child index then selects an ordinary array element.

The root occupies node 0. Figure 1 uses one more node to subdivide root slot 0, leaving six nodes for further subdivisions. This budget limits which requests can succeed. In a **2 MiB** data region an 8-byte allocation needs a root, an intermediate node and a leaf. A pool with room for only two nodes can still allocate 512 bytes, but it cannot represent that 8-byte object.

## 4. Search, reuse and concurrency

**Finding a run.** A free bit marks an available slot. A second mask identifies slots that point to children. For a run of two slots, intersecting the free mask with itself shifted right by one leaves a bit at each possible start. Repeated shifts and intersections extend the test to longer runs. The highest surviving bit gives the placement in Figure 1.

**Skipping subtrees.** Each parent records the largest capacity advertised by each child as a level and a slot count. One slot at the next level is larger than 63 at the current level, so comparing the packed integers preserves capacity order. Attaching a child consumes a parent slot and can shorten the parent's longest free run. The allocator propagates a changed capacity up the tree until an ancestor's summary stays the same.

**Reusing a path.** Each shard remembers a recent node at each of the first three levels. Freeing an object restores its slots and can leave the empty child available for reuse. Under pressure, the allocator can reclaim empty descendants. It performs whole-tree reclamation before descending so a recursive search cannot detach its own node. A lookup follows at most one path. An allocation may visit several subtrees or reclaim an entire tree.

**Sharing the region.** With default settings, initialization selects 64 shards when each can cover at least 2 MiB of data and hold at least 32 nodes. Otherwise it uses one shard. Each shard has its own tree and lock. Allocation tries available locks starting at the thread's preferred shard, then makes a blocking pass. The offset identifies the shard for size queries and frees. Callers synchronize access to object contents and lifetime.

One object must fit in a contiguous run within one shard. The upper bound is **63/64 of a shard**. With 128 MiB of data and 64 shards, that is 2,064,384 bytes. Free space in other shards cannot extend a run.

## 5. Reproducing the results

From the repository root, use a C11 compiler, `jq` and an authenticated GitHub CLI. The [dependency script](ci/deps.sh) extracts only the header pinned in [deps.json](deps.json). Define both implementation macros in exactly one translation unit. No separate blockmalloc library is needed.

```sh
./ci/deps.sh
cc -std=c11 -Iinclude -Ibuild/dependencies/include \
  -DBLOCKMALLOC_IMPLEMENTATION -DSLOTSBOXMALLOC_IMPLEMENTATION \
  tutorial/01_basic.c -o build/slotsboxmalloc-example
./build/slotsboxmalloc-example
```

```text
first=488 second=31744 replacement=504
```

For a new arena, choose a data size of $8 \cdot 64^k$ bytes for an integer $k \ge 1$. Use `slotsboxmalloc_metadata_size(data_size, node_pool_size)` to budget a node pool per shard. Supply zeroed, 8-byte-aligned metadata and call `slotsboxmalloc_initialize` once before sharing it. Check the return value for zero.

Check `slotsboxmalloc_allocate` against `SLOTSBOXMALLOC_ALLOCATION_FAILURE` before calling `slotsboxmalloc_data_pointer`. Offset zero is valid. The pointer helper adds the offset to the supplied base without checking ownership. Pass the original live offset to `slotsboxmalloc_free`.

**Migration.** Include `<slotsboxmalloc/slotsboxmalloc.h>` and rebuild callers with the full `slotsboxmalloc_` names. The new node array changes the metadata format. Initialization rejects an old signature. Migrate live objects using the original reader before switching to a fresh arena.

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
| Do node indices stay inside the pool? | [Node pools](tutorial/18_model_check.c) checks alignment, the last array boundary, 2- and 4-byte headers, and one and 64 shards. |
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

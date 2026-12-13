# Nested Slot Boxes for Process-Shared Memory

**Allocation by offset and a comparison with two Boost.Interprocess algorithms**

[Implementation](../include/nestedslotboxmalloc/nestedslotboxmalloc.h) · [Evaluation](#5-evaluation) · [Reproduction](#appendix-a-reproduction) · [Original samples](../benchmark/shared-memory.csv) · [Additional experiments](../benchmark/shared-memory-ablation.csv)

## Abstract

Processes that map a shared object at different addresses need a common way to identify it and decide when its bytes can be reused. We describe a fixed-capacity allocator that keeps the allocation tree outside the data region, then compare it with Boost.Interprocess sequential fit and red-black-tree best fit. On one Linux host, sequential fit led with one worker, while nestedslotboxmalloc led at every tested count from two through sixteen workers under both live-set policies [Measured, Tables 2–3]. At sixteen workers, fixing the total number of live objects raised sequential fit throughput by a factor of 12.35 [Derived, Tables 2–3], illustrating how strongly the workload shapes the comparison.

**Keywords** · shared memory · dynamic storage allocation · interprocess synchronization · fragmentation · relative addressing

## 1. Introduction

A producer writes a record into a shared mapping. A consumer maps that file at a different virtual address, reads the record and releases its storage. Passing the producer's pointer would make the consumer depend on the producer's address space. Passing a byte offset lets the consumer compute a local pointer. A separate problem remains. Both processes must agree about which byte intervals are live, including the instant at which a released interval can change hands.

One design decision affects both the address calculation and the cost of synchronization. Where does the allocator store its account of free space? Boost.Interprocess can maintain free blocks in a linked list or a size-ordered tree within the shared segment [3]. A service that must keep allocator records out of the application byte range needs a different layout. In nestedslotboxmalloc, a **Head** stores all allocation metadata. A **Body** contains only application data. A process can manage the Head without mapping the Body.

A second decision concerns evaluation. Holding the number of live objects **per worker** constant changes two things as concurrency rises. More processes contend for the same allocator, and the allocator tracks more live objects. We repeat the comparison with a fixed **aggregate** object count to measure how the ranking and its magnitude depend on that choice.

This paper makes three contributions.

1. We derive the relationship between a nested slot path, its allocated interval and its padding, and give a non-overlap argument (sections 2–3).
2. We compare the same replacement workload across three process-shared allocators under two live-set policies (Figure 4 and Tables 2–3).
3. We remove shared placement hints in a controlled build and separately measure the cost of transferring object ownership through a pipe (Tables 4–5).

**Evidence convention.** [Measured] denotes observations from a named run or executable check. [Derived] denotes arithmetic, a proof or a model consequence. [Source] denotes an implementation choice or a published description. A label on a table, figure or paragraph applies to its contents. Throughput ratios use the underlying durations before rounding.

## 2. Model and representation

### 2.1 Slots, boxes and offsets

A **box** describes a contiguous Body interval. It partitions that interval into equal **slots**. Each slot is free, belongs to an object, or describes a smaller box that spans the full slot. A **nodehead** is the record for a box in the Head. Its **nodebody** is the interval it describes. Creating a child adds one record and reinterprets the parent slot at finer granularity. It adds no bytes to the Body.

**Table 1a. A path specifies an interval using only slot indices and widths.** [Source] The notation below follows the [C implementation](../include/nestedslotboxmalloc/nestedslotboxmalloc.h).

| Symbol | Meaning |
| --- | --- |
| $N$ | Slots per box, fixed at 64 |
| $u$ | Minimum allocation unit, 8 bytes |
| $K$ | Root level, a positive integer |
| $B_k$, $w_k$ | Span of a box at level $k$ and width of one of its slots, in bytes |
| $r$, $m$, $C(r)$ | Requested bytes, number of occupied slots and reserved bytes |
| $s_j$ | Slot index at level $j$, counted from zero |
| $o$, $a_p$ | Body-relative byte offset and local Body base in process $p$ |

[Derived] Level zero spans one allocation unit, $B_0=u$. For a box at level $k\geq 1$,

$$
B_k=uN^k,\qquad w_k=B_{k-1}. \tag{1}
$$

The Body must span one complete root box. A child in slot $s_j$ contributes $s_j w_j$ bytes to the path. The last index $s_k$ selects the first slot of the object. For a live object, process $p$ computes

$$
\begin{aligned}
o&=\sum_{j=k}^{K} s_j w_j,\\
\operatorname{address}_p(o)&=a_p+o.
\end{aligned} \tag{2}
$$

The allocator never moves a live object. Its offset stays fixed until release. Only $a_p$ changes when a process remaps the Body. The application must identify the correct arena and ensure the object is still live. Two successive allocations can return the same offset.

![Blue records in the Head correspond to orange intervals in the Body. Root slot zero expands into a child, while slots 62 and 63 hold B.](slot-tree.svg)

**Figure 1. Two records describe nested intervals in one Body.** [Derived, equations 1–2] Blue denotes nodeheads and orange denotes nodebodies. The lower row magnifies the first root slot. Parentheses give the occupied length including padding. [Figure source](slot-tree.tex) · [Executable example](../tutorial/01_basic.c)

[Derived] In Figure 1, a 32 KiB Body has 64 root slots of 512 bytes. In the notation *requested (occupied)*, **A 23 (24) bytes** creates a child in slot 0 and takes child slots 61–63. **B 600 (1,024) bytes** takes root slots 62–63. Each path gives a starting offset and a half-open interval of reserved bytes.

$$
\begin{aligned}
o_A &= 0\cdot512+61\cdot8=488,\\
I_A &= [488,512),\\
o_B &= 62\cdot512=31744,\\
I_B &= [31744,32768).
\end{aligned} \tag{3}
$$

[Measured] The [basic example](../tutorial/01_basic.c) checks these offsets in both layouts. A capacity query at 488 returns 24. A query at 496 returns zero because 496 is inside A. Freeing A and requesting eight bytes reuses slot 63 at offset 504.

### 2.2 Two memory layouts

[Source] The creator calls `nestedslotboxmalloc_initialize(memory, memory_size, body_size, layout)` once. With `NESTEDSLOTBOXMALLOC_SEPARATE`, the supplied memory covers only the Head. A process may map a different file for the Body. With `NESTEDSLOTBOXMALLOC_CONTIGUOUS`, the same call reserves the Body at the high end of one region and gives the low prefix to the Head. The boundary stays fixed after initialization.

[Derived] Let $L$ be the low address of a contiguous region of $T$ bytes, $R=L+T$ its exclusive end and $H$ the Head length. Figure 2 labels the root span $B_K$ as $B$. Then

$$
\begin{aligned}
H&=T-B_K,\\
\mathrm{Head}&=[L,L+H),\\
\mathrm{Body}&=[R-B_K,R).
\end{aligned} \tag{4}
$$

![A contiguous mapping reserves a blue prefix for the Head and an orange suffix for the Body. The magnified Head shows control fields and the node pool.](node-pool.svg)

**Figure 2. The same offset works after moving the mapping.** [Measured sizes, derived addresses] On Ubuntu x86-64, a 4,096-byte node pool gives a 4,272-byte Head. In the illustrated 37,040-byte mapping, A starts 4,760 bytes from the mapping base and 488 bytes from the Body base. The drawing is schematic. [Figure source](node-pool.tex)

[Source] A [blockmalloc pool](../deps.json) supplies fixed-size nodeheads. The tree stores indices into its record array. Process-local code reconstructs the array address from the local Head mapping. The shared mutex contributes to the platform-dependent Head size. Every participant must use a compatible layout.

[Derived] For the pool in Figure 2, each record occupies 480 bytes and its pool header takes two bytes. The capacity is $\lfloor4096/(480+2)\rfloor=8$. The array begins $4096-8\cdot480=256$ bytes into the pool. Headers occupy the first 16 bytes, leaving a 240-byte gap. With a 176-byte prefix before the pool, records 0 and 1 start at Head offsets 432 and 912. Larger pools can use wider block headers. The [pool tests](../tutorial/18_model_check.c) check both widths used in these examples.

### 2.3 Rounding and the cost of a level change

[Derived] An object can occupy at most $N-1$ consecutive slots of one box. A run of $N$ slots would occupy exactly one slot of the next level. For a positive request, consider integer levels $j$ from 1 through $K$. Choose the smallest level $k$ that can hold the request and round up to a multiple of its slot width.

$$
\begin{aligned}
k&=\min\lbrace j:r\leq(N-1)w_j\rbrace,\\
m&=\left\lceil r/w_k\right\rceil,\\
C(r)&=m w_k,\\
0&\leq C(r)-r<w_k.
\end{aligned} \tag{5}
$$

If the set is empty the request fails, even in an empty Body. The largest representable object is $(N-1)B_K/N$. A representable request can still fail because of fragmentation or exhausted node storage (section 3.3).

![Reservation steps near the 512-byte boundary. At a request of 513 bytes the reserved capacity jumps to 1024 bytes.](request-rounding.svg)

**Figure 3. Increasing a request from 512 to 513 bytes doubles its reservation.** [Derived, equation 5] The horizontal axis shows requested bytes and the vertical axis shows reserved bytes with a marked break. The level already changed at 505 bytes. [Figure source](request-rounding.tex)

[Derived] The last eight-byte-slot run holds $63\cdot8=504$ bytes. The next request takes a 512-byte slot. A 513-byte request takes two, leaving 511 padding bytes. In Figure 1, B would require 75 eight-byte slots, so the same rule leaves $1024-600=424$ bytes unused. A caller that needs the original length must retain it separately.

[Source] A 64-slot box lets one 64-bit word describe free slots. The [fan-out study](n_analysis.csv) models a trade-off between depth and bitmap scans. It permits partial roots and uses an earlier metadata estimate. Its operation counts are model outputs, and the measurements below use only complete roots with $N=64$.

## 3. Allocation, isolation and failure

### 3.1 Finding a run

[Source] A node records a free-slot bitmap, a child bitmap, object-start markers, child indices and capacity summaries. Each object-start marker encodes a run length. A free bit alone tells the allocator whether it can reuse a slot. A lookup needs the start marker to distinguish an object base from an interior address.

[Derived] Write $F$ for the free bitmap, with bit $i$ corresponding to slot $i$. Let $R_m$ mark the legal starts of a run of length $m$. The operator $\wedge$ denotes bitwise AND. Right shifts insert zeros, so no bit can describe a run that crosses the box boundary.

$$
\begin{aligned}
R_m&=\bigwedge_{i=0}^{m-1}(F\gg i),\\
R_{2m}&=R_m\wedge(R_m\gg m).
\end{aligned} \tag{6}
$$

The highest set bit gives the chosen start. The implementation doubles the tested length and intersects overlapping runs for the remainder. A single contiguous interval has a shorter path based on its two boundaries. For subdivision, the allocator chooses the lowest free slot in the parent.

[Source] A box advertises the larger of its own longest available run and its largest child summary. A pair of level and run length orders these capacities because one higher-level slot exceeds any representable lower-level run. A summary can rule out a subtree. A promising summary alone cannot guarantee a placement when a new node is needed.

**Algorithm 1. A successful allocation reserves one run while the Head mutex is held.** [Source] This is the search order in [`nestedslotboxmalloc_place_object`](../include/nestedslotboxmalloc/nestedslotboxmalloc.h). A search at the target level tries a run in the current box. Higher levels visit qualifying children from the preferred child, wrapping once, then subdivide a free slot if the pool can supply the missing path.

```text
allocate(request)
    reject zero or a request larger than the root limit
    compute the level and run length from equation (5)
    lock the Head
    try the shared recent box for that level, if present
    if still unplaced and the root advertises enough capacity
        search from the root
    if still unplaced and the tree has children
        reclaim empty descendants from the leaves upward
        retry from the root once if reclamation freed a slot
    publish the chosen box on a successful tree search when eligible
    unlock the Head
    return the Body offset or the allocation failure sentinel
```

[Source] A placement clears the selected bits and writes a start marker. A release clears that marker and restores exactly the recorded run. Both propagate capacity changes toward the root until the parent summary stops changing. The Head remembers one recent box index and base offset for each of the lowest three levels. Reclamation invalidates a matching hint before returning a node to the pool. All processes see these hints. The ablation in section 5.3 suppresses their publication.

[Derived] An offset lookup follows at most $K$ box records on a root traversal. An allocation can inspect siblings, and a failed search can traverse all active nodes during reclamation. With fixed fan-out and $M$ active nodes, the worst-case traversal costs $O(M)$, excluding time waiting for the lock. Bounded depth alone does not imply bounded waiting time.

### 3.2 Why live intervals stay disjoint

[Derived] Assume a fresh tree, serialized metadata operations, and exactly one release of each live object by its owner. Within a box, free slots, child slots and live object runs partition its slots. The root initially has only free slots. Each transition preserves the partition.

* **Placement** consumes a run selected by equation (6) or the equivalent contiguous-interval test. Every consumed bit was free.
* **Subdivision** removes a free parent slot and gives its exact interval to a new empty child. No sibling interval changes.
* **Release** returns the run described by a live start marker. It cannot release part of a different run.
* **Reclamation** returns a parent slot only after its child has no objects or descendants. Reusing the record changes no live interval.

Induction over operations and depth gives pairwise disjoint live intervals. Equation (2) preserves their relative positions under remapping. This argument assumes valid ownership and intact metadata. It does not establish that every feasible request will succeed.

[Source] The allocator locks the Head for allocation, release and capacity lookup. A capacity lookup is a snapshot. The application writes the Body, publishes an offset through a synchronized channel and waits for the last reader before release. An old offset can name a different object after reuse. An offset conveys neither ownership nor a generation number.

### 3.3 Boundary and failure cases

**A free byte count cannot establish allocatability.** [Measured] In the [model checks](../tutorial/18_model_check.c), a 2 MiB Body with a two-record pool can represent a 512-byte object. An eight-byte object requires a third record and fails after the first object is released. The test then obtains the 512-byte object again. This is a Head capacity limit.

**A disconnected run can mislead a summary.** [Derived] The bitmap `0x80000000ffffffff` has 32 adjacent low bits and one isolated high bit. A counter that starts at one and then adds 32 reports 33. The implementation assigns 32 when that candidate exists. [Measured] The regression test checks 1,953 placements of runs of length 1 through 62 with an isolated high slot, including the case above.

**A dead owner can invalidate the arena.** [Source] On Linux the allocator uses a robust process-shared mutex. A process detecting owner death leaves the mutex unrecoverable and aborts. [Measured] The Linux model test forces the owner to exit and checks for both the next process's abort and the unrecoverable mutex state. This detects interrupted ownership. It cannot restore a partly modified tree. On macOS a process can remain blocked after an owner dies. The application must supervise users and rebuild the arena from a consistent source.

## 4. Experimental design

### 4.1 Allocators and comparison boundary

[Source] All three configurations use one shared arena per case. The [C driver](../benchmark/shared-memory.c) runs the same replacement loop for nestedslotboxmalloc and the [Boost adapter](../benchmark/boost-interprocess.cpp). The adapter constructs `basic_managed_external_buffer` with `mutex_family` for each algorithm and converts addresses to segment handles and back. A handle identifies the byte position relative to the segment.

**Table 1b. All three configurations share an arena, but their metadata budgets differ.** [Source] The sizes below are mapping lengths.

| Configuration | Free-space search | Mapping budget |
| --- | --- | --- |
| nestedslotboxmalloc | Nested slot bitmaps, capacity summaries and shared recent-box hints | 128 MiB Body plus a separate Head containing a 4 MiB node pool |
| Boost.Interprocess `rbtree_best_fit` | A size-ordered red-black tree supplies the lower bound for the requested block size [3] | 128 MiB including metadata |
| Boost.Interprocess `simple_seq_fit` | Traverses a singly linked list of free blocks until a block satisfies the request [3] | 128 MiB including metadata |

Here and below, “native” refers to nestedslotboxmalloc. It has a larger total mapping. All comparisons concern completed operations at these budgets. We did not measure physical footprint. The benchmark uses the library synchronization policies, including bounded retries before the native blocking mutex and the Boost algorithms' own locks. Each allocator processes one object per call.

### 4.2 Host, trace and timing

[Measured configuration] Ubuntu 22.04.5, Linux 6.8.0-110-generic, Intel Core i9-9900KF, eight physical cores and sixteen logical processors, GNU C and C++ 11.4.0, glibc 2.35, Boost 1.74.0 and CMake 3.22.1. Release builds use `-O3 -DNDEBUG` and C11 for the C translation units. The affinity mask spans logical processors 0–15. Workers may migrate within this mask.

[Source] Each worker starts a 32-bit xorshift generator with seed $123456789+i$ for zero-based worker index $i$. It draws 8,192 sizes by indexing the following byte sequence with the generator output modulo the sequence length.

```text
8, 23, 64, 128, 256, 504, 505, 512, 513, 600, 1024, 2048, 4096
```

Each worker fills its live set and runs one trace for warm-up. It then cycles through positions in groups of 16, checking the old endpoint markers, freeing 16 objects individually, allocating 16 replacements individually and writing each replacement's first and last bytes. One **replacement** counts one object freed and one obtained. A worker owns the same positions throughout. The parent releases the final live objects after all children exit.

[Source] The parent reads the monotonic clock just before signaling the workers. Each worker records its finish before a final verification pass. The elapsed duration ends at the last such timestamp. Initialization, warm-up and teardown fall outside the interval. Failure to obtain an object or a mismatched marker aborts the run.

### 4.3 Workloads and estimators

[Source] Each run divides 1,048,576 replacements evenly among $p$ workers, where $p\in\lbrace 1,2,4,8,16\rbrace$. The two policies set the number of live positions per worker, $\ell(p)$, as follows.

$$
\begin{aligned}
\ell_{\text{per worker}}(p)&=1024,\\
\ell_{\text{fixed total}}(p)&=1024/p.
\end{aligned} \tag{7}
$$

The live set here means the number of allocated positions between groups. The number of bytes varies with the trace. The fixed-total experiment also shortens the time between visits to the same position as $p$ increases.

[Derived] For run $j$, let $n_j$ count completed operations and $t_j$ denote elapsed nanoseconds. The rate $x_j$ is in millions of operations per second. Sort the seven rates within each configuration in ascending order. We report the median and the lower and upper quartiles obtained by excluding the median from the two halves.

$$
\begin{aligned}
x_j&=\frac{1000 n_j}{t_j},\\
Q_{25}&=x_{(2)},\\
Q_{50}&=x_{(4)},\\
Q_{75}&=x_{(6)}.
\end{aligned} \tag{8}
$$

We use ratios of medians. The numerator and denominator always refer to the same worker count and live-set policy unless explicitly comparing policies. Quartiles describe run-to-run variation. We make no statistical significance claim.

## 5. Evaluation

### 5.1 Which algorithm leads under contention?

![Two log-scale plots of three allocators at one through sixteen workers. The ranking persists when the total live set is held constant. Sequential fit is especially sensitive to live-set size.](shared-memory-throughput.svg)

**Figure 4. Fixing the total object count narrows the gap for sequential fit while preserving the ranking.** [Measured, Tables 2–3] Horizontal ticks double the number of processes. The vertical logarithmic scale shows millions of replacements per second. Panel (a) fixes positions per worker and panel (b) fixes positions across the arena. Each marker is a seven-round median. Numbers at the right show the sixteen-process medians. Lines connect measured points only.

**Table 2. Sequential fit leads at one process, and nestedslotboxmalloc leads at two through sixteen.** [Measured] Each worker retains 1,024 objects. Values are median (lower–upper quartile), in millions of replacements per second. The [original data](../benchmark/shared-memory.csv) contain 105 replacement samples selected by `object_bytes = 0`. The two Boost algorithms and the native allocator ran in separate sessions on the same host.

| Processes | nestedslotboxmalloc | Boost `rbtree_best_fit` | Boost `simple_seq_fit` |
| ---: | ---: | ---: | ---: |
| 1 | 10.001 (9.963–10.024) | 3.731 (3.717–3.733) | **19.516 (19.453–19.550)** |
| 2 | **9.654 (9.587–9.672)** | 1.418 (1.387–1.434) | 0.504 (0.501–0.505) |
| 4 | **8.823 (8.794–8.868)** | 0.978 (0.975–0.984) | 0.252 (0.250–0.257) |
| 8 | **7.407 (7.345–7.474)** | 0.872 (0.867–0.878) | 0.122 (0.121–0.124) |
| 16 | **5.266 (5.259–5.398)** | 0.791 (0.787–0.794) | 0.051 (0.051–0.052) |

[Derived, Table 2] At one process, sequential fit delivered 1.95 times the native rate. At eight processes, the native rate was 8.49 times tree best fit and 60.62 times sequential fit. Yet the native allocator delivered only 52.65% of its one-process rate at sixteen processes. The lead over the other implementations coexists with declining aggregate throughput.

### 5.2 Does the advantage survive a fixed total live set?

**Table 3. Keeping 1,024 objects in the entire arena changes the size of the gap.** [Measured] Same units and quartiles as Table 2. The [supplemental data](../benchmark/shared-memory-ablation.csv) contain 105 samples tagged `fixed_total`. Each worker has 64 live positions at sixteen processes. The order of the three allocators rotates across rounds.

| Processes | nestedslotboxmalloc | Boost `rbtree_best_fit` | Boost `simple_seq_fit` |
| ---: | ---: | ---: | ---: |
| 1 | 9.932 (9.886–10.031) | 3.725 (3.681–3.732) | **19.346 (19.053–19.479)** |
| 2 | **9.804 (9.696–9.853)** | 1.450 (1.426–1.452) | 1.004 (0.992–1.030) |
| 4 | **9.375 (9.317–9.443)** | 0.983 (0.975–1.003) | 0.777 (0.770–0.779) |
| 8 | **8.525 (8.511–8.608)** | 0.881 (0.878–0.886) | 0.666 (0.661–0.668) |
| 16 | **6.552 (6.510–6.642)** | 0.811 (0.805–0.811) | 0.633 (0.631–0.635) |

[Derived, Tables 2–3] At sixteen processes, moving from 16,384 live positions to 1,024 increased the sequential-fit median by a factor of 12.35. The native rate rose from 5.266 to 6.552 million replacements per second. Under the fixed-total policy the native allocator delivered 8.08 times the throughput of the faster Boost algorithm, tree best fit. The sensitivity to live-set policy limits any claim about allocation algorithms in isolation. We recorded neither free-list lengths nor time waiting for locks.

### 5.3 Ablation of shared recent-box hints

[Source] We built the same allocator with `nestedslotboxmalloc_remember_box` returning immediately. In this build the recent box indices stay zero. Both lookup and placement follow the tree. The record layout, mutex, subtree summaries and preferred-child policy remain intact. The control uses the unmodified header. We alternate which build runs first across rounds and retain 1,024 objects per worker.

**Table 4. The benefit of publishing recent-box hints varies with process count.** [Measured] The `control` and `without` rows in the [supplemental data](../benchmark/shared-memory-ablation.csv) form 35 observations per build. Rates use equation (8). [Derived] The last column is $100(T_{\mathrm{control}}/T_{\mathrm{without}}-1)$ percent for median rates $T$.

| Processes | Control | Without hints | Gain with hints |
| ---: | ---: | ---: | ---: |
| 1 | 9.774 (9.675–9.977) | 8.709 (8.633–8.852) | 12.23% |
| 2 | 9.657 (9.531–9.748) | 8.884 (8.737–8.894) | 8.70% |
| 4 | 8.769 (8.601–8.874) | 8.315 (8.239–8.354) | 5.46% |
| 8 | 7.386 (7.325–7.471) | 7.108 (7.048–7.141) | 3.91% |
| 16 | 5.190 (5.168–5.276) | 4.944 (4.929–4.994) | 4.97% |

[Derived, Table 4] At eight workers the relative gain was 3.91%. Removing the hints changes search order and can change subsequent placement. This experiment measures their combined effect. It cannot explain the entire difference between the three implementations in Table 2.

### 5.4 When is sending an offset useful?

[Source] The [handoff experiment](../benchmark/shared-memory.c) uses two processes. The producer fills every byte. In the copy path it sends the entire object through a pipe between two private heap allocations. In the offset path it writes directly into the Body and sends an eight-byte offset through the same kind of pipe. The consumer compares every byte against an independently filled buffer, frees the object and acknowledges every 64 objects. Timing starts after readiness and ends at the final acknowledgment. This experiment uses nestedslotboxmalloc for the shared path. It contains no Boost measurements.

**Table 5. Copying wins at 64 bytes and passing an offset wins at the two larger sizes.** [Measured] Median (lower–upper quartile) in millions of verified transfers per second for the 42 nonzero-size rows of the [original data](../benchmark/shared-memory.csv). The smallest case transfers 65,536 objects per round. Each larger case transfers 64 MiB per round. [Derived] The ratio divides the offset median by the copy median.

| Bytes per object | Copy | Offset | Offset / copy |
| ---: | ---: | ---: | ---: |
| 64 | 3.202 (2.998–3.236) | 2.116 (2.052–2.227) | 0.66× |
| 4,096 | 1.204 (1.102–1.272) | 1.498 (1.359–1.531) | 1.24× |
| 65,536 | 0.083 (0.081–0.086) | 0.305 (0.298–0.314) | 3.68× |

The three tested sizes do not locate a crossover precisely. The measured rates include allocation, payload writes, pipe traffic, verification, acknowledgments and release. A transport with different buffering or a workload that consumes only part of each object may behave differently.

## 6. Related work

Wilson, Johnstone, Neely and Boles distinguish allocation policy from the mechanism that implements it and question the assumptions behind randomized allocator evaluations [1]. That distinction matters here. Slot rounding, the order of placement and the size distribution interact. The trace deliberately exercises the 512-byte boundary in Figure 3. A system with a different size distribution may pay a different padding cost.

Berger and colleagues organize Hoard around per-processor heaps and a global heap, transferring superblocks between them [2]. Their producer-consumer discussion motivates separating local replacement from cross-owner release. The shared arena studied here has one tree and no process-private reserve. We use Hoard as a design reference and make no performance claim about it.

Boost.Interprocess supplies both a sequential free-list allocator and a size-ordered tree within a managed segment [3]. These are useful comparators because both can serve multiple processes operating on a shared pool. The [ordinary heap measurements](../benchmark/README.md) use threads in a single process and answer a different question.

## 7. Limitations

**Hardware and synchronization.** All timed data come from the single Linux host in section 4.2. The affinity mask allows migration and includes hardware threads sharing cores. We measured aggregate throughput, with no per-operation tail latency, fairness, lock wait time or hardware cache counters. A single shared mutex serializes metadata updates even when the target objects are in unrelated subtrees.

**Workload and memory budget.** The synthetic trace cycles through live positions and reuses a short size sequence. The fixed-total control changes the per-worker reuse distance as well as occupancy. The native allocator uses extra metadata space outside its Body. The experiments do not establish behavior under equal total memory budgets, high memory pressure, long-lived fragmentation or a production application trace.

**Addressing and failure.** The timed allocator comparison uses inherited mappings after `fork`. A [separate correctness test](../tutorial/05_multiprocess.c) forces new mapping addresses in each child before releasing the originals. The owner-death test injects an exit while holding the lock. It does not sample failures at every mutation or demonstrate recovery. We assume cooperating processes and externally synchronized object lifetimes.

**Experimental scope.** The original Boost and native samples were collected in separate runs. The fixed-total experiment rotates implementations within each round. The two policies measure sensitivity to the live-set rule. Only the hint experiment in Table 4 changes a single implementation feature.

## 8. Conclusion

On this host and trace, sequential fit delivered the highest one-process throughput. Nested slot boxes led both Boost algorithms at each measured multiprocess count under both live-set policies [Measured, Tables 2–3]. Holding the total position count constant changed the magnitude of the advantage, particularly against sequential fit. For a shared-memory application, the choice also depends on whether metadata can occupy the data segment, how its request sizes fall around slot boundaries and whether a typical handoff merits sending an offset (Figure 3 and Table 5).

## References

1. Paul R. Wilson, Mark S. Johnstone, Michael Neely and David Boles. "Dynamic Storage Allocation: A Survey and Critical Review." *Memory Management*, Lecture Notes in Computer Science, Springer, 1995, pp. 1–116. [DOI](https://doi.org/10.1007/3-540-60368-9_19) · [Manuscript](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f98/doc/dsa.pdf)
2. Emery D. Berger, Kathryn S. McKinley, Robert D. Blumofe and Paul R. Wilson. "Hoard: A Scalable Memory Allocator for Multithreaded Applications." *ACM SIGPLAN Notices* 35(11), 2000, pp. 117–128. [DOI](https://doi.org/10.1145/356989.357000) · [Manuscript](https://people.cs.umass.edu/~emery/pubs/berger-asplos2000.pdf)
3. Ion Gaztañaga. “Memory allocation algorithms." *Boost.Interprocess 1.74.0*, [software documentation](https://www.boost.org/doc/libs/1_74_0/doc/html/interprocess/memory_algorithms.html). The evaluated library uses `boost/interprocess/mem_algo/rbtree_best_fit.hpp` and `boost/interprocess/mem_algo/detail/simple_seq_fit_impl.hpp`.

## Appendix A. Reproduction

### A.1 Inputs and checks

Run from the repository root on the host described in section 4.2. The [dependency script](../ci/deps.sh) requires `jq` and an authenticated GitHub CLI and extracts the pinned blockmalloc header. Install the Boost 1.74.0 development headers or point `CPLUS_INCLUDE_PATH` at their parent include directory. With nonstandard Boost paths, also supply the corresponding Boost root to CMake. Use a processor mask available on the target host and record any changes.

```bash
set -euo pipefail
./ci/deps.sh
cmake -S . -B build/comparison -DCMAKE_BUILD_TYPE=Release -DCOMPARE_BOOST_INTERPROCESS=ON
cmake --build build/comparison --parallel
ctest --test-dir build/comparison --output-on-failure
build/comparison/tutorial/18_model_check 8 50000
taskset -c 0-15 build/comparison/benchmark/shared-memory > build/comparison/shared-memory.csv
```

[Source] The driver emits 105 replacement rows and 42 transfer rows. The full command interleaves the three allocators by round. To run just the C implementation, use `-DCOMPARE_BOOST_INTERPROCESS=OFF`. Keep reruns under `build/` to preserve the published samples. Record the host configuration and exact sources when comparing reruns.

<details>
<summary>Source and data fingerprints (SHA-256)</summary>

```text
e2d2620bfba44fb7baa52a6f513faba3cf8bb20af5c44ddb026c46f603865051  include/nestedslotboxmalloc/nestedslotboxmalloc.h
3e1cf6d46b4e75d56d1a57f7097f71e1634cf0852a850939c7dbdd6b6682685e  build/dependencies/include/blockmalloc/blockmalloc.h
8423d981d1ccf4c1e8f77a6349337cd2982fcc7551bbc622ac012859b06cef00  benchmark/shared-memory.c
53d96b3f6a8b344e5c88cad3931ca50a4596fccc14a1f33689adecc4940dea5b  benchmark/boost-interprocess.cpp
9ff302b4ee2bb8b3f03aba679bf35541e792aa8ca60ed3e197fb50b2d506b358  benchmark/shared-memory.csv
c851e791557a3a36cd7aec57fe25360e97292b03bed9a8e2d8e57b26d089bd3d  benchmark/shared-memory-ablation.csv
```

These identify the source snapshot used for the additional experiments and the data analyzed here. The original Boost run predates the four-argument native initializer. The Boost path uses its own external buffer.

</details>

### A.2 Fixed-total and hint experiments

The Bash recipe below builds temporary variants from the same source files. The fixed-total build sets the number of live positions to $1024/p$ and runs one worker count at a time. The hint experiment changes only the body of `nestedslotboxmalloc_remember_box` in a temporary copy of the header. The driver accepts a round number so the shell can alternate the builds. Both variants omit the pipe experiments. [Measured] Compilation and all 175 additional samples took 94.355 seconds of wall time on the evaluation host, with dependencies already available. This duration is separate from the per-sample timers.

<details>
<summary>Run the additional experiments and write build/shared-memory-ablation.csv</summary>

```bash
set -euo pipefail
work=$(mktemp -d)
header=include/nestedslotboxmalloc/nestedslotboxmalloc.h
mkdir -p "$work/without/nestedslotboxmalloc"
sed '/^    if (level > 3) return;$/s/.*/    return;/' "$header" > "$work/without/nestedslotboxmalloc/nestedslotboxmalloc.h"
flags=(-O3 -DNDEBUG -pthread)
for mode in control without; do
  cc "${flags[@]}" -std=c11 -fPIC -shared -I"$work/$mode" -Iinclude \
     -Ibuild/dependencies/include src/nestedslotboxmalloc.c -o "$work/$mode.so"
done
sed -e 's/int main(void)/int main(int count, char **arguments)/' \
    -e 's/unsigned round = 1; round <= 7/unsigned round = atoi(arguments[1]); round <= (unsigned)atoi(arguments[1])/' \
    -e '/^        const size_t sizes\[\] = {64, 4096, 65536};/,/^        }/d' \
    benchmark/shared-memory.c > "$work/driver.c"
cc "${flags[@]}" -std=c11 -Iinclude -c "$work/driver.c" -o "$work/driver.o"
for mode in control without; do
  cc "${flags[@]}" "$work/driver.o" "$work/$mode.so" -o "$work/$mode-test"
done
c++ "${flags[@]}" -c benchmark/boost-interprocess.cpp -o "$work/boost.o"
for workers in 1 2 4 8 16; do
  sed -e "s/live_count = 1024/live_count = $((1024 / workers))/" \
      -e "s/workers = 1; workers <= maximum_workers/workers = $workers; workers <= $workers/" \
      "$work/driver.c" > "$work/fixed.c"
  cc "${flags[@]}" -std=c11 -Iinclude -DCOMPARE_BOOST_INTERPROCESS \
     -c "$work/fixed.c" -o "$work/fixed.o"
  c++ "${flags[@]}" "$work/fixed.o" "$work/boost.o" "$work/control.so" -o "$work/fixed-$workers"
done
sample() {
  taskset -c 0-15 "$work/$1" "$round" | sed "1d;s/^/$2,/"
}
{
  echo 'experiment,round,operation,processes,object_bytes,objects,elapsed_nanoseconds,million_objects_per_second'
  for round in {1..7}; do
    order=(control without)
    if (( round % 2 == 0 )); then order=(without control); fi
    for mode in "${order[@]}"; do sample "$mode-test" "$mode"; done
    for workers in 1 2 4 8 16; do sample "fixed-$workers" fixed_total; done
  done
} > build/shared-memory-ablation.csv
```

</details>

### A.3 Data and figures

The repository includes all 322 timing rows used in Tables 2–5. The two data files together contain 46 groups of seven rounds. The original file uses `operation`, `processes` and `object_bytes` as a group key. The additional file adds `experiment`. The output of the following standard-library Python program gives the unrounded input for each table cell.

```python
import csv
from collections import defaultdict
from pathlib import Path

groups = defaultdict(list)
for path in Path("benchmark").glob("shared-memory*.csv"):
    with path.open() as samples:
        for row in csv.DictReader(samples):
            key = (row.get("experiment", "original"), row["operation"],
                   int(row["processes"]), int(row["object_bytes"]))
            rate = 1000 * int(row["objects"]) / int(row["elapsed_nanoseconds"])
            groups[key].append(rate)
for key, rates in sorted(groups.items()):
    rates.sort()
    print(key, rates[3], rates[1], rates[5])
```

[Figure 1](slot-tree.tex), [Figure 2](node-pool.tex) and [Figure 3](request-rounding.tex) use TikZ. The [renderer](render-figures.cjs) reads the two timing files to plot Figure 4. Regenerate the four SVG files with Node.js from the repository root.

```bash
npm install --prefix build/figures --no-save --package-lock=false node-tikzjax@1.0.5 @resvg/resvg-js@2.6.2 svgo@3.3.5
NODE_PATH="$PWD/build/figures/node_modules" node doc/render-figures.cjs
```

**AI assistance.** OpenAI Codex assisted with implementation, experimental setup and execution, data analysis, figure generation and manuscript drafting. The timing tables use recorded executions of the linked programs.

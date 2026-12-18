# Nested Slot Boxes documentation

[Nested Slot Boxes: Balancing Tree Depth and Bitmap Search Across Object Size Distributions and Placement Policies](overleaf/main.tex) asks how placement decisions change which future requests can still fit. The [capacity margin](overleaf/sections/03-model.tex) uses known future demand. The [live histogram](../benchmark/README.md#can-the-live-histogram-guide-placement) tests what can be inferred from current occupancy. The [fanout study](../benchmark/README.md#choosing-a-fanout) separates direct descent, search across candidate boxes, space lost at box boundaries and cross-process reuse. The paper uses TikZ. The [SVG previews](overleaf/extra/) show the same data.

## Reading paths

- **Using the allocator.** Start with [the C example](../tutorial/01_basic.c), the [two layouts](../README.md#choose-a-layout) and the [lifetime contract](../README.md#share-an-object-safely). The [animations](../README.md#allocation-and-release-in-motion) cover four allocations and three releases. [Their generator](gif/generate.py) lives beside them.
- **Understanding the algorithm.** Read the [motivation](overleaf/sections/01-introduction.tex), [handoff contract](overleaf/sections/02-background.tex), [first-refill model](overleaf/sections/03-model.tex), [box design](overleaf/sections/04-design.tex) and [shared-run protocol](overleaf/sections/05-concurrency.tex). Follow the [header](../include/nestedslotboxmalloc/nestedslotboxmalloc.h) from `nestedslotboxmalloc_enter_open_child` to `nestedslotboxmalloc_claim_shared_run` and `nestedslotboxmalloc_release_slots`.
- **Checking the evidence.** Start with [experimental design](overleaf/sections/06-implementation.tex) and [evaluation](overleaf/sections/07-evaluation.tex). The [decoder replay](../benchmark/README.md#dynamic-tensor-allocation-and-release) isolates temporary allocations, cache growth and delayed release. The [owner experiment](../benchmark/README.md#shared-capacity-by-owner-count) varies how many threads hold the same live payload. Use the [benchmark commands](../benchmark/README.md#reproduce-and-verify), [recorded observations](../benchmark/results.csv) and [comparison with Cxlalloc](../benchmark/cxlalloc-vs-nestedslotboxmalloc.md) to check the measurements.
- **Assessing scope.** Read [related work](overleaf/sections/08-related-work.tex), [limitations](overleaf/sections/09-limitations.tex), [conclusion and artifact disclosure](overleaf/sections/10-conclusion.tex) and [references](overleaf/sections/11-references.tex).

## What makes a width feasible?

The [design](overleaf/sections/04-design.tex) gives a direct-path cost model and a recursive packing test. A 32-slot box with 8 MiB slots can hold two objects of 128 MiB, or one of 136 MiB. Pairing one of each would require 33 slots. An 8 GiB range contains 32 such boxes. A workload of 17 larger and 31 smaller objects requires at least 33 boxes, even though their rounded total is 6,280 MiB. With 1,024 slots, the same 8 MiB slot width spans one root, removing the intermediate boundaries.

The [controlled path experiment](../benchmark/README.md#does-scanning-more-words-erase-the-saving-from-one-fewer-level) estimates descent and scanning costs on two widths and tests five other widths. The [selection experiment](../benchmark/README.md#how-stable-is-choosing-a-width-from-three-trials) compares three-round calibration with fixed 64 and 256 slots over ten fresh blocks. Each link includes the underlying counts, uncertainty and reproduction commands.

## How far can the offsets reach?

The [theoretical address-space test](../benchmark/README.md#theoretical-address-space-test-head-only) executes only the Head. Three trials per legal depth, fanout and index type verified the last eight-byte offset, rejection at full capacity, handoff and full reclamation. The 8 EiB endpoint is a logical range. No Body is mapped in this test.

## What counts as reuse?

The same offset can reappear, a different offset can occupy a previously written page, or a fresh page can carry a replacement. The first two cases can overlap. Counting matching starts alone misses page sharing. Summing payload pages misses metadata and private mappings. The study measures matching starts, the union of payload pages, peak group charge and completion separately.

![Median peak group charge during the initial fill and eight refills](overleaf/extra/page-reuse.svg)

The curves come from the first twelve 128 MiB trials per configuration. The dotted 32 MiB reference in the paper marks the budget used in a separate experiment. A trial with a smaller limit can end before a point on the plotted line. See [the graph source](overleaf/page-reuse.tex).

## How the Head stores leaves

Each leaf stores two $N$-bit maps in $N/4$ bytes. Only bit zero of the first word of the start map acts as the box lock. A run spanning several words still takes one lock.

At $N=64$, a 512-byte leaf uses two 64-bit words. One marks free slots. The other marks object starts in slots 1–63 and uses bit zero as the box lock. An object cannot cross a box boundary. Slot zero therefore starts an object exactly when it is occupied and contains no child. For A, slots 61–63 are occupied and only bit 61 marks a start. A lookup ends at the next start, free slot or box boundary. In a parent box, a child slot also ends a run.

Parent records and groups of leaf masks share one `blockmalloc` pool. With default 32-bit indices in a 32 KiB box, the space used for 64 four-byte child indices at higher levels holds 16 pairs of masks for slots 0–15. Slots 16–39 and 40–63 each draw one additional record on demand. When the last leaf in a group is detached, the group returns to the pool for either role. No pool split is fixed at initialization.

For $d$ bytes per signed record index, each pool record holds $(d+2)N$ bytes. The 64-bit build stores 32 inline leaves at $N=64$. The remaining 32 fit in one record with space for 40. The [dense Head calculation](../benchmark/README.md#head-size-for-eight-byte-objects) includes the root, block headers, pool alignment, fixed prefix and unused positions in partially filled pages. A 32-bit build cannot traverse a 64-bit Head or vice versa.

A new leaf allocates from the high end, leaving a single free interval at the low end. Its parent uses one spare byte per leaf to bound the length of that interval. A search can skip an undersized leaf before entering it. Under the leaf lock, the allocator checks the boundary word to locate the actual end. The first release can create a hole, so subsequent searches use the full bitmap until that leaf is rebuilt.

## What an operation locks

Each operation borrows one of 32 shared access records. The record stores a protected offset for safe traversal and a separate set of search offsets for [placement](../README.md#choose-a-placement-policy). With bin packing, the group for $m$ rounded slots is $\lfloor\log_2 m\rfloor$. Its offset becomes the location of the last successful allocation in that group. When an object at offset $x$ is released, each starting offset $h$ in this record becomes $\min(h,x)$. Other records are untouched. Spread uses just the first offset and advances it to the next box on allocation, resetting it to $x$ on release.

Search offsets contain no pointers and grant no reservations. Every candidate must still pass the normal entrance and locked run checks. The protected offset alone participates in reclamation. At 64 slots in our Linux build, each access record has a 128-byte stride and the fixed Head prefix is 4,240 bytes. Call `nestedslotboxmalloc_metadata_size(0)` for the actual build.

Before descending into a different child, the worker publishes an offset inside it and checks that the entrance is still open. The worker follows existing links without locking ancestors. If all access records are busy, the caller waits.

Allocation tries another candidate when a box is busy, including when it needs a parent slot for a new child. It rechecks the selected run under the box lock. A failed search retries before reporting exhaustion. It keeps searching if a candidate was busy or if the sum of completed changes across access records has changed since the previous pass. A release or capacity query waits for the unique box containing its object. The creator initializes the record pool with `BLOCKMALLOC_CALLER_LOCK` and allocates the root before publishing the Head. After publication, every record allocation and return holds the same process-shared pool mutex. This lets blockmalloc skip its internal spin lock. [blockmalloc lock operations](https://github.com/array2d/blockmalloc/blob/v0.2.2/include/blockmalloc/lock.h) implement the shared mutexes, packed slot locks and wait loop. Nested Slot Boxes selects the record and box, publishes protected offsets and decides when an empty box can be detached.

A lookup walks down the tree once. Release retraces the path only when a box becomes empty. An empty non-root box stops accepting allocations. Release closes its entrance, then checks only access records that have ever been borrowed. Registration lasts until the arena is destroyed, so a fully used arena still checks up to 31 other records. Release waits for traversals whose protected offsets fall inside the closing box. Its parent slot stays reserved during this wait. The worker then locks the parent, detaches the child and restores the slot. This repeats up the path until a nonempty box or the root is reached. A suspended traversal can delay recycling. There is no bound on wait time.

## Geometry and figures

![Head metadata and Body intervals](overleaf/extra/slot-tree.svg)

[The slot tree](overleaf/slot-tree.tex) distinguishes blue metadata from orange payload. The [node pool](overleaf/node-pool.tex) shows how multiple leaf descriptions share records.

![Example mapping with the Head at the low end and the Body at the high end](overleaf/extra/node-pool.svg)

![Capacity for requests near a level transition](overleaf/extra/request-rounding.svg)

The [rounding figure](overleaf/request-rounding.tex) illustrates why a 600-byte object occupies 1,024 bytes with 64 slots but 600 bytes with 128. The [geometry table](n_analysis.csv) covers all supported slot counts in ascending order, then index width in ascending order. It contains exact consequences of the layout rules, without timing estimates. The `extra_records_for_all_leaves` column counts records beyond the level-two parent when all its children exist.

## Regenerate from the repository root

```bash
python3 doc/analyze_n.py
python3 benchmark/run.py report
npm install --prefix build/figures --no-save --package-lock=false node-tikzjax@1.0.5 @resvg/resvg-js@2.6.2 svgo@3.3.5
NODE_PATH="$PWD/build/figures/node_modules" node doc/render-figures.cjs
python3 doc/gif/generate.py
```

The report prints the plotted charge medians by series and round. Edit the TikZ source before rendering its preview. The animation generator uses Pillow and Arial or DejaVu Sans. Compile [main.tex](overleaf/main.tex) in Overleaf or run `latexmk -pdf main.tex` inside `doc/overleaf/` with the ACM article class and TikZ installed. Keep the generated PDF and Overleaf client metadata local.

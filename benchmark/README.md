# Allocation and release under contention

[Full 8 GiB Body](#full-8-gib-shared-body) · [Shared-memory samples](shared-memory.csv) · [Shared-memory driver](shared-memory.c) · [v0.2.0 samples](results.csv) · [Heap comparison](allocator-comparison.c) · [Shared-memory handoff](../tutorial/05_multiprocess.c) · [Allocator design](../README.md)

A shared arena lets one process allocate an object and another release it using only its Body offset. Two experiments isolate different costs. The first keeps objects within a worker and measures competition for one allocator. The second hands each object to a different process and measures the cost of delivering its contents.

## Full 8 GiB shared Body

[Driver](large-shared-memory.c) · [Raw measurements](large-shared-memory.csv) · [Head lock](https://github.com/array2d/nestedslotboxmalloc/tree/df30580bc096974c8f37b5978c15f4e9dc329095) · [Box locks](https://github.com/array2d/nestedslotboxmalloc/tree/2d3ea60244e189a74a478524e04cc9496c9a58f3)

A single Body of $8 \times 64^5 = 8{,}589{,}934{,}592$ bytes holds 262,144 objects of 32 KiB each. The two builds use separate Head and Body mappings. Each gets a 4 MiB record pool. Including the prefix, the Head sizes are 4,194,480 bytes for the Head lock and 4,196,496 bytes for box locks.

The parent fills every 64-bit word with a pattern derived from its position and the round number. It makes the Body read-only with `mprotect`, checks all 2,097,152 pages for residency with `mincore` and reads back every word before starting workers. After every process count and access pattern it verifies all offsets for uniqueness, alignment and exact size, then checks that one more 8-byte request fails. This covers both sides of the 4 GiB boundary. A separate child reads back the entire Body and frees all objects. The parent then fills the same Body with two objects of 7.875 GiB and 128 MiB to check that the root can reuse all 64 slots.

Each worker releases one object and immediately allocates another of the same size. The harness restores address order after verifying the full set of offsets before each sample. With **range** assignment, each process takes consecutive positions. With **interleaved** assignment, worker $i$ takes positions $i, i+p, i+2p, \ldots$ for $p$ processes. Adjacent positions initially share boxes and may share cache lines in the harness's offset array. The allocator has no worker-owned ranges.

One warm-up pass precedes four timed passes, totaling 1,048,576 replacements per sample. Timing starts when the parent releases the workers and ends at the last worker's completion timestamp. It includes the offset array updates. Process creation, whole-Body transfers, validation and final release are timed separately or excluded. The workload favors reuse of recently freed slots. Mixed sizes and subdivision under pressure can have different costs.

**Throughput.** Median (lower–upper quartile) in millions of replacements per second, with inclusive quartiles. Each round runs both implementations on Ubuntu 22.04.5, Linux 6.8.0-149, Intel Core i9-9900KF, logical processors 0–15, GCC 11.4.0. The order alternates across ten rounds. Wins count paired rounds where the box-lock rate is higher.

| Assignment | Processes | Head lock | Box locks | Ratio | Wins |
| --- | ---: | ---: | ---: | ---: | ---: |
| range | 1 | 6.755 (6.746–6.758) | 13.797 (13.758–13.815) | 2.04× | 10/10 |
| range | 2 | 7.708 (7.399–7.817) | 27.576 (27.285–27.722) | 3.58× | 10/10 |
| interleaved | 2 | 7.557 (7.403–7.675) | 27.053 (26.928–27.086) | 3.58× | 10/10 |
| range | 4 | 9.123 (8.946–9.463) | 54.987 (54.700–55.112) | 6.03× | 10/10 |
| interleaved | 4 | 8.908 (8.695–9.064) | 51.299 (51.133–51.437) | 5.76× | 10/10 |
| range | 8 | 9.918 (9.667–10.075) | 104.275 (99.882–106.869) | 10.51× | 10/10 |
| interleaved | 8 | 9.328 (9.203–9.404) | 91.979 (90.098–95.479) | 9.86× | 10/10 |
| range | 16 | 7.495 (7.448–7.562) | 57.435 (39.528–65.625) | 7.66× | 10/10 |
| interleaved | 16 | 7.391 (7.332–7.441) | 44.277 (38.290–50.637) | 5.99× | 10/10 |

Both assignments peaked at eight processes. At sixteen, box locks still led by 7.66× for ranges and 5.99× for interleaving, with greater variation across rounds. One child freeing all 262,144 objects took 8.763 ms with box locks versus 7.185 ms with the Head lock, a 22% increase. The table measures the complete allocator change, including search and lifetime management.

**Whole-Body checks.** The CSV counts bytes for `write`, `precheck` and `verify`, objects for `allocate` and `release`, and free/allocate pairs for `range` and `interleaved`. Times are in nanoseconds. The table gives medians in milliseconds. The write includes first-touch page faults.

| Phase | Head lock | Box locks |
| --- | ---: | ---: |
| allocate | 14.871 | 13.038 |
| write | 2524.736 | 2522.436 |
| precheck | 612.230 | 611.579 |
| verify | 799.715 | 795.701 |
| release | 7.185 | 8.763 |

**Integrity investigation.** An earlier unprotected Head-lock run stopped before reporting verification. On a second attempt, the reader found `0x73ca9cf2386ceb86` at byte 2,086,307,680 of round 2, where it expected `0x63ca9cf2386ceb86`. The difference was one bit. Ten control runs using only a shared mapping and no allocator passed immediate, delayed child and final parent reads. All 20 protected runs passed both checks and root reuse. Both builds also passed a separate 8 GiB run with AddressSanitizer and UndefinedBehaviorSanitizer using round 2. With the precheck retained and read-only protection disabled, five further replays of round 2 per build also passed. The cause of the earlier mismatch remains unresolved. Only runs using the final protected protocol appear in this CSV.

<details>
<summary>Reproduce the 8 GiB run on Linux</summary>

Run `./ci/deps.sh` from the repository root first. The CMake target `large-shared-memory` builds the driver for the current library. CTest does not execute this memory-intensive benchmark. The following block builds both revisions for comparison. Use a 64-bit machine with enough available physical memory for the entire Body and the test processes. This opt-in run uses one arena at a time. The measured machine had 4 KiB pages and 16 logical processors. Adjust the processor list to match the host.

```bash
set -euo pipefail
work=$(mktemp -d)
mkdir "$work/baseline"
git archive df30580bc096974c8f37b5978c15f4e9dc329095 include | tar -xf - -C "$work/baseline"
for layout in head_lock box_lock; do
  headers=include
  if [ "$layout" = head_lock ]; then headers="$work/baseline/include"; fi
  cc -std=c11 -O3 -DNDEBUG -pthread -I"$headers" -Ibuild/dependencies/include -fPIC -shared src/nestedslotboxmalloc.c -o "$work/$layout.so"
  cc -std=c11 -O3 -DNDEBUG -pthread -Wall -Wextra -Werror -Iinclude benchmark/large-shared-memory.c "$work/$layout.so" -o "$work/$layout"
done
ulimit -c 0
echo 'implementation,round,body_bytes,head_bytes,object_bytes,live_objects,phase,processes,operations,elapsed_nanoseconds' > "$work/large-shared-memory.csv"
failures=0
for round in {1..10}; do
  order="head_lock box_lock"
  if (( round % 2 == 0 )); then order="box_lock head_lock"; fi
  for layout in $order; do
    if ! timeout 120 taskset -c 0-15 "$work/$layout" "$layout" "$round" >> "$work/large-shared-memory.csv"; then
      echo "$layout round $round failed" >&2
      failures=$((failures+1))
    fi
  done
done
test "$failures" -eq 0
echo "$work/large-shared-memory.csv"
```

</details>

## One lock bit per box

[Issue #21](https://github.com/array2d/nestedslotboxmalloc/issues/21) compares the [shared Head lock](https://github.com/array2d/nestedslotboxmalloc/tree/df30580bc096974c8f37b5978c15f4e9dc329095) with one lock bit in each box. Both revisions use compact leaves. The new revision also removes capacity propagation, changes the search order and uses 32 shared access records to protect the lifetime of tree nodes.

The [280 measurements](box-lock-throughput.csv) were collected on an Intel Core i9-9900KF with Ubuntu 22.04.5, Linux 6.8.0-149-generic, GNU C 11.4.0, C11, `-O3 -DNDEBUG` and logical processors 0–15 available. Both builds use a 128 MiB Body and a 4 MiB record pool plus the platform prefix. The [shared-memory driver](shared-memory.c) runs the same mixed trace for both builds. Worker numbers start at zero. Each worker seeds its 32-bit xorshift generator with 123456789 plus its number, warms up for 8,192 requests and replaces objects in groups of 16. Workers release their own objects. One timed sample includes 1,048,576 replacements across the arena.

Each row gives the median (lower–upper quartile) in **millions of replacements per second** over 14 rounds. `per_worker` keeps 1,024 positions per worker. `fixed_total` splits 1,024 positions equally across the workers. Order alternates between rounds. The ratio divides the box-lock median by the Head-lock median. The last column counts paired rounds with a higher box-lock rate.

| Positions | Processes | Head lock | Box locks | Ratio | Wins |
| --- | ---: | ---: | ---: | ---: | ---: |
| per_worker | 1 | 9.977 (9.900–10.082) | 10.112 (10.095–10.279) | 1.01× | 13/14 |
| per_worker | 2 | 9.784 (9.758–9.819) | 18.620 (18.501–18.732) | 1.90× | 14/14 |
| per_worker | 4 | 8.988 (8.904–9.058) | 35.165 (34.693–35.496) | 3.91× | 14/14 |
| per_worker | 8 | 7.921 (7.776–7.971) | 46.179 (35.431–62.691) | 5.83× | 14/14 |
| per_worker | 16 | 5.697 (5.643–5.724) | 33.676 (30.870–34.976) | 5.91× | 14/14 |
| fixed_total | 1 | 10.080 (9.989–10.091) | 10.355 (10.186–10.441) | 1.03× | 12/14 |
| fixed_total | 2 | 9.896 (9.805–9.923) | 18.871 (18.753–18.947) | 1.91× | 14/14 |
| fixed_total | 4 | 9.450 (9.305–9.503) | 33.054 (32.247–33.437) | 3.50× | 14/14 |
| fixed_total | 8 | 8.450 (8.284–8.507) | 30.379 (27.570–40.423) | 3.59× | 14/14 |
| fixed_total | 16 | 6.675 (6.644–6.727) | 32.037 (27.482–36.006) | 4.80× | 14/14 |

The largest median at 1,024 positions per worker occurs at eight processes. At sixteen processes the median declines to 33.676 million/s. The host has eight physical cores. Run variation also grows at eight and sixteen workers. These measurements cover the combined implementation changes and exclude cross-process release, recovery and reclamation latency. Use the two rows for one worker as separate runs of the same workload. The older six-way study below uses a different driver and run length.

**Capacity with equal total budgets.** On Apple M4 with Apple Clang 21.0.0, the two implementations used the same 128 MiB Body and the same 4,194,504-byte Head. The slot-boundary checks in the [capacity probe](#reproduce-the-compact-leaf-comparison) use an external occupancy array. Three runs per build returned identical counts.

| Request in bytes | Head lock | Box locks |
| ---: | ---: | ---: |
| 8 | 13,063,168 | 14,670,336 |
| 23 | 4,286,352 | 4,813,704 |
| 257 or 504 | 204,112 | 229,224 |
| 505 | 262,144 | 262,144 |
| 513 or 600 | 131,072 | 131,072 |
| 1,025 | 86,016 | 86,016 |

The fixed prefix grows from 200 to 2,984 bytes on this Mac and from 176 to 2,192 bytes on Linux. A record shrinks from 432 to 384 bytes. The capacity advantage depends on the budget. At 8,388,882 Head bytes the counts match for all eight sizes. To reproduce the equal-budget runs, use the capacity probe with `{4194504, 8388882}` as the two Head sizes, building against `df30580` and the current header.

<details>
<summary>Reproduce the 280 timing samples</summary>

After running `./ci/deps.sh`, run the following Bash block from the repository root. It builds both libraries and changes only the round selection, live count and test selection in temporary copies of the driver. The measured box-lock header has SHA-256 `9956aadceae77be7afbbfa899bdb88d2560e39c08de1a6dd1d4a1e8758c1d4fd`.

```bash
set -euo pipefail
work=$(mktemp -d)
mkdir "$work/baseline"
git archive df30580bc096974c8f37b5978c15f4e9dc329095 include | tar -xf - -C "$work/baseline"
sed -e 's/int main(void)/int main(int count, char **arguments)/' \
    -e 's/unsigned round = 1; round <= 7/unsigned round = atoi(arguments[1]); round <= (unsigned)atoi(arguments[1])/' \
    -e '/^        const size_t sizes\[\] = {64, 4096, 65536};/,/^        }/d' benchmark/shared-memory.c > "$work/driver.c"
for mode in head_lock box_lock; do
  headers=include
  if [[ "$mode" == head_lock ]]; then headers="$work/baseline/include"; fi
  cc -O3 -DNDEBUG -std=c11 -pthread -fPIC -shared -I"$headers" -Ibuild/dependencies/include \
    src/nestedslotboxmalloc.c -o "$work/$mode.so"
  cc -O3 -DNDEBUG -std=c11 -pthread -Iinclude "$work/driver.c" "$work/$mode.so" -o "$work/$mode"
  for workers in 1 2 4 8 16; do
    sed -e "s/live_count = 1024/live_count = $((1024 / workers))/" \
        -e "s/workers = 1; workers <= maximum_workers/workers = $workers; workers <= $workers/" \
        "$work/driver.c" > "$work/fixed.c"
    cc -O3 -DNDEBUG -std=c11 -pthread -Iinclude "$work/fixed.c" "$work/$mode.so" -o "$work/$mode-$workers"
  done
done
sample() {
  taskset -c 0-15 "$work/$1" "$round" | sed "1d;s/^/$2,$mode,/"
}
{
  echo 'positions,layout,round,operation,processes,object_bytes,objects,elapsed_nanoseconds,million_objects_per_second'
  for round in {1..14}; do
    order=(head_lock box_lock)
    if (( round % 2 == 0 )); then order=(box_lock head_lock); fi
    for mode in "${order[@]}"; do sample "$mode" per_worker; done
    for workers in 1 2 4 8 16; do
      for mode in "${order[@]}"; do sample "$mode-$workers" fixed_total; done
    done
  done
} > "$work/box-lock-throughput.csv"
echo "$work/box-lock-throughput.csv"
```

For each positions policy, layout and process count, sort the 14 values of `1000 × objects / elapsed_nanoseconds`. Average ranks 7 and 8 for the median. Ranks 4 and 11 give the two quartiles. Compute ratios before rounding.

</details>

The remaining sections describe earlier implementations. To reproduce the six-way and compact-leaf results, use [revision df30580](https://github.com/array2d/nestedslotboxmalloc/tree/df30580bc096974c8f37b5978c15f4e9dc329095).

## Six shared-memory configurations

The [paper](../doc/overleaf/sections/05-evaluation.tex) compares the [compact layout](https://github.com/array2d/nestedslotboxmalloc/tree/6e27800b54187d32bc5c08d01c5bf04683c47aa0) with a locked [binary buddy](https://github.com/spaskalev/buddy_alloc/tree/a217813f7b518e3560b43fec087579780c6a593e), [Cxlalloc](https://github.com/nwtnni/cxlalloc/tree/eba659a27ebd580cc72069dfb0bce625ef0580ca), an adapted [Lightning allocator](https://github.com/nwtnni/lightning/tree/15ac77b54fbbd5c503146c622ddf1084e6a45bfc) and two Boost.Interprocess algorithms. All timings use one Intel Core i9-9900KF on Ubuntu 22.04.5 with Linux 6.8.0-149-generic, GNU C and C++ 11.4.0, Rust 1.88.0 and Boost 1.74.0. Cxlalloc uses local shared memory. No experiment uses a Compute Express Link device or multiple hosts.

![Mixed replacement rates with one and sixteen workers, and verified consumer releases at 23 and 600 bytes](../doc/overleaf/extra/shared-memory-throughput.svg)

### Workers release their own objects

Each sample replaces 262,144 objects across 1,024 positions **in total**, split equally among the workers. Each worker warms up with 8,192 replacements, verifies both endpoints, releases 16 objects individually and allocates 16 replacements individually. The mixed request trace and seed are in the [protocol](../doc/overleaf/sections/04-experimental-design.tex). The table gives median **millions of replacements per second** over twelve runs.

| Configuration | 1 worker | 2 workers | 4 workers | 8 workers | 16 workers |
| --- | ---: | ---: | ---: | ---: | ---: |
| Nested slot boxes | 10.222 | 9.940 | 9.347 | 8.184 | 6.179 |
| Binary buddy with shared mutex | 2.553 | 1.391 | 1.002 | 0.896 | 0.814 |
| Cxlalloc | 31.231 | 64.217 | 123.020 | 197.735 | 170.583 |
| Lightning extract | 7.425 | 7.482 | 7.406 | 7.242 | 5.987 |
| Boost tree best fit | 4.646 | 1.427 | 0.973 | 0.872 | 0.662 |
| Boost sequential fit | 24.971 | 1.020 | 0.801 | 0.690 | 0.639 |

With sixteen workers the nested layout achieved 7.59 times the locked buddy rate. Cxlalloc achieved 27.60 times the nested rate. Here each process can reuse the objects it releases. Every nested allocation or release takes the shared Head mutex.

### The consumer releases the objects

Two processes use logical processors 0 and 1. The producer sends 64 offsets in one pipe write. The consumer verifies every byte, releases the batch and acknowledges it. Each run warms up with 4,096 objects, then transfers 262,144. The table gives median **millions of verified transfers per second** over twelve runs.

| Configuration | 23 bytes | 504 bytes | 505 bytes | 600 bytes |
| --- | ---: | ---: | ---: | ---: |
| Nested slot boxes | 8.181 | 5.679 | 6.346 | 5.571 |
| Binary buddy with shared mutex | 3.629 | 3.433 | 3.436 | 3.346 |
| Cxlalloc | 11.169 | 7.699 | 7.649 | 7.300 |
| Lightning extract | 1.361 | 1.308 | 1.302 | 1.300 |
| Boost tree best fit | 6.242 | 5.068 | 4.987 | 5.019 |
| Boost sequential fit | 10.708 | 7.579 | 7.546 | 6.907 |

The [evaluation](../doc/overleaf/sections/05-evaluation.tex) also gives the quartiles and a control in which the producer releases the objects after acknowledgment. At 600 bytes the nested median falls from 6.142 to 5.571 when the consumer takes over release. The pipe serializes the two processes' allocator calls. The rates include writing, checking, messaging and synchronization.

**Memory and portability.** Only the [capacity experiment](#how-many-objects-fit) fixes both budgets. The timed tests use a 128 MiB Body plus a 4 MiB pool and prefix for the nested layout, 128 MiB plus external metadata for the buddy, and a 128 MiB segment including metadata for each Boost algorithm. The buddy needs the same inherited address and an added process-shared mutex. Lightning uses 128 MiB after its store header and retains undo logging. Cxlalloc starts with a 128 MiB small heap and can grow other mappings.

<details>
<summary>Recompute all 78 medians and quartile pairs from 936 elapsed times</summary>

Run from the repository root. The [936 original rows](shared-allocator-comparison.csv) contain 360 worker measurements and 576 transfer measurements. Each row gives the round, allocator, process count, request size (zero for the mixed trace), release policy, batch, warm-up count, timed operations and elapsed nanoseconds. Each of the 78 groups has twelve rounds. The file has SHA-256 `3b446218b2e824cfed34a0f7f49f88f473fed7b31fb06829102e77697ae77c5b`.

```python
import csv
from collections import defaultdict
from statistics import median

groups = defaultdict(list)
with open("benchmark/shared-allocator-comparison.csv") as samples:
    for row in csv.DictReader(samples):
        key = (row["allocator"], row["processes"], row["request_bytes"], row["released_by"])
        groups[key].append(1000 * int(row["objects"]) / int(row["elapsed_nanoseconds"]))
for key, observations in sorted(groups.items()):
    rates = sorted(observations)
    print(*key, f"{median(rates):.3f} ({median(rates[:6]):.3f}--{median(rates[6:]):.3f})")
```

</details>

<details>
<summary>Build and run the six-way experiment on Ubuntu 22.04</summary>

Run the Bash block from the repository root with a C++17 toolchain, Rust 1.88.0 through rustup, Git, GitHub CLI, jq, curl and logical processors 0–15 available. It copies the [driver](shared-allocator-comparison.cpp) and downloads pinned sources into a temporary directory. The timed campaign took 100.899 seconds of wall time on the test host, excluding the build. The script rotates allocator order, rotates lengths and reverses release-policy order after six rounds.

The Cxlalloc archive lacks the submodule used by its standalone recovery executable. We exclude only that executable from the workspace. The linked library keeps its default recovery features. The two Lightning index corrections bound initialization to the 40 free-list heads and avoid forming a pointer from a negative index. Its fixed table has 65,536 entries instead of 40,000,000. This tests the extracted allocator and its transaction path, excluding the rest of the store.

```bash
set -euo pipefail
./ci/deps.sh
work=$(mktemp -d)
cp -R src include "$work"
mkdir -p "$work/build/dependencies"
cp -R build/dependencies/include "$work/build/dependencies/"
cp benchmark/shared-allocator-comparison.cpp "$work/comparison.cpp"
cd "$work"
echo '5f9d101c4d5005ee64daa441982538506b21389af72953961535bde17df44c09  comparison.cpp' | sha256sum -c
apt-get download libboost1.74-dev
dpkg-deb -x libboost1.74-dev*.deb boost
curl -fsSL https://raw.githubusercontent.com/spaskalev/buddy_alloc/a217813f7b518e3560b43fec087579780c6a593e/buddy_alloc.h -o buddy_alloc.h
mkdir cxlalloc lightning
curl -fsSL https://codeload.github.com/nwtnni/cxlalloc/tar.gz/eba659a27ebd580cc72069dfb0bce625ef0580ca | tar -xz --strip-components=1 -C cxlalloc
curl -fsSL https://codeload.github.com/nwtnni/lightning/tar.gz/15ac77b54fbbd5c503146c622ddf1084e6a45bfc | tar -xz --strip-components=1 -C lightning
sed -i '/^    "cxlalloc-recover",/d' cxlalloc/Cargo.toml
(cd cxlalloc && CARGO_NET_GIT_FETCH_WITH_CLI=true cargo +1.88.0 build --release -p cxlalloc-static)
sed -i 's/^#define MAX_NUM_OBJECTS 40000000$/#define MAX_NUM_OBJECTS 65536/' lightning/inc/memory.h
sed -i -e 's/i <= 40/i < 40/g' -e 's/= \&header_->memory_entries\[buddy_mem_entry_index\];/= buddy_mem_entry_index < 0 ? nullptr : \&header_->memory_entries[buddy_mem_entry_index];/g' lightning/src/malloc.cc
mkdir -p objects
cc -std=c11 -O3 -march=native -DNDEBUG -pthread -Iinclude -Ibuild/dependencies/include -c src/nestedslotboxmalloc.c -o objects/nested.o
cc -std=c11 -O3 -march=native -DNDEBUG -DBUDDY_ALLOC_IMPLEMENTATION -x c -c buddy_alloc.h -o objects/buddy.o
for source in allocator log_disk malloc object_log; do
  g++ -std=gnu++17 -O3 -march=native -DNDEBUG -pthread -iquote lightning/inc -c "lightning/src/$source.cc" -o "objects/$source.o"
done
g++ -std=gnu++17 -O3 -march=native -DNDEBUG -pthread -Iinclude -Iboost/usr/include -iquote lightning/inc -iquote cxlalloc/cxlalloc-static/include -iquote . comparison.cpp objects/*.o cxlalloc/target/release/libcxlalloc_static.a -lrt -ldl -o comparison
allocators=(nestedslotboxmalloc binary_buddy cxlalloc lightning tree_best_fit sequential_fit)
requests=(23 504 505 600)
echo 'round,allocator,processes,request_bytes,released_by,batch,warmup,objects,elapsed_nanoseconds'
for round in {1..12}; do
  for workers in 1 2 4 8 16; do
    for position in {0..5}; do
      allocator=${allocators[(position+round-1)%6]}
      timeout 30 taskset -c 0-15 ./comparison "$allocator" "$workers" worker "$round"
    done
  done
  owners=(producer consumer)
  if (( round > 6 )); then owners=(consumer producer); fi
  for step in {0..3}; do
    bytes=${requests[(step+round-1)%4]}
    for owner in "${owners[@]}"; do
      for position in {0..5}; do
        allocator=${allocators[(position+round-1)%6]}
        timeout 30 ./comparison "$allocator" "$bytes" "$owner" "$round"
      done
    done
  done
done
```

</details>

## Compact leaves

[Issue #19](https://github.com/array2d/nestedslotboxmalloc/issues/19) changes how the Head represents leaves. Both experiments compare the [merged baseline](https://github.com/array2d/nestedslotboxmalloc/commit/caaa59d591416aa6b6ac2af9d944b26e7660b114) with the compact layout. Sections 1–6 below preserve the earlier experiments, including the paper’s Boost comparison.

### How many objects fit?

Each run fills a separate 128 MiB Body with objects of one size until the first failed allocation. The [40 capacity rows](leaf-capacity.csv) give counts of simultaneously live objects. Three runs on Apple M4, macOS 26.3, Apple Clang 21.0.0 produced identical output. The probes check every returned capacity, reject overlapping eight-byte units and verify that releasing the first object permits reuse of that offset. Its occupancy array sits outside the measured arena. These are address-space capacities, independent of how many pages the operating system commits.

| Request (occupied bytes) | Baseline, 4 MiB pool | Compact, 4 MiB pool | Baseline, 8,388,882-byte Head | Compact, 8,388,882-byte Head |
| ---: | ---: | ---: | ---: | ---: |
| 8 (8) | 545,728 | 13,063,168 | 1,091,712 | 16,777,216 |
| 23 (24) | 179,067 | 4,286,352 | 358,218 | 5,505,024 |
| 257 (264) | 8,527 | 204,112 | 17,058 | 262,144 |
| 504 (504) | 8,527 | 204,112 | 17,058 | 262,144 |
| 505 (512) | 262,144 | 262,144 | 262,144 | 262,144 |
| 513 (1,024) | 131,072 | 131,072 | 131,072 | 131,072 |
| 600 (1,024) | 131,072 | 131,072 | 131,072 | 131,072 |
| 1,025 (1,536) | 86,016 | 86,016 | 86,016 | 86,016 |

The first budget adds the platform prefix to a 4 MiB pool, giving a 4,194,504-byte Head on this Mac. The second fixes the entire Head to the external metadata size reported by [buddy_alloc](https://github.com/spaskalev/buddy_alloc/blob/a217813f7b518e3560b43fec087579780c6a593e/buddy_alloc.h) for the same Body and eight-byte minimum unit. Both columns at each budget measure nestedslotboxmalloc. The last eight rows of the data file give the buddy counts at the larger budget. The compact layout and the buddy tie at six sizes. At 23 and 1,025 bytes the compact layout holds 31.25% more objects. At 257 bytes the nested layout reserves only 264 bytes, but a second 257-byte object cannot fit in the 248 bytes left in that leaf.

**Why 504 and 505 now tie at the larger budget.** A 504-byte request occupies 63 of the 64 slots in a leaf. A 505-byte request takes one parent slot. The old layout ran out of leaf records first. The compact layout can describe all 262,144 leaves with 4,096 parents, two additional blocks per parent and 65 upper nodes. At 432 bytes per record plus four bytes per block header, this accounts for 12,353 × 436 = 5,385,908 bytes, about 20.55 bytes per leaf before prefix and pool alignment. That estimate assumes dense occupancy. A single live leaf in an additional group can keep its entire block in use.

### Mixed replacements in shared memory

The [140 timing rows](leaf-throughput.csv) use the per-worker trace from section 1. Both layouts use the same 4 MiB pool, 128 MiB Body and process-shared mutex. Each worker keeps 1,024 live objects. A sample completes 1,048,576 replacements overall. The two binaries run in alternating order over 14 rounds on Ubuntu 22.04.5, Linux 6.8.0-149-generic, Intel Core i9-9900KF, GCC 11.4.0, with logical processors 0–15 available. The timed region excludes pipe transfers.

| Processes | Baseline, millions/s | Compact, millions/s | Change | Rounds with higher compact rate |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 9.864 | 9.913 | +0.49% | 8/14 |
| 2 | 9.689 | 9.818 | +1.34% | 13/14 |
| 4 | 8.767 | 9.054 | +3.27% | 13/14 |
| 8 | 7.456 | 7.873 | +5.60% | 13/14 |
| 16 | 5.313 | 5.675 | +6.82% | 14/14 |

For each layout and process count, take the median of `objects × 1000 / elapsed_nanoseconds`. The change divides the compact median by the baseline median and subtracts one. The single-worker difference is small and varies in sign. These runs measure the combined effect of the new layout and lookup path on one machine. Increasing the process count also increases the total live set.

### Reproduce the compact leaf comparison

Run each Bash block at the repository root after `./ci/deps.sh`, with the baseline commit available locally. Both print comma-separated samples to standard output. The compact header used here has SHA-256 `334f61f3c08ee53326924c90bb92cade29f66474ecf259843e475ec127f664da`.

<details>
<summary>Fixed-size capacity on macOS</summary>

```bash
set -euo pipefail
work=$(mktemp -d)
git archive caaa59d591416aa6b6ac2af9d944b26e7660b114 include | tar -xf - -C "$work"
cat > "$work/capacity.c" <<'END'
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>

int main(int count, char **arguments) {
    assert(count == 2);
    const size_t body = 128u << 20;
    const size_t budgets[] = {nestedslotboxmalloc_metadata_size(4u << 20), 8388882};
    const size_t requests[] = {8, 23, 257, 504, 505, 513, 600, 1025};
    for (size_t budget = 0; budget < 2; ++budget) {
        for (size_t index = 0; index < sizeof(requests) / sizeof(*requests); ++index) {
            size_t request = requests[index], bytes = budgets[budget];
            unsigned char *occupied = calloc(body / 8, 1);
            void *head = calloc(1, bytes);
            assert(head && occupied);
            assert(!nestedslotboxmalloc_initialize(head, bytes, body, NESTEDSLOTBOXMALLOC_SEPARATE));
            uint64_t first = nestedslotboxmalloc_allocate(head, request);
            assert(first != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE);
            size_t capacity = nestedslotboxmalloc_allocated_size(head, first);
            assert(capacity >= request && capacity <= body && capacity % 8 == 0);
            size_t live = 0;
            for (uint64_t offset = first; offset != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
                 offset = nestedslotboxmalloc_allocate(head, request)) {
                assert(offset % 8 == 0 && offset <= body - capacity);
                assert(nestedslotboxmalloc_allocated_size(head, offset) == capacity);
                for (size_t slot = offset / 8; slot < (offset + capacity) / 8; ++slot) {
                    assert(!occupied[slot]);
                    occupied[slot] = 1;
                }
                ++live;
            }
            nestedslotboxmalloc_free(head, first);
            assert(nestedslotboxmalloc_allocate(head, request) == first);
            printf("%s,%zu,%zu,%zu,%zu,%zu,%zu\n", arguments[1], body, bytes, request, capacity, live, capacity * live);
            nestedslotboxmalloc_destroy(head);
            free(head);
            free(occupied);
        }
    }
}
END
echo 'layout,body_bytes,head_bytes,request_bytes,capacity_bytes,live_objects,occupied_bytes'
for layout in baseline compact; do
  headers=include
  if [[ "$layout" == baseline ]]; then headers="$work/include"; fi
  cc -std=c11 -O3 -DNDEBUG -pthread -I"$headers" -Ibuild/dependencies/include \
     -c src/nestedslotboxmalloc.c -o "$work/allocator.o"
  cc -std=c11 -O2 -pthread -I"$headers" "$work/capacity.c" "$work/allocator.o" -o "$work/probe"
  "$work/probe" "$layout"
done
curl -fsSL https://raw.githubusercontent.com/spaskalev/buddy_alloc/a217813f7b518e3560b43fec087579780c6a593e/buddy_alloc.h -o "$work/buddy_alloc.h"
cat > "$work/buddy.c" <<'END'
#define BUDDY_ALLOC_IMPLEMENTATION
#include "buddy_alloc.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

int main(void) {
    const size_t bytes = 128u << 20, metadata = buddy_sizeof_alignment(bytes, 8);
    const size_t requests[] = {8, 23, 257, 504, 505, 513, 600, 1025};
    unsigned char *body = malloc(bytes);
    for (size_t index = 0; index < sizeof(requests) / sizeof(*requests); ++index) {
        size_t request = requests[index], live = 0;
        unsigned char *occupied = calloc(bytes / 8, 1), *head = calloc(1, metadata);
        assert(body && occupied && head);
        struct buddy *pool = buddy_init_alignment(head, body, bytes, 8);
        assert(pool && buddy_arena_size(pool) == bytes);
        unsigned char *first = buddy_malloc(pool, request);
        assert(first);
        size_t capacity = buddy_alloc_size(pool, first);
        assert(capacity >= request && capacity <= bytes && capacity % 8 == 0);
        for (unsigned char *object = first; object; object = buddy_malloc(pool, request)) {
            size_t offset = object - body;
            assert(offset % 8 == 0 && offset <= bytes - capacity);
            assert(buddy_alloc_size(pool, object) == capacity);
            for (size_t slot = offset / 8; slot < (offset + capacity) / 8; ++slot) {
                assert(!occupied[slot]);
                occupied[slot] = 1;
            }
            ++live;
        }
        buddy_free(pool, first);
        assert(buddy_malloc(pool, request) == first);
        printf("binary_buddy,%zu,%zu,%zu,%zu,%zu,%zu\n", bytes, metadata, request, capacity, live, capacity * live);
        free(head);
        free(occupied);
    }
    free(body);
}
END
cc -std=c11 -O2 "$work/buddy.c" -o "$work/buddy"
"$work/buddy"
```

</details>

<details>
<summary>Alternating mixed replacements on Ubuntu</summary>

```bash
set -euo pipefail
work=$(mktemp -d)
git archive caaa59d591416aa6b6ac2af9d944b26e7660b114 include | tar -xf - -C "$work"
sed -e 's/int main(void)/int main(int count, char **arguments)/' \
    -e 's/unsigned round = 1; round <= 7/unsigned round = atoi(arguments[1]); round <= (unsigned)atoi(arguments[1])/' \
    -e '/^        const size_t sizes\[\] = {64, 4096, 65536};/,/^        }/d' benchmark/shared-memory.c > "$work/driver.c"
for mode in baseline compact; do
  headers=include
  if [[ "$mode" == baseline ]]; then headers="$work/include"; fi
  cc -O3 -DNDEBUG -std=c11 -pthread -fPIC -shared -I"$headers" -Ibuild/dependencies/include \
     src/nestedslotboxmalloc.c -o "$work/$mode.so"
  cc -O3 -DNDEBUG -std=c11 -pthread -Iinclude "$work/driver.c" "$work/$mode.so" -o "$work/$mode-test"
done
{
 echo 'layout,round,operation,processes,object_bytes,objects,elapsed_nanoseconds,million_objects_per_second'
 for round in {1..14}; do
   order=(baseline compact)
   if (( round % 2 == 0 )); then order=(compact baseline); fi
   for layout in "${order[@]}"; do
     taskset -c 0-15 "$work/$layout-test" "$round" | sed "1d;s/^/$layout,/"
   done
 done
}
```

</details>

## 1. Shared allocation compared with Boost.Interprocess

These historical controls use the full-record layout. With one process, Boost’s `simple_seq_fit` completed **1.95×** as many replacements per second as nestedslotboxmalloc. At every higher process count tested, `rbtree_best_fit` was the faster Boost algorithm and nestedslotboxmalloc led both. The ratio peaked at **9.02×** with four processes.

The table reports **millions of object replacements per second** across all workers. Each rate is the median of seven rounds. The last column divides nestedslotboxmalloc’s median by the higher of the two Boost medians, using the [unrounded measurements](shared-memory.csv).

| Processes | nestedslotboxmalloc | Boost `rbtree_best_fit` | Boost `simple_seq_fit` | Ratio to faster Boost |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 10.00 | 3.73 | **19.52** | 0.51× |
| 2 | **9.65** | 1.42 | 0.50 | 6.81× |
| 4 | **8.82** | 0.98 | 0.25 | 9.02× |
| 8 | **7.41** | 0.87 | 0.12 | 8.49× |
| 16 | **5.27** | 0.79 | 0.05 | 6.66× |

**At eight processes**, nestedslotboxmalloc’s throughput was 8.49× that of `rbtree_best_fit` and 60.62× that of `simple_seq_fit`. Its own throughput fell from 10.00 million at one process to 5.27 million at sixteen. One mutex still serializes updates to the Head. Each additional worker also adds 1,024 live objects, so this experiment cannot isolate the cost of lock contention.

The [paper](../doc/overleaf/sections/05-evaluation.tex) repeats this comparison with 1,024 live objects across the entire arena. The ranking stays the same. At sixteen workers, sequential fit reaches 0.633 million replacements per second in that experiment, compared with 0.051 million here. The [additional samples](shared-memory-ablation.csv) also cover a build with shared recent-box hints disabled.

### How the allocators manage shared space

| Allocator | How it finds space | Where the metadata lives |
| --- | --- | --- |
| nestedslotboxmalloc | Searches slot bitmaps and skips subtrees whose capacity is too small. | A separate Head with a 4 MiB node pool. The 128 MiB Body holds only application data. |
| Boost `rbtree_best_fit` | Searches a red-black tree for the smallest free block that fits. | Inside the 128 MiB shared segment. |
| Boost `simple_seq_fit` | Scans a linked list of free blocks in sequence. | Inside the 128 MiB shared segment. |

The [Boost.Interprocess adapter](boost-interprocess.cpp) uses `basic_managed_external_buffer` with `mutex_family` for both algorithms. It converts allocated addresses to segment handles and back. nestedslotboxmalloc returns offsets relative to the Body. Each configuration shares one pool across its workers. The separate Head gives nestedslotboxmalloc a larger total mapping, so these rates alone cannot establish which allocator uses less memory.

### What the comparison measures

The [C driver](shared-memory.c) forks workers that share a mapping. Each worker cycles through its own 1,024 live objects in groups of 16. It checks the old markers, releases 16 objects, obtains 16 replacements and marks their first and last bytes. Every allocator handles one object per call. Each case completes 1,048,576 replacements across all workers. Section 2 measures delivery to another process separately.

Each worker generates 8,192 requests from the mixed-size list in section 5 using seed 123456789 plus its worker number. All three allocators receive the same per-worker sequence. Workers run the trace once before signaling readiness. The parent starts the clock before releasing them and uses the last worker’s finish time. Setup, final verification and teardown fall outside the timed interval.

## 2. Passing an offset or copying an object

Copying wins at 64 bytes. Passing an offset wins at 4 KiB and 64 KiB. At 64 KiB the consumer completes **3.68 times as many transfers**. Rates are millions of objects per second.

| Object size | Copy | Offset | Offset / copy |
| ---: | ---: | ---: | ---: |
| 64 bytes | 3.202 | 2.116 | 0.66× |
| 4 KiB | 1.204 | 1.498 | 1.24× |
| 64 KiB | 0.083 | 0.305 | 3.68× |

A producer fills every byte. A consumer checks every byte against an independent reference. Both paths use the same pipe for delivery and a second pipe for acknowledgments after every 64 objects. The clock starts after the consumer is ready and stops at the last acknowledgment. Throughput counts fully verified objects per second. Each round transfers 65,536 small objects or 64 MiB for each larger size. The order of the two paths alternates between rounds.

* **Copy** uses the process heap on both sides. The producer sends all bytes through the pipe and frees its object. The consumer reads into a separate allocation, verifies it and frees it.
* **Offset** uses the shared allocator. The producer sends an eight-byte Body offset. The consumer reads the same bytes directly and releases the object. The pipe provides publication and ownership transfer in this example. Applications must supply their own synchronization for Body access.

These measurements include pipe traffic, allocation, initialization, verification and release. Applications with a different transport, queue depth or payload distribution can have a different crossover point.

## 3. Individual replacements in v0.2.0

The [original 280 samples](results.csv) use a different order of operations. A worker selects a shuffled position, verifies and frees one live object, immediately allocates its replacement and writes its first and last bytes. The following tables report **median millions of completed pairs per second** over seven rounds. Compare rates within each experiment.

### Processes sharing one arena

All workers map one Head and one 128 MiB Body with `MAP_SHARED`. Each worker owns 1024 live objects and replaces them in a deterministic, shuffled order. Both revisions use the same nested boxes and one root for the entire Body. The [baseline](https://github.com/array2d/nestedslotboxmalloc/commit/cb25fb92067ace1ecc85e0a168daadc7f72d289d) uses an atomic spin lock. The v0.2.0 design uses a robust process-shared mutex on Linux, bounded backoff and shared lookup hints updated on release.

| Mixed-size workers | Baseline | v0.2.0 | v0.2.0 range | Change |
| --- | ---: | ---: | ---: | ---: |
| 4 processes | 4.80 | 8.16 | 7.82–8.34 | 1.70× |
| 8 processes | 3.30 | 6.94 | 6.64–6.99 | 2.10× |
| 1 thread | 12.01 | 9.74 | 9.71–9.82 | 0.81× |

Eight processes still complete fewer pairs per second than four. One Head serializes their metadata updates. Backoff reduces repeated attempts to acquire a busy mutex. The measurements include the changes to the lookup path and cannot isolate the contribution of each change. The throughput test keeps each object's lifetime within a worker. The separate handoff test checks allocation by one process and release by another.

## 4. General-purpose allocators

The following comparison uses threads in one process. Each general-purpose allocator manages its usual process heap with default settings. nestedslotboxmalloc manages the same shared arena as above. Ordinary process heaps do not provide the shared-offset contract used in section 3.

| Workload | Threads | nestedslotboxmalloc | glibc | jemalloc | mimalloc | TCMalloc |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Reuse one 64-byte object | 1 | 17.93 | 96.14 | 93.21 | 103.68 | **136.71** |
| Scattered 64-byte objects | 1 | 8.83 | 83.49 | 102.55 | **143.19** | 141.41 |
| Mixed sizes | 1 | 9.74 | 30.22 | 67.71 | 88.23 | **106.98** |
| Large objects | 1 | 10.24 | 5.02 | 2.91 | 6.73 | **32.44** |
| Mixed sizes | 4 | 8.25 | 113.38 | 261.67 | **347.23** | 325.09 |
| Mixed sizes | 8 | 7.10 | 223.87 | 516.47 | **662.50** | 576.98 |

The largest gap occurs with many threads and small objects. General-purpose allocators can reuse memory locally. All nestedslotboxmalloc workers coordinate through the Head. The large-object workload favors reuse of a preallocated Body. Here nestedslotboxmalloc reached 2.04 times glibc's rate, but TCMalloc was faster. The test touches only the two endpoints of an object. Copying the entire payload would measure a different workload.

### Live capacity

The single-thread mixed workload ends with 793,680 requested bytes. Median usable capacities were 863,288 bytes for nestedslotboxmalloc, 801,744 for glibc, 808,024 for both jemalloc and mimalloc, and 803,224 for TCMalloc. The 8.77% excess for nestedslotboxmalloc is concentrated at one slot-width transition. Replaying the single-thread trace gives the following breakdown of the final 1,024 objects. All other sizes in this trace fit exactly.

| Requested (occupied) bytes | Objects | Padding per object | Total padding |
| --- | ---: | ---: | ---: |
| 23 (24) | 76 | 1 | 76 |
| 505 (512) | 97 | 7 | 679 |
| 513 (1024) | 75 | 511 | 38,325 |
| 600 (1024) | 72 | 424 | 30,528 |

The 513- and 600-byte requests account for **68,853 of 69,608 padding bytes (98.92%)**. A 504-byte object fits in 63 eight-byte slots. A 505-byte request moves up to a 512-byte slot, and 513 bytes require two such slots. The frequency of these requests matters when sizing a Body for a particular application.

These figures describe live allocations only. They exclude allocator metadata, retained free space and resident memory.

## 5. Measurement protocol for the original samples

- Ubuntu 22.04.5, Linux 6.8.0-110-generic, Intel Core i9-9900KF, GCC 11.4.0, CMake Release. The CPU affinity mask was 0–7 and 15. Workers could move within this set.
- glibc 2.35, jemalloc 5.2.1, mimalloc 2.0.5 built in Release mode, and the minimal TCMalloc library from gperftools 2.9.1. Ubuntu's packaged mimalloc reported debug level 2, so the recorded run uses the matching source build.
- Each round rotates the allocator order. Each allocator runs in a fresh process for that round. The driver verifies the providers of `malloc`, `free` and `malloc_usable_size` on Linux. Each nestedslotboxmalloc case gets a fresh 4 MiB node pool and 128 MiB Body.
- Each worker generates a fixed trace of 8192 requests with seed 123456789 plus the worker index. It fills its live set and warms up for one full trace before the start signal. The clock stops at the last worker's finish time. Setup, capacity queries and final release are outside the timed interval. Allocation failure or a mismatched marker aborts the run.
- Reuse and scattered workloads have 1 and 1024 live objects respectively. Mixed workloads draw from 8, 23, 64, 128, 256, 504, 505, 512, 513, 600, 1024, 2048 and 4096 bytes. Large requests use powers of two from 32 KiB through 1 MiB with 32 objects live.
- In the CSV, `cb25fb9` identifies the baseline. The other rows identify v0.2.0 or the selected system library. Compute throughput as `pairs * 1000 / elapsed_nanoseconds`. Group by allocator, workload, worker type and worker count.

## 6. Reproduce on Ubuntu 22.04 x86-64

### Shared-memory samples with Boost.Interprocess

Use the [baseline tree](https://github.com/array2d/nestedslotboxmalloc/tree/caaa59d) to reproduce the historical controls and their source fingerprints.

The published comparison uses 70 Boost samples and 35 nestedslotboxmalloc samples from separate runs on the same host. The other 42 samples measure pipe transfers in section 2. A full run of the command below rotates the three allocators across rounds.

The shared-memory run uses the same Ubuntu host described above with all 16 logical processors available, GCC and G++ 11.4.0 and Boost 1.74.0 headers. Run the following commands from the repository root with the Boost development headers installed. The output goes to the build directory. Omitting `-DCOMPARE_BOOST_INTERPROCESS=ON` gives a C11-only run with 77 samples. The full comparison has 147 samples. The main library always builds as C11.

```bash
./ci/deps.sh
cmake -S . -B build/comparison -DCMAKE_BUILD_TYPE=Release -DCOMPARE_BOOST_INTERPROCESS=ON
cmake --build build/comparison --target shared-memory --parallel
taskset -c 0-15 build/comparison/benchmark/shared-memory > build/comparison/shared-memory.csv
```

In [shared-memory.csv](shared-memory.csv), a zero in `object_bytes` denotes a mixed-size trace. Group by operation, process count and object size. Each sample reports `objects * 1000 / elapsed_nanoseconds` in millions of objects per second. For the handoff rows, the two processes are one producer and one consumer.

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

### Fixed-total and hint experiments

The Bash recipe below builds temporary variants from the same source files. The fixed-total build splits 1,024 live positions evenly across workers and runs one worker count at a time. The hint experiment changes only the body of `nestedslotboxmalloc_remember_box` in a temporary copy of the header. The driver accepts a round number so the shell can alternate the builds. Both variants omit the pipe experiments. Compilation and all 175 additional samples took 94.355 seconds of wall time on the evaluation host, with dependencies already available. This duration is separate from the per-sample timers.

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

### Recompute the historical tables

The historical controls use 322 timing rows. The [six-way experiment](#six-shared-memory-configurations) and [layout comparison](#compact-leaves) have separate samples. The two data files together contain 46 groups of seven rounds. The original file uses `operation`, `processes` and `object_bytes` as a group key. The additional file adds `experiment`. The Python program below prints tuples of (rate, round, source file, line) for the median, lower quartile and upper quartile in that order. It counts the header as line 1 and uses the original object counts and elapsed times. See the [experimental design](../doc/overleaf/sections/04-experimental-design.tex) for the estimator and the [results](../doc/overleaf/sections/05-evaluation.tex) for the tables.

```python
import csv
from collections import defaultdict
from pathlib import Path

groups = defaultdict(list)
for name in ("shared-memory.csv", "shared-memory-ablation.csv"):
    path = Path("benchmark") / name
    with path.open() as samples:
        for line, row in enumerate(csv.DictReader(samples), start=2):
            key = (row.get("experiment", "original"), row["operation"],
                   int(row["processes"]), int(row["object_bytes"]))
            rate = 1000 * int(row["objects"]) / int(row["elapsed_nanoseconds"])
            groups[key].append((rate, int(row["round"]), name, line))
for key, samples in sorted(groups.items()):
    samples.sort()
    print(key, samples[3], samples[1], samples[5])
```

**Trace a reported ratio.** Select `simple_seq_fit`, 16 processes and `object_bytes = 0` in both files. Each sample covers 1,048,576 replacements in groups of 16. Round 7 independently ranks fourth in each group. The elapsed times at [line 142 of the per-worker run](shared-memory.csv#L142) and [line 176 of the fixed-total run](shared-memory-ablation.csv#L176) are 20,455,756,252 and 1,656,366,738 nanoseconds. Equal operation counts cancel in the ratio of rates. Dividing the first duration by the second gives **12.35×** after rounding. This compares two configurations of Boost sequential fit. The reuse interval and collection procedure also differ.

**Check the failure cases.** The [model test](../tutorial/18_model_check.c) exercises metadata exhaustion and disconnected runs. The [Ubuntu check at revision 97278f8](https://github.com/array2d/nestedslotboxmalloc/actions/runs/49198191223) also exercises lock-owner death in the Linux-only part of the test. Run the following commands after the configuration step in section 6. The test target uses four threads and 10,000 iterations. The last command repeats the model check at the larger setting used in the paper.

```bash
cmake --build build/comparison --target 01_basic 05_multiprocess 18_model_check --parallel
ctest --test-dir build/comparison --output-on-failure -R '^(01_basic|05_multiprocess|18_model_check)$'
build/comparison/tutorial/18_model_check 8 50000
```

### Original heap and shared-arena samples

Check out v0.2.0 in a working tree containing the baseline commit. Use Bash, a C compiler, CMake, an authenticated GitHub CLI, jq, curl and the Ubuntu jemalloc runtime. Adjust the CPU mask for a different host. The commands use a temporary build directory and leave the published CSV intact.

```bash
set -euo pipefail
./ci/deps.sh
work=$(mktemp -d)
cmake -S . -B "$work/build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$work/build" --target allocator-comparison --parallel
mkdir -p "$work/baseline/build" "$work/allocators"
git archive cb25fb9 | tar -x -C "$work/baseline"
cp -R build/dependencies "$work/baseline/build/"
cd "$work"
cmake -S baseline -B baseline-build -DCMAKE_BUILD_TYPE=Release
cmake --build baseline-build --target allocator-comparison --parallel
cd allocators
apt-get download libtcmalloc-minimal4
dpkg-deb -x libtcmalloc-minimal4_*.deb .
archive=mimalloc_2.0.5+ds.orig.tar.xz
curl -fsSL "https://archive.ubuntu.com/ubuntu/pool/universe/m/mimalloc/$archive" -o "$archive"
echo "a6cdd5d3b52d84d44288abcfee7ea241bd455295e40867f0c1d3f385ae258f7d  $archive" | sha256sum -c -
mkdir -p mimalloc-source
tar -xf "$archive" --strip-components=1 -C mimalloc-source
cmake -S mimalloc-source -B mimalloc-release -DCMAKE_BUILD_TYPE=Release -DMI_BUILD_TESTS=OFF -DMI_BUILD_STATIC=OFF -DMI_BUILD_OBJECT=OFF
cmake --build mimalloc-release --parallel 4
ls -l mimalloc-release/libmimalloc*
cd ..
binary=./build/benchmark/allocator-comparison
directory="$PWD/allocators/usr/lib/x86_64-linux-gnu"
libraries=(baseline nestedslotboxmalloc libc.so.6 libjemalloc.so.2 libmimalloc.so.2.0 libtcmalloc_minimal.so.4.5.9)
"$binary" > results.csv
for round in {1..7}; do
  for ((position=0; position<6; ++position)); do
    library=${libraries[$(((round - 1 + position) % 6))]}
    case "$library" in
      baseline) taskset -c 0-7,15 ./baseline-build/benchmark/allocator-comparison nestedslotboxmalloc "$round" | sed 's/,nestedslotboxmalloc,/,cb25fb9,/' >> results.csv; continue ;;
      nestedslotboxmalloc|libc.so.6) preload="" ;;
      libjemalloc.so.2) preload="$library" ;;
      libmimalloc.so.2.0) preload="$PWD/allocators/mimalloc-release/$library" ;;
      *) preload="$directory/$library" ;;
    esac
    taskset -c 0-7,15 env LD_PRELOAD="$preload" "$binary" "$library" "$round" >> results.csv
  done
  echo "round $round complete"
done
wc -l results.csv
```

The numbered C programs in this directory cover individual allocation patterns and locks. CMake places their executables in `build/benchmark/`. Running `python3 benchmark/bench_csv.py` collects their rate lines in `build/benchmark/samples.csv`.

# Allocation and release under contention

[Cross-process release](cross-process-release.csv) · [Controls with reuse](shared-allocator-comparison.csv) · [Six-way driver](shared-allocator-comparison.cpp) · [Capacity](leaf-capacity.csv) · [8 GiB](#full-8-gib-shared-body) · [Lock comparison](#one-lock-bit-per-box) · [Paper](../doc/overleaf/main.tex)

## Six shared-memory configurations

### Cross-process release without reuse

Every allocator receives the same work. Each sample starts a new executable with a fresh arena. One group allocates all 32,768 objects, then writes them. A separate group checks every byte before releasing any object. No new request can consume a released object. The arrow shows the producer and consumer counts. At **16 → 16**, 32 workers participate and at most 16 perform work in a phase.

All rates below are **millions of objects per second**, reported as the median (lower–upper quartile) of twelve runs. The first table times all four phases together, counting each object once.

| Allocator | Mixed, 1 → 1 | Mixed, 16 → 16 | 600 bytes, 1 → 1 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 2.189 (2.019–2.212) | 5.607 (4.425–5.945) | 2.131 (2.124–2.160) |
| Binary buddy | 1.534 (1.484–1.552) | 0.789 (0.687–0.805) | 1.694 (1.670–1.704) |
| Cxlalloc | 2.766 (2.704–2.774) | 10.827 (10.102–11.017) | 3.731 (3.716–3.768) |
| Lightning | 0.632 (0.629–0.636) | 0.646 (0.637–0.650) | 0.796 (0.794–0.804) |
| Boost tree best fit | 1.959 (1.915–1.973) | 0.574 (0.541–0.586) | 2.532 (2.486–2.541) |
| Boost sequential fit | 2.284 (2.042–2.353) | 0.805 (0.768–0.881) | 3.052 (3.024–3.097) |

**What is held constant.** Each group has 1, 8 or 16 processes. Each producer and its corresponding consumer cover the same consecutive range of indices. Producer index `i` runs on logical processor `i` and consumer index `i` on `(i + 1) % 16`. The controller generates the same mixed sequence for every run with seed 123456789, or uses a fixed length of 23 or 600 bytes. All workers attach before timing and stay alive until the end. There is no warm-up in the measured arena.

1. Producers store each allocation's 64-bit offset or handle in a shared array.
2. Producers fill the requested bytes with the low byte of the object index and put the full index in the first four bytes.
3. Consumers reconstruct and compare every requested byte. A mismatch aborts the sample.
4. Consumers release every object. Each release runs in a different process from the allocation.

The controller times each phase across its entry and exit barriers. The clock includes synchronization, offset conversion and page faults during the phases. Process startup, attachment and teardown fall outside it. We rotate allocator order, group sizes and lengths. See [experimental design](../doc/overleaf/sections/04-experimental-design.tex) for the generator and [evaluation](../doc/overleaf/sections/05-evaluation.tex) for the results.

**What remains different.** The pinned Cxlalloc [C interface](https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc-static/src/lib.rs#L32-L39) and [build features](https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/Cargo.toml) expose no switch for turning off its thread-local allocator. We keep default recovery and give each worker a distinct identity. An owner can draw fresh blocks from [its own slab](https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/heap.rs#L227-L240) before any release occurs. A [remote release](https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/heap.rs#L329-L407) can update a slab counter. The timer stops at call completion. This experiment cannot establish when another process can reuse that space. Each allocator retains its own synchronization, bookkeeping and [memory budget](#hardware-versions-and-memory-budgets).

### Which phase accounts for the gap?

Mixed requests, 16 → 16. The last column uses each run's object count divided by its allocation time plus release time. The first four columns time one phase each. The last column excludes the write and verification phases.

| Allocator | Allocate | Write | Verify | Release | Allocate and release |
| --- | ---: | ---: | ---: | ---: | ---: |
| Nested Slot Boxes | 16.205 (13.064–18.239) | 14.457 (11.146–15.634) | 25.738 (23.634–26.808) | 79.833 (59.573–93.337) | 13.653 (10.656–15.116) |
| Binary buddy | 1.573 (1.391–1.591) | 13.104 (10.832–13.321) | 21.170 (19.141–21.545) | 2.001 (1.917–2.040) | 0.873 (0.794–0.892) |
| Cxlalloc | 115.063 (100.976–121.385) | 25.169 (24.869–25.448) | 28.540 (27.356–29.658) | 109.020 (91.502–127.242) | 56.886 (48.348–58.464) |
| Lightning | 0.924 (0.919–0.927) | 15.079 (14.916–15.380) | 24.737 (20.451–25.543) | 2.801 (2.744–2.858) | 0.695 (0.690–0.700) |
| Boost tree best fit | 1.246 (1.191–1.285) | 24.314 (24.036–24.614) | 28.678 (27.837–29.450) | 1.159 (1.083–1.180) | 0.599 (0.564–0.614) |
| Boost sequential fit | 2.256 (1.976–2.330) | 24.701 (24.228–25.543) | 34.025 (32.594–34.402) | 1.484 (1.309–1.604) | 0.859 (0.834–0.946) |

Cxlalloc processes **1.93 times** as many objects per second as Nested Slot Boxes over the full workload, **4.17 times** as many over the two allocator phases, **7.10 times** as many during allocation and **1.37 times** as many during release. Focus first on finding and reserving a run. These measurements cannot separate search time, shared access records, locking, first touches or owner-local allocation.

### Release after verification

Only the final phase is timed below. All objects are 600 bytes.

| Allocator | 1 → 1 | 8 → 8 | 16 → 16 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 30.182 (30.012–30.297) | 128.364 (117.382–157.159) | 79.058 (65.060–100.767) |
| Binary buddy | 11.737 (11.319–11.796) | 3.129 (3.024–3.281) | 2.204 (2.157–2.269) |
| Cxlalloc | 41.934 (41.492–42.346) | 148.426 (135.994–158.868) | 147.242 (134.323–155.769) |
| Lightning | 4.186 (4.136–4.217) | 3.730 (3.556–3.824) | 3.217 (2.931–3.298) |
| Boost tree best fit | 13.904 (13.277–14.593) | 3.211 (2.948–3.446) | 1.339 (1.151–1.433) |
| Boost sequential fit | 19.031 (17.988–19.375) | 0.429 (0.287–0.490) | 1.513 (1.400–1.607) |

With 23-byte objects the ranking changes. These are release rates under the same protocol.

| Allocator | 1 → 1 | 8 → 8 | 16 → 16 |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 31.910 (31.626–32.649) | 145.520 (140.586–154.808) | 101.316 (74.974–139.182) |
| Binary buddy | 14.453 (14.226–14.511) | 3.257 (3.239–3.302) | 2.489 (2.471–2.514) |
| Cxlalloc | 46.103 (45.772–48.354) | 53.194 (51.416–57.446) | 74.769 (69.284–81.888) |
| Lightning | 4.809 (4.731–4.846) | 4.293 (4.047–4.430) | 3.586 (3.426–3.690) |
| Boost tree best fit | 33.316 (31.667–33.576) | 1.927 (1.626–1.987) | 1.333 (1.139–1.449) |
| Boost sequential fit | 57.365 (55.866–58.520) | 1.091 (0.639–1.684) | 2.509 (2.292–3.063) |

At 8 → 8, Nested Slot Boxes leads on 23-byte releases alone. Counting all four phases gives 23.851 million objects per second for Nested Slot Boxes and 32.334 for Cxlalloc. A faster release phase does not guarantee a faster transfer.

<details>
<summary>Recompute the six rates for every configuration without reuse</summary>

The [648 observations](cross-process-release.csv) cover six allocators, three group sizes, three request patterns and twelve rounds. Zero request bytes selects the mixed trace. The SHA-256 digest is `e7835be7a4661d8017fa61fcefc255e3e49bd25f2c7878e944bc9cdc59c022b3`. Run from the repository root.

```python
import csv
from collections import defaultdict
from statistics import median

groups = defaultdict(list)
with open("benchmark/cross-process-release.csv") as samples:
    for row in csv.DictReader(samples):
        key = row["allocator"], row["producers"], row["request_bytes"]
        assert row["consumers"] == row["producers"]
        times = [int(row[phase + "_nanoseconds"]) for phase in ("allocate", "write", "verify", "release")]
        assert sum(times) == int(row["total_nanoseconds"])
        for phase, elapsed in zip(("allocate", "write", "verify", "release", "total", "allocator"),
                                  times + [sum(times), times[0] + times[3]]):
            groups[key + (phase,)].append(1000 * int(row["objects"]) / elapsed)
assert len(groups) == 324
for key, values in sorted(groups.items()):
    rates = sorted(values)
    assert len(rates) == 12
    print(*key, f"{median(rates):.3f} ({median(rates[:6]):.3f}--{median(rates[6:]):.3f})")
```

</details>

### Can a third process reuse the released offsets?

A release can complete before the space becomes available to another process. We ran a separate **untimed** check with all six adapters on the same Ubuntu host. Each of the 36 configurations returned exactly the same count in three rounds. The table counts **distinct matching starting offsets** in the next allocation batch.

1. Start three distinct processes on logical processors 0, 1 and 2, with a fresh arena. Keep all three alive until the last step.
2. The first process allocates and writes 32,768 objects of one size. The second verifies every byte, then releases either all objects or all except indices divisible by 64 or 8, counting from zero.
3. The third process allocates as many objects of the same size as were released. Keep all replacements live and count the intersection of their starting offsets with the released offsets. Verify both the surviving and replacement payloads before cleanup.

| Allocator | 23 bytes, none kept | 23 bytes, keep 1/64 | 23 bytes, keep 1/8 | 600 bytes, none kept | 600 bytes, keep 1/64 | 600 bytes, keep 1/8 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| **Replacements requested** | **32,768** | **32,256** | **28,672** | **32,768** | **32,256** | **28,672** |
| Nested Slot Boxes | 32,768 | 32,256 | 28,672 | 32,768 | 32,256 | 28,672 |
| Binary buddy | 32,768 | 32,256 | 28,672 | 32,768 | 32,256 | 28,672 |
| Cxlalloc | 32,760 | 0 | 0 | 32,724 | 5,076 | 0 |
| Lightning | 32,768 | 32,256 | 28,672 | 32,768 | 32,256 | 28,672 |
| Boost tree best fit | 32,768 | 32,256 | 28,672 | 32,768 | 32,256 | 28,672 |
| Boost sequential fit | 32,768 | 32,256 | 28,672 | 32,768 | 32,256 | 28,672 |

All six satisfied every request. With 600-byte objects and one survivor per 64, Nested Slot Boxes and four other configurations reused all 32,256 released offsets. Cxlalloc reused 5,076 (15.74%). All other replacements used different starting offsets. The counts measure placement in a single refill. They cannot establish resident memory, leakage, latency or a general bound on fragmentation.

The [Cxlalloc size classes](https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/size/small.rs#L39-L68) and [remote release counter](https://github.com/nwtnni/cxlalloc/blob/eba659a27ebd580cc72069dfb0bce625ef0580ca/cxlalloc/src/heap.rs#L369-L407) explain this pattern. A 32,768-byte slab holds 54 blocks of 600 bytes. The first batch fills 606 slabs and leaves 44 objects in a partial slab. The 512 survivors at stride 64 occupy distinct full slabs. That leaves (606 − 512) × 54 = 5,076 blocks in completely released full slabs. At stride 8, every full slab retains an object. For a 23-byte request the 24-byte class fits 1,365 blocks per slab, so both strides leave survivors in every full slab.

<details>
<summary>Reproduce the 108 offset checks in the same Ubuntu build directory</summary>

Run after the build below, in the directory containing `comparison.cpp` and `objects/`. The pipeline uses the driver up to its entry point and supplies the untimed test. It writes allocator, request length, retention stride (zero means release all), replacement count and distinct matches, in execution order. The three rounds rotate the allocator order by one place. The raw output had SHA-256 `eb19910f8c9be9ce241ea968a581815ec4c1ca33b126095511d9a0fa20b25dc4`.

```bash
set -euo pipefail
ulimit -c 0
{
  sed '/^int main(/,$d' comparison.cpp
  cat <<'PROGRAM'
#include <set>
template<class Allocator>
int reuse(const char *name, unsigned length, unsigned period) {
    Allocator pool;
    auto *original = reinterpret_cast<uint64_t *>(shared(fresh_objects * sizeof(uint64_t)));
    int ready[2], finish[2];
    if (pipe(ready) || pipe(finish)) std::abort();
    unsigned char signal = 1;
    auto retained = [&](unsigned index) { return period && index % period == 0; };
    for (unsigned process = 0; process < 3; ++process) {
        auto child = fork();
        if (child < 0) std::abort();
        if (child) {
            receive(ready[0], signal);
            continue;
        }
        cpu_set_t affinity;
        CPU_ZERO(&affinity);
        CPU_SET(process, &affinity);
        if (sched_setaffinity(0, sizeof(affinity), &affinity)) std::abort();
        pool.attach(process, 3);
        auto check = [&](uint64_t offset, unsigned index) {
            unsigned char expected[600];
            fill_object(expected, index, length);
            if (std::memcmp(expected, pool.address(offset), length)) std::abort();
        };
        if (process == 0) {
            for (unsigned index = 0; index < fresh_objects; ++index) {
                original[index] = pool.allocate(length);
                fill_object(pool.address(original[index]), index, length);
            }
        }
        if (process == 1) {
            for (unsigned index = 0; index < fresh_objects; ++index) check(original[index], index);
            for (unsigned index = 0; index < fresh_objects; ++index)
                if (!retained(index)) pool.release(original[index]);
        }
        if (process == 2) {
            std::set<uint64_t> released;
            for (unsigned index = 0; index < fresh_objects; ++index)
                if (!retained(index)) released.insert(original[index]);
            unsigned count = released.size(), hits = 0;
            uint64_t replacement[fresh_objects];
            for (unsigned index = 0; index < count; ++index) {
                replacement[index] = pool.allocate(length);
                hits += released.erase(replacement[index]);
                fill_object(pool.address(replacement[index]), fresh_objects + index, length);
            }
            for (unsigned index = 0; index < fresh_objects; ++index)
                if (retained(index)) check(original[index], index);
            for (unsigned index = 0; index < count; ++index) check(replacement[index], fresh_objects + index);
            std::printf("%s,%u,%u,%u,%u\n",name,length,period,count,hits);
            std::fflush(stdout);
            for (unsigned index = 0; index < count; ++index) pool.release(replacement[index]);
            for (unsigned index = 0; index < fresh_objects; ++index)
                if (retained(index)) pool.release(original[index]);
        }
        send(ready[1], signal);
        receive(finish[0], signal);
        _exit(0);
    }
    for (unsigned index = 0; index < 3; ++index) send(finish[1], signal);
    for (unsigned index = 0; index < 3; ++index) {
        int status;
        if (wait(&status) < 0 || status) std::abort();
    }
    return 0;
}
int main(int count, char **arguments) {
    if (count != 4) return 2;
    std::string allocator = arguments[1];
    unsigned length = std::stoul(arguments[2]), period = std::stoul(arguments[3]);
    if ((length != 23 && length != 600) || (period != 0 && period != 8 && period != 64)) return 2;
    if (allocator == "nestedslotboxmalloc") return reuse<Nested>(arguments[1], length, period);
    if (allocator == "binary_buddy") return reuse<Buddy>(arguments[1], length, period);
    if (allocator == "cxlalloc") return reuse<Cxlalloc>(arguments[1], length, period);
    if (allocator == "lightning") return reuse<Lightning>(arguments[1], length, period);
    if (allocator == "tree_best_fit") return reuse<Boost<rbtree_best_fit<mutex_family>>>(arguments[1], length, period);
    if (allocator == "sequential_fit") return reuse<Boost<simple_seq_fit<mutex_family>>>(arguments[1], length, period);
    return 2;
}
PROGRAM
} | g++ -std=gnu++17 -O3 -march=native -DNDEBUG -pthread -Wall -Wextra -Werror -Iinclude -Iboost/usr/include -iquote lightning/inc -iquote cxlalloc/cxlalloc-static/include -iquote . -x c++ - -x none objects/*.o cxlalloc/target/release/libcxlalloc_static.a -lrt -ldl -o reuse
{
allocators=(nestedslotboxmalloc binary_buddy cxlalloc lightning tree_best_fit sequential_fit)
for round in {1..3}; do
  for length in 23 600; do
    for period in 0 8 64; do
      for position in {0..5}; do
        allocator=${allocators[(position+round-1)%6]}
        timeout 25 taskset -c 0-15 ./reuse "$allocator" "$length" "$period"
      done
    done
  done
done
} > reuse.csv
sort reuse.csv | uniq -c
```

</details>

### Controls with reuse

The [earlier runs](shared-allocator-comparison.csv) permit allocation after release. The live set, verification work and timing boundaries also change. Comparing the two experiments cannot isolate the benefit of reusing objects. Each cell below is the median of twelve runs in **millions of operations per second** on one Ubuntu host. The first two columns count mixed-size replacements. The third counts complete transfers between two processes, including the write, message, verification, consumer release and acknowledgment. Read down a column to compare allocators.

| Allocator | 1 process | 16 processes | 600 bytes, consumer release |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 10.772 | 30.104 | 5.158 |
| Binary buddy | 2.503 | 0.742 | 3.296 |
| Cxlalloc | 31.355 | 153.940 | 7.307 |
| Lightning | 7.467 | 5.665 | 1.299 |
| Boost tree best fit | 4.508 | 0.673 | 4.916 |
| Boost sequential fit | 25.137 | 0.640 | 6.878 |

Nested Slot Boxes ranked second with sixteen workers and third for the 600-byte handoff. Cxlalloc led all three columns. Lightning refers to the extracted allocator with logging, excluding its object store. Binary buddy uses a process-shared mutex. These results use local shared memory on one machine.

![Six allocators compared at one and sixteen workers and with a consumer releasing 23-byte and 600-byte objects](../doc/overleaf/extra/shared-memory-throughput.svg)

### What changed from the Head lock?

The [historical campaign](https://github.com/array2d/nestedslotboxmalloc/blob/df30580bc096974c8f37b5978c15f4e9dc329095/benchmark/shared-allocator-comparison.csv) used the same sizes, counts and release policies with the earlier Head lock. Its three medians for Nested Slot Boxes were 10.222, 6.179 and 5.571. The current sixteen-process rate is **4.87×** the earlier observation. The 600-byte handoff rate is **7.41% lower**. These are separate sessions. Cxlalloc also changed from 170.583 to 153.940 at sixteen processes. The [alternating comparison](#one-lock-bit-per-box) controls session order for the nested implementation change.

<details>
<summary>Previous six-way measurements at df30580</summary>

| Allocator | 1 process | 16 processes | 600 bytes, consumer release |
| --- | ---: | ---: | ---: |
| Nested Slot Boxes | 10.222 | 6.179 | 5.571 |
| Binary buddy | 2.553 | 0.814 | 3.346 |
| Cxlalloc | 31.231 | 170.583 | 7.300 |
| Lightning | 7.425 | 5.987 | 1.300 |
| Boost tree best fit | 4.646 | 0.662 | 5.019 |
| Boost sequential fit | 24.971 | 0.639 | 6.907 |

[Previous protocol and driver](https://github.com/array2d/nestedslotboxmalloc/blob/df30580bc096974c8f37b5978c15f4e9dc329095/benchmark/README.md#six-shared-memory-configurations)

</details>

### Workers release their own objects

Each run shares 1,024 positions equally across the workers. Worker numbers start at zero. Each repeats an 8,192-entry xorshift trace seeded with 123456789 plus its number. Each group verifies the endpoints of 16 objects, releases all 16 and issues 16 individual requests. After 8,192 warm-up requests per worker, the timer covers 262,144 replacements across the arena. See the [trace and timing rules](../doc/overleaf/sections/04-experimental-design.tex).

| Allocator | 1 | 2 | 4 | 8 | 16 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Nested Slot Boxes | 10.772 | 18.226 | 30.744 | 38.566 | 30.104 |
| Binary buddy | 2.503 | 1.353 | 1.002 | 0.888 | 0.742 |
| Cxlalloc | 31.355 | 64.134 | 124.160 | 196.172 | 153.940 |
| Lightning | 7.467 | 7.481 | 7.452 | 7.279 | 5.665 |
| Boost tree best fit | 4.508 | 1.390 | 0.974 | 0.873 | 0.673 |
| Boost sequential fit | 25.137 | 1.020 | 0.808 | 0.689 | 0.640 |

### Two-second sensitivity check

The median sixteen-worker fixed-count interval was 1.711 ms for Cxlalloc and 8.709 ms for Nested Slot Boxes. We repeated the sixteen-worker trace for at least two seconds per run, alternating between 64 and 1,024 live positions per process. Each worker tests the common deadline every 1,024 replacements. Rates divide all completed replacements by the time through the last worker's finish. The longest run took 2.246 seconds. Cells show median (lower–upper quartile) across six rotating rounds in millions of replacements per second.

| Allocator | 1,024 total positions | 16,384 total positions |
| --- | ---: | ---: |
| Nested Slot Boxes | 34.569 (32.163–37.460) | 32.784 (30.563–35.505) |
| Binary buddy | 0.806 (0.805–0.809) | 0.665 (0.623–0.699) |
| Cxlalloc | 239.800 (224.875–249.586) | 254.707 (251.439–258.043) |
| Lightning | 3.520 (3.273–3.814) | 2.818 (2.595–3.159) |
| Boost tree best fit | 0.771 (0.759–0.784) | 0.766 (0.750–0.775) |
| Boost sequential fit | 0.642 (0.638–0.645) | 0.069 (0.068–0.070) |

Cxlalloc's lead over Nested Slot Boxes grew from 5.11× to 6.94× when the window increased at the same occupancy. With 16,384 positions the ratio was 7.77×. Boost sequential fit fell from 0.642 to 0.069 as the live set grew. The absolute rates depend on both the measurement window and the live set.

### The consumer releases the objects

A producer on logical processor 0 fills a batch of 64 objects and sends their offsets to a consumer on processor 1. The consumer checks every byte and releases the objects before acknowledging the batch. One run warms up with 4,096 objects and transfers 262,144 timed objects. The two processes alternate. Allocator calls do not overlap.

| Allocator | 23 bytes | 504 bytes | 505 bytes | 600 bytes |
| --- | ---: | ---: | ---: | ---: |
| Nested Slot Boxes | 6.968 | 5.573 | 5.862 | 5.158 |
| Binary buddy | 3.598 | 3.378 | 3.389 | 3.296 |
| Cxlalloc | 11.200 | 7.746 | 7.766 | 7.307 |
| Lightning | 1.359 | 1.309 | 1.303 | 1.299 |
| Boost tree best fit | 6.148 | 5.031 | 5.044 | 4.916 |
| Boost sequential fit | 10.611 | 7.528 | 7.487 | 6.878 |

<details>
<summary>Control with producer release after acknowledgment</summary>

The consumer verifies the same payload and sends the same reply. The producer releases the batch after the reply. The 5.571 rate below is the current producer control. The previous campaign happened to report the same rounded number for consumer release.

| Allocator | 23 bytes | 504 bytes | 505 bytes | 600 bytes |
| --- | ---: | ---: | ---: | ---: |
| Nested Slot Boxes | 7.141 | 5.678 | 5.948 | 5.571 |
| Binary buddy | 3.744 | 3.433 | 3.425 | 3.344 |
| Cxlalloc | 12.247 | 8.200 | 8.186 | 7.655 |
| Lightning | 1.413 | 1.345 | 1.327 | 1.330 |
| Boost tree best fit | 6.546 | 5.061 | 4.904 | 4.752 |
| Boost sequential fit | 11.246 | 7.728 | 7.646 | 7.167 |

</details>

### Hardware, versions and memory budgets

The [paper](../doc/overleaf/sections/05-evaluation.tex) compares [Nested Slot Boxes with box locks](https://github.com/array2d/nestedslotboxmalloc/tree/40dc346d7b0f87cdbe49e682f714e0831db8afd1) with a locked [binary buddy](https://github.com/spaskalev/buddy_alloc/tree/a217813f7b518e3560b43fec087579780c6a593e), [Cxlalloc](https://github.com/nwtnni/cxlalloc/tree/eba659a27ebd580cc72069dfb0bce625ef0580ca), an adapted [Lightning allocator](https://github.com/nwtnni/lightning/tree/15ac77b54fbbd5c503146c622ddf1084e6a45bfc) and two Boost.Interprocess algorithms. All timings use one Intel Core i9-9900KF on Ubuntu 22.04.5 with Linux 6.8.0-149-generic, GNU C and C++ 11.4.0, Rust 1.88.0 and Boost 1.74.0. Cxlalloc uses local shared memory. No experiment uses a Compute Express Link device or multiple hosts.

**Memory and portability.** Only the [capacity experiment](#capacity-at-a-fixed-budget) fixes both budgets. The timed tests use a 128 MiB Body plus a 4 MiB pool and prefix for the nested layout, 128 MiB plus external metadata for the buddy, and a 128 MiB segment including metadata for each Boost algorithm. The buddy needs the same inherited address and an added process-shared mutex. Lightning uses 128 MiB after its store header and retains undo logging. Cxlalloc starts with a 128 MiB small heap and can grow other mappings.

<details>
<summary>Recompute the 90 control medians and quartile pairs</summary>

The [1,008 measurements](shared-allocator-comparison.csv) include 360 fixed-count worker runs, 576 transfer runs and 72 two-second worker runs. The CSV has SHA-256 `e72b1e5d11d9bc551f86a08f9af8d33cc4d28cb04eb4da7a6863e963cea7a43e`. Each row identifies the round, configuration, process count, request size (zero for mixed), releasing process, group or batch size, warm-up count, completions, elapsed nanoseconds, total worker positions and target window. Handoff has zero worker positions. Fixed-count runs have zero target window.

```python
import csv
from collections import defaultdict
from statistics import median

groups = defaultdict(list)
with open("benchmark/shared-allocator-comparison.csv") as samples:
    for row in csv.DictReader(samples):
        key = tuple(row[field] for field in ("allocator", "processes", "request_bytes",
                                             "released_by", "positions", "window_nanoseconds"))
        groups[key].append(1000 * int(row["objects"]) / int(row["elapsed_nanoseconds"]))
assert len(groups) == 90
for key, observations in sorted(groups.items()):
    rates = sorted(observations)
    assert len(rates) == (12 if key[-1] == "0" else 6)
    half = len(rates) // 2
    print(*key, f"{median(rates):.3f} ({median(rates[:half]):.3f}--{median(rates[half:]):.3f})")
```

</details>

<details>
<summary>Build and run the six-way experiment on Ubuntu 22.04</summary>

Run the Bash block from the repository root with a C++17 toolchain, Rust 1.88.0 through rustup, Git, GitHub CLI, jq, curl and logical processors 0–15 available. It copies the [driver](shared-allocator-comparison.cpp) and downloads pinned sources into a temporary directory. The 648 samples without reuse took 22.688 seconds excluding the build. The second block reruns the controls. The original 1,008 controls took 251.914 seconds with the [earlier driver and recipe](https://github.com/array2d/nestedslotboxmalloc/blob/1ec9d071b980d01fb43a6f59b8262110110ecb12/benchmark/README.md#hardware-versions-and-memory-budgets).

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
echo '0a81492f0947087ae1248ddf94dbf1302ecd7c8106078eca46aa79f1433b399d  comparison.cpp' | sha256sum -c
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
g++ -std=gnu++17 -O3 -march=native -DNDEBUG -pthread -Wall -Wextra -Werror -Iinclude -Iboost/usr/include -iquote lightning/inc -iquote cxlalloc/cxlalloc-static/include -iquote . comparison.cpp objects/*.o cxlalloc/target/release/libcxlalloc_static.a -lrt -ldl -o comparison
{
allocators=(nestedslotboxmalloc binary_buddy cxlalloc lightning tree_best_fit sequential_fit)
groups=(1 8 16)
requests=(0 23 600)
echo 'round,allocator,producers,consumers,request_bytes,objects,allocate_nanoseconds,write_nanoseconds,verify_nanoseconds,release_nanoseconds,total_nanoseconds'
for round in {1..12}; do
  for group in {0..2}; do
    workers=${groups[(group+round-1)%3]}
    for step in {0..2}; do
      bytes=${requests[(step+group+round-1)%3]}
      for position in {0..5}; do
        allocator=${allocators[(position+round-1)%6]}
        timeout 30 taskset -c 0-15 ./comparison "$allocator" "$workers" cross_process "$round" "$bytes"
      done
    done
  done
done
} > "$work/cross-process-release.csv"
echo "$work/cross-process-release.csv"

{
allocators=(nestedslotboxmalloc binary_buddy cxlalloc lightning tree_best_fit sequential_fit)
requests=(23 504 505 600)
echo 'round,allocator,processes,request_bytes,released_by,batch,warmup,objects,elapsed_nanoseconds,positions,window_nanoseconds'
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
for round in {1..6}; do
  windows=(sustained expanded)
  if (( round % 2 == 0 )); then windows=(expanded sustained); fi
  for window in "${windows[@]}"; do
    for position in {0..5}; do
      allocator=${allocators[(position+round-1)%6]}
      timeout 30 taskset -c 0-15 ./comparison "$allocator" 16 "$window" "$round"
    done
  done
done
} > "$work/shared-allocator-comparison.csv"
echo "$work/shared-allocator-comparison.csv"
```

</details>

## Capacity at a fixed budget

The two external-metadata configurations accept the same 128 MiB Body and 8,388,882-byte metadata budget. This structural test stops at the first failure and checks disjointness and reuse. The [72 observations](leaf-capacity.csv) cover three identical repetitions and a smaller 4 MiB pool for Nested Slot Boxes. The [paper](../doc/overleaf/sections/05-evaluation.tex) explains why 23-byte requests benefit and 257-byte requests tie. This test gives no throughput ranking.

<details>
<summary>Reproduce the capacity checks</summary>

Continue in the temporary working directory from the six-way build.

```bash
cat > "capacity.c" <<'END'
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
cat > "buddy.c" <<'END'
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
cc -std=c11 -O3 -DNDEBUG -pthread -Iinclude -Ibuild/dependencies/include -c src/nestedslotboxmalloc.c -o allocator.o
cc -std=c11 -O2 -pthread -Iinclude capacity.c allocator.o -o probe
cc -std=c11 -O2 buddy.c -o buddy
for repetition in 1 2 3; do
    ./probe box_lock > "capacity-$repetition.csv"
    ./buddy >> "capacity-$repetition.csv"
    cmp capacity-1.csv "capacity-$repetition.csv"
done
{
  echo 'layout,body_bytes,head_bytes,request_bytes,capacity_bytes,live_objects,occupied_bytes,repetition'
  for repetition in 1 2 3; do sed "s/$/,$repetition/" "capacity-$repetition.csv"; done
} > "leaf-capacity.csv"
```

</details>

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

The largest median at 1,024 positions per worker occurs at eight processes. At sixteen processes the median declines to 33.676 million/s. The host has eight physical cores. Run variation also grows at eight and sixteen workers. These measurements cover the combined implementation changes and exclude cross-process release, recovery and reclamation latency. Use the two rows for one worker as separate runs of the same workload. The six-way study above uses a different driver and run length.

**Capacity with equal total budgets.** On Apple M4 with Apple Clang 21.0.0, the two implementations used the same 128 MiB Body and the same 4,194,504-byte Head. The slot-boundary checks in the [capacity probe](#capacity-at-a-fixed-budget) use an external occupancy array. Three runs per build returned identical counts.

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

## Historical experiments

Earlier comparisons use different allocation layouts, budgets or kernels. These links preserve their original reproduction commands and measurements.

- [Compact leaves and the full-record baseline](https://github.com/array2d/nestedslotboxmalloc/blob/df30580bc096974c8f37b5978c15f4e9dc329095/benchmark/README.md#compact-leaves) · [capacity](https://github.com/array2d/nestedslotboxmalloc/blob/df30580bc096974c8f37b5978c15f4e9dc329095/benchmark/leaf-capacity.csv) · [throughput](leaf-throughput.csv)
- [Earlier Boost comparisons and occupancy controls](https://github.com/array2d/nestedslotboxmalloc/blob/df30580bc096974c8f37b5978c15f4e9dc329095/benchmark/README.md#1-shared-allocation-compared-with-boostinterprocess) · [samples](shared-memory.csv) · [ablation](shared-memory-ablation.csv)
- [Passing an offset or copying an object](https://github.com/array2d/nestedslotboxmalloc/blob/df30580bc096974c8f37b5978c15f4e9dc329095/benchmark/README.md#2-passing-an-offset-or-copying-an-object)
- [General-purpose allocators and original v0.2.0 results](https://github.com/array2d/nestedslotboxmalloc/blob/df30580bc096974c8f37b5978c15f4e9dc329095/benchmark/README.md#4-general-purpose-allocators) · [samples](results.csv)
- [Ubuntu reproduction guide for those experiments](https://github.com/array2d/nestedslotboxmalloc/blob/df30580bc096974c8f37b5978c15f4e9dc329095/benchmark/README.md#6-reproduce-on-ubuntu-2204-x86-64)

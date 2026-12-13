# Allocation and release under contention

[Shared-memory samples](shared-memory.csv) · [Shared-memory driver](shared-memory.c) · [v0.2.0 samples](results.csv) · [Heap comparison](allocator-comparison.c) · [Shared-memory handoff](../tutorial/05_multiprocess.c) · [Allocator design](../README.md)

A shared arena lets one process allocate an object and another release it using only its Body offset. Two experiments isolate different costs. The first keeps objects within a worker and measures competition for one allocator. The second hands each object to a different process and measures the cost of delivering its contents.

## 1. Shared allocation compared with Boost.Interprocess

With one process, Boost’s `simple_seq_fit` completed **1.95×** as many replacements per second as nestedslotboxmalloc. At every higher process count tested, `rbtree_best_fit` was the faster Boost algorithm and nestedslotboxmalloc led both. The ratio peaked at **9.02×** with four processes.

The table reports **millions of object replacements per second** across all workers. Each rate is the median of seven rounds. The last column divides nestedslotboxmalloc’s median by the higher of the two Boost medians, using the [unrounded measurements](shared-memory.csv).

| Processes | nestedslotboxmalloc | Boost `rbtree_best_fit` | Boost `simple_seq_fit` | Ratio to faster Boost |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 10.00 | 3.73 | **19.52** | 0.51× |
| 2 | **9.65** | 1.42 | 0.50 | 6.81× |
| 4 | **8.82** | 0.98 | 0.25 | 9.02× |
| 8 | **7.41** | 0.87 | 0.12 | 8.49× |
| 16 | **5.27** | 0.79 | 0.05 | 6.66× |

**At eight processes**, nestedslotboxmalloc’s throughput was 8.49× that of `rbtree_best_fit` and 60.62× that of `simple_seq_fit`. Its own throughput fell from 10.00 million at one process to 5.27 million at sixteen. One mutex still serializes updates to the Head. Each additional worker also adds 1,024 live objects, so this experiment cannot isolate the cost of lock contention.

The [paper](../doc/shared-memory-allocation.md#5-evaluation) repeats this comparison with 1,024 live objects across the entire arena. The ranking stays the same. At sixteen workers, sequential fit reaches 0.633 million replacements per second in that experiment, compared with 0.051 million here. The [additional samples](shared-memory-ablation.csv) also cover a build with shared recent-box hints disabled.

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

The published comparison uses 70 Boost samples and 35 nestedslotboxmalloc samples from separate runs on the same host. The other 42 samples measure pipe transfers in section 2. A full run of the command below rotates the three allocators across rounds.

The shared-memory run uses the same Ubuntu host described above with all 16 logical processors available, GCC and G++ 11.4.0 and Boost 1.74.0 headers. Run the following commands from the repository root with the Boost development headers installed. The output goes to the build directory. Omitting `-DCOMPARE_BOOST_INTERPROCESS=ON` gives a C11-only run with 77 samples. The full comparison has 147 samples. The main library always builds as C11.

```bash
./ci/deps.sh
cmake -S . -B build/comparison -DCMAKE_BUILD_TYPE=Release -DCOMPARE_BOOST_INTERPROCESS=ON
cmake --build build/comparison --target shared-memory --parallel
taskset -c 0-15 build/comparison/benchmark/shared-memory > build/comparison/shared-memory.csv
```

In [shared-memory.csv](shared-memory.csv), a zero in `object_bytes` denotes a mixed-size trace. Group by operation, process count and object size. Each sample reports `objects * 1000 / elapsed_nanoseconds` in millions of objects per second. For the handoff rows, the two processes are one producer and one consumer.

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

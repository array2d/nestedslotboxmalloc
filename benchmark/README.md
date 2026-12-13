# Allocation and release under contention

[Raw samples](results.csv) · [C11 driver](allocator-comparison.c) · [Shared-memory handoff](../tutorial/05_multiprocess.c) · [Allocator design](../README.md)

A replacement pair verifies and frees one live object, allocates its replacement and writes its first and last bytes. Results below are **median millions of completed pairs per second** over seven rounds. Higher is faster. The [CSV](results.csv) contains all 280 samples, including elapsed nanoseconds, pair counts, live bytes and the actual library supplying the allocation function.

## 1. Processes sharing one arena

All workers map one Head and one 128 MiB Body with `MAP_SHARED`. Each worker owns 1024 live objects and replaces them in a deterministic, shuffled order. Both revisions use the same nested boxes and one root for the entire Body. The [baseline](https://github.com/array2d/nestedslotboxmalloc/commit/cb25fb92067ace1ecc85e0a168daadc7f72d289d) uses an atomic spin lock. The current design uses a robust process-shared mutex on Linux, bounded backoff and shared lookup hints updated on release.

| Mixed-size workers | Baseline | Current | Current range | Change |
| --- | ---: | ---: | ---: | ---: |
| 4 processes | 4.80 | 8.16 | 7.82–8.34 | 1.70× |
| 8 processes | 3.30 | 6.94 | 6.64–6.99 | 2.10× |
| 1 thread | 12.01 | 9.74 | 9.71–9.82 | 0.81× |

Eight processes still complete fewer pairs per second than four. One Head serializes their metadata updates. Backoff reduces repeated attempts to acquire a busy mutex. The measurements include the changes to the lookup path and cannot isolate the contribution of each change. The throughput test keeps each object's lifetime within a worker. The separate handoff test checks allocation by one process and release by another.

## 2. General-purpose allocators

The following comparison uses threads in one process. Each general-purpose allocator manages its usual process heap with default settings. nestedslotboxmalloc manages the same shared arena as above. Ordinary process heaps do not provide the shared-offset contract used in section 1.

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

The single-thread mixed workload ends with 793,680 requested bytes. Median usable capacities were 863,288 bytes for nestedslotboxmalloc, 801,744 for glibc, 808,024 for both jemalloc and mimalloc, and 803,224 for TCMalloc. The 8.77% excess for nestedslotboxmalloc includes the jump from 512 to 1024 bytes when the request reaches 513. These figures describe live allocations only. They exclude allocator metadata, retained free space and resident memory.

## 3. Measurement protocol

- Ubuntu 22.04.5, Linux 6.8.0-110-generic, Intel Core i9-9900KF, GCC 11.4.0, CMake Release. The CPU affinity mask was 0–7 and 15. Workers could move within this set.
- glibc 2.35, jemalloc 5.2.1, mimalloc 2.0.5 built in Release mode, and the minimal TCMalloc library from gperftools 2.9.1. Ubuntu's packaged mimalloc reported debug level 2, so the recorded run uses the matching source build.
- Each round rotates the allocator order. Each allocator runs in a fresh process for that round. The driver verifies the providers of `malloc`, `free` and `malloc_usable_size` on Linux. Each nestedslotboxmalloc case gets a fresh 4 MiB node pool and 128 MiB Body.
- Each worker generates a fixed trace of 8192 requests with seed 123456789 plus the worker index. It fills its live set and warms up for one full trace before the start signal. The clock stops at the last worker's finish time. Setup, capacity queries and final release are outside the timed interval. Allocation failure or a mismatched marker aborts the run.
- Reuse and scattered workloads have 1 and 1024 live objects respectively. Mixed workloads draw from 8, 23, 64, 128, 256, 504, 505, 512, 513, 600, 1024, 2048 and 4096 bytes. Large requests use powers of two from 32 KiB through 1 MiB with 32 objects live.
- In the CSV, `cb25fb9` identifies the baseline. The other rows identify the current allocator or the selected system library. Compute throughput as `pairs * 1000 / elapsed_nanoseconds`. Group by allocator, workload, worker type and worker count.

## 4. Reproduce on Ubuntu 22.04 x86-64

Run from a Git checkout containing the baseline commit. Use Bash, a C compiler, CMake, an authenticated GitHub CLI, jq, curl and the Ubuntu jemalloc runtime. Adjust the CPU mask for a different host. The commands use a temporary build directory and leave the published CSV intact.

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

The numbered C programs in this directory cover individual allocation patterns and locks. CMake places their executables in `build/benchmark/`. Running `python3 benchmark/bench_csv.py` collects their rate lines in `build/benchmark/samples.csv`. The optional `bench_lmdb.py` measures a database workload separately.

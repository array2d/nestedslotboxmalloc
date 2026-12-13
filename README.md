# nestedslotboxmalloc

[![Build and test](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml/badge.svg)](https://github.com/array2d/nestedslotboxmalloc/actions/workflows/ci.yml) · [C11 header](include/nestedslotboxmalloc/nestedslotboxmalloc.h) · [Examples](tutorial/01_basic.c) · [Benchmarks](benchmark/README.md) · [License](LICENSE)

A C11 allocator for a fixed region of shared memory. One process can allocate an object, publish its byte offset and let another process release it, even when their mappings start at different virtual addresses.

See **[Nested Slot Boxes for Process-Shared Memory](doc/shared-memory-allocation.md)** for the model, correctness argument and comparison with both Boost.Interprocess allocation algorithms.

## How a nested slot box works

The **Head** stores the allocation tree. The **Body** contains only application data. A box divides its interval into 64 equal slots. One slot can hold a smaller box, or an object can occupy up to 63 adjacent slots.

![The blue Head has a root nodehead and a child nodehead. In the orange Body, nodebody 0 spans 32 KiB and nodebody 1 covers its first 512 bytes. A requests 23 bytes (24 occupied) at offset 488. B requests 600 bytes (1024 occupied) at offset 31744.](doc/slot-tree.svg)

A blue `nodehead` describes an orange `nodebody`. The lower orange row magnifies root slot 0. Parentheses show the occupied length after padding.

| Object | Requested (occupied) bytes | Placement | Body offset |
| --- | ---: | --- | ---: |
| A | 23 (24) | Three 8-byte slots in the child | 488 |
| B | 600 (1,024) | Two 512-byte slots in the root | 31,744 |

The Body size must be $8\cdot64^K$ bytes for an integer $K\geq1$. Each request rounds up to a multiple of the smallest slot width $8\cdot64^n$ that can fit it in 63 slots. For B, 75 eight-byte slots would be required, so the allocator uses two 512-byte slots.

## Run the example

From the repository root, fetch the pinned blockmalloc header with `jq` and an authenticated GitHub CLI. Define both implementation macros in exactly one translation unit.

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

**The allocator synchronizes the Head. The application synchronizes all Body access and object lifetimes.** Share a Head only across compatible library and platform layouts. A process that dies while holding the lock can leave the arena unusable. See [failure handling](doc/shared-memory-allocation.md#33-boundary-and-failure-cases).

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/tutorial/18_model_check 8 50000
```

[Model checks](tutorial/18_model_check.c) cover rounding, node exhaustion, fragmentation and overlapping objects. The [benchmark guide](benchmark/README.md) includes the optional Boost.Interprocess build and raw results. The library itself requires only C11 and POSIX threads plus the blockmalloc header.

**Migrating from v0.2.0.** Rebuild the library and callers together for the four-argument initializer. Existing separate mappings use `NESTEDSLOTBOXMALLOC_SEPARATE`. The v0.2.0 Head format is unchanged. For older formats, read live objects with the original library and migrate them to a fresh arena.

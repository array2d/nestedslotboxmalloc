#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <stdint.h>
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>

#define LOOPS 10000

int main() {

    size_t metadata_size = 16 * 1024 * 1024;
    size_t data_size = 8ULL * 64 * 64 * 64 * 64;
    uint8_t *metadata = calloc(1, metadata_size);
    uint8_t *data = malloc(data_size);
    if (nestedslotboxmalloc_initialize(metadata, metadata_size, data_size, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) != 0) { printf("init failed\n"); return 1; }

    size_t sizes[] = {8, 64, 512, 4096};
    uint64_t live[4] = {0};
    int live_n = 0;
    int n_sizes = sizeof(sizes) / sizeof(sizes[0]);

    clock_t start = clock();
    for (int i = 0; i < LOOPS; i++) {
        if (live_n >= 2) {
            int idx = i % live_n;
            nestedslotboxmalloc_free(metadata, live[idx]);
            live[idx] = live[--live_n];
        }
        size_t sz = sizes[i % n_sizes];
        uint64_t off = nestedslotboxmalloc_allocate(metadata, sz);
        if (off == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) { printf("alloc failed at %d\n", i); return 1; }
        *(uint64_t *)(data + off) = i;
        if (live_n < 4) live[live_n++] = off;
    }
    for (int i = 0; i < live_n; i++) nestedslotboxmalloc_free(metadata, live[i]);

    clock_t end = clock();
    printf("Time taken: %f seconds\n", (double)(end - start) / CLOCKS_PER_SEC);
    nestedslotboxmalloc_destroy(metadata);
    free(metadata); free(data);
    return 0;
}

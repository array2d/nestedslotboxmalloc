#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <stdint.h>

#include <nestedslotboxmalloc/nestedslotboxmalloc.h>

#define SMALL_OBJECT_SIZE 8

#define DATA_SIZE (8ULL * 64 * 64 * 64)

int main() {
    uint8_t *metadata = calloc(1, 4 * 1024 * 1024);
    uint8_t *data = malloc(DATA_SIZE);
    if (!metadata || !data) {
        perror("Failed to allocate memory for nestedslotboxmalloc");
        return 1;
    }

    if (nestedslotboxmalloc_initialize(metadata, 4 * 1024 * 1024, DATA_SIZE, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) != 0) {
        printf("Failed to initialize nestedslotboxmalloc\n");
        free(metadata);
        free(data);
        return 1;
    }

    printf("Phase 1: Allocating small objects until full...\n");
    int capacity = 1000000;
    void **ptrs = malloc(capacity * sizeof(void *));
    if (!ptrs) {
        perror("Failed to allocate ptrs array");
        free(metadata);
        free(data);
        return 1;
    }

    int alloc_count = 0;
    while (1) {
        uint64_t object_offset = nestedslotboxmalloc_allocate(metadata, SMALL_OBJECT_SIZE);
        if (object_offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) {
            break;
        }
        if (alloc_count >= capacity) {
            capacity *= 2;
            ptrs = realloc(ptrs, capacity * sizeof(void *));
            if (!ptrs) {
                perror("Failed to realloc ptrs array");
                free(metadata);
                free(data);
                return 1;
            }
        }
        ptrs[alloc_count] = data + object_offset;
        *(uint64_t *)ptrs[alloc_count] = alloc_count;
        alloc_count++;
    }
    printf("Allocated %d small objects\n", alloc_count);

    printf("Phase 2: Starting random free/malloc loop (2s limit)...\n");
    srand(time(NULL));
    long long loop_count = 0;
    int failed = 0;
    clock_t start = clock();

    while (1) {
        if (loop_count > 0 && (loop_count % 5000 == 0) && (double)(clock() - start) / CLOCKS_PER_SEC > 2.0) break;
        int random_index = rand() % alloc_count;
        void *ptr_to_free = ptrs[random_index];

        uint64_t offset = (uint8_t *)ptr_to_free - data;
        nestedslotboxmalloc_free(metadata, offset);

        uint64_t new_offset = nestedslotboxmalloc_allocate(metadata, SMALL_OBJECT_SIZE);
        if (new_offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) {
            printf("Re-allocation failed at loop %lld\n", loop_count);
            failed = 1;
            break;
        }

        ptrs[random_index] =  data + new_offset;
        *(uint64_t *)ptrs[random_index] = random_index;

        loop_count++;

        if (loop_count % 10000 == 0) {
            clock_t current = clock();
            double elapsed = (double)(current - start) / CLOCKS_PER_SEC;
            printf("Loop %lld: Time elapsed %.2f seconds\n", loop_count, elapsed);
        }
    }

    for (int i = 0; i < alloc_count; i++) {
        uint64_t offset= (uint8_t *)ptrs[i] - data;
        nestedslotboxmalloc_free(metadata, offset);
    }
    free(ptrs);
    nestedslotboxmalloc_destroy(metadata);
    free(metadata);
    free(data);
    printf("Stress test completed after %lld loops.\n", loop_count);
    return failed;
}

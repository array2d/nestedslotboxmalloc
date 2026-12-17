#define _POSIX_C_SOURCE 200809L
#define BLOCKMALLOC_IMPLEMENTATION
#define NESTEDSLOTBOXMALLOC_IMPLEMENTATION
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

struct extent {size_t offset, charge;};

static int compare(const void *left, const void *right) {
    size_t first = ((const struct extent *)left)->offset;
    size_t second = ((const struct extent *)right)->offset;
    return (first > second) - (first < second);
}

static void examine(size_t gibibytes) {
    const size_t sizes[] = {32768,262144,1048576,4194304,16777216,67108864,134217728,536870912};
    size_t total = 0, budget = gibibytes << 30, span = 8;
    for (unsigned index = 0; index < 8; index++) total += sizes[index];
    size_t count = (budget / 4 * 3 / total) * 8;
    while (span < budget) span *= 64;
    size_t bytes = nestedslotboxmalloc_metadata_size(16u << 20);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    struct extent *live = calloc(count, sizeof(*live)), *ordered = calloc(count, sizeof(*ordered));
    assert(count && head && live && ordered);
    assert(!nestedslotboxmalloc_initialize(head, bytes, span, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING));
    if (span > budget) assert(nestedslotboxmalloc_allocate(head, span - budget) == budget);
    unsigned epoch;
    size_t rejected = 0, completed = 0;
    for (epoch = 0; epoch <= 8 && !rejected; epoch++) {
        completed = 0;
        for (size_t index = 0; index < count; index++) {
            if (epoch) nestedslotboxmalloc_free(head, live[index].offset);
            live[index].charge = 0;
            size_t request = sizes[(index + epoch) % 8];
            size_t offset = nestedslotboxmalloc_allocate(head, request);
            if (offset == UINT64_MAX) {
                rejected = request;
                break;
            }
            size_t charge = nestedslotboxmalloc_allocated_size(head, offset);
            assert(charge >= request && charge <= budget && offset <= budget - charge);
            live[index] = (struct extent){offset,charge};
            completed++;
        }
        size_t valid = 0;
        for (size_t index = 0; index < count; index++)
            if (live[index].charge) ordered[valid++] = live[index];
        qsort(ordered, valid, sizeof(*ordered), compare);
        for (size_t index = 1; index < valid; index++)
            assert(ordered[index-1].offset + ordered[index-1].charge <= ordered[index].offset);
    }
    printf("%zu,%zu,%zu,%zu,%d,%zu,%zu,%zu,%zu,%zu\n",gibibytes,span,count,count/8*total,
           rejected ? (int)epoch - 1 : -1,completed,rejected,(size_t)head->node_pool.used_blocks,
           (size_t)head->node_pool.malloc_blocks,(size_t)head->node_pool.capacity);
    for (size_t index = 0; index < count; index++)
        if (live[index].charge) nestedslotboxmalloc_free(head, live[index].offset);
    if (span > budget) nestedslotboxmalloc_free(head, budget);
    assert(head->node_pool.used_blocks == 1);
    nestedslotboxmalloc_destroy(head);
    free(head);
    free(live);
    free(ordered);
}

int main(void) {
    for (size_t size = 8; size <= 512; size *= 8) examine(size);
    examine(2048);
}

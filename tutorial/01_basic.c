#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>

enum {
    leaf_size = 8 * NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE,
    body_size = leaf_size * NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE
};

static int exercise(void *head, uint8_t *body) {
    enum { first_request = 23, second_request = 600 };
    uint64_t first = nestedslotboxmalloc_allocate(head, first_request);
    uint64_t second = nestedslotboxmalloc_allocate(head, second_request);
    uint64_t first_capacity = nestedslotboxmalloc_allocated_size(head, first);
    uint64_t second_capacity = nestedslotboxmalloc_allocated_size(head, second);
    size_t width = second_request <= leaf_size - 8 ? 8 : leaf_size;
    size_t occupied = (second_request + width - 1) / width * width;
    uint64_t end = width == 8 ? first : body_size;
    if (first != leaf_size - 24 || second != end - occupied || first_capacity != 24 || second_capacity != occupied ||
        nestedslotboxmalloc_allocated_size(head, first + 8) != 0)
        return EXIT_FAILURE;

    memset(nestedslotboxmalloc_data_pointer(body, second), 0x5a, second_request);
    nestedslotboxmalloc_free(head, first);
    uint64_t replacement = nestedslotboxmalloc_allocate(head, 8);
    printf("A %d (%" PRIu64 ") at %" PRIu64 "    B %d (%" PRIu64 ") at %" PRIu64
           "    replacement at %" PRIu64 "\n",
           first_request, first_capacity, first, second_request, second_capacity, second, replacement);
    if (replacement != leaf_size - 8 || body[second] != 0x5a || body[second + second_request - 1] != 0x5a)
        return EXIT_FAILURE;
    nestedslotboxmalloc_free(head, replacement);
    nestedslotboxmalloc_free(head, second);
    return EXIT_SUCCESS;
}

int main(void) {
    uint8_t *body = malloc(body_size);
    const size_t head_size = nestedslotboxmalloc_metadata_size(16 * 1024);
    void *head = calloc(1, head_size);
    if (!body || nestedslotboxmalloc_initialize(head, head_size, body_size, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) return EXIT_FAILURE;
    printf("separate    ");
    int result = exercise(head, body);
    nestedslotboxmalloc_destroy(head);
    free(head);
    free(body);
    if (result != EXIT_SUCCESS) return result;

    const size_t region_size = head_size + body_size;
    uint8_t *region = calloc(1, region_size);
    if (nestedslotboxmalloc_initialize(region, region_size, body_size, NESTEDSLOTBOXMALLOC_CONTIGUOUS, NESTEDSLOTBOXMALLOC_BIN_PACKING))
        return EXIT_FAILURE;
    printf("contiguous  ");
    result = exercise(region, region + head_size);
    nestedslotboxmalloc_destroy(region);
    free(region);
    return result;
}

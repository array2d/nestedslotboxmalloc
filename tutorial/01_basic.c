#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>

int main(void) {
    const size_t body_size = 32768;
    const size_t head_size = nestedslotboxmalloc_metadata_size(4096);
    void *head = calloc(1, head_size);
    uint8_t body[32768];
    if (nestedslotboxmalloc_initialize(head, head_size, body_size) != 0)
        return EXIT_FAILURE;

    uint64_t first = nestedslotboxmalloc_allocate(head, 23);
    uint64_t second = nestedslotboxmalloc_allocate(head, 600);
    if (first != 488 || second != 31744 ||
        nestedslotboxmalloc_allocated_size(head, first) != 24 ||
        nestedslotboxmalloc_allocated_size(head, first + 8) != 0 ||
        nestedslotboxmalloc_allocated_size(head, second) != 1024)
        return EXIT_FAILURE;

    memset(nestedslotboxmalloc_data_pointer(body, second), 0x5a, 600);
    nestedslotboxmalloc_free(head, first);
    uint64_t replacement = nestedslotboxmalloc_allocate(head, 8);
    printf("first=%" PRIu64 " second=%" PRIu64 " replacement=%" PRIu64 "\n",
           first, second, replacement);
    if (replacement != 504 || body[second] != 0x5a || body[second + 599] != 0x5a)
        return EXIT_FAILURE;
    nestedslotboxmalloc_free(head, replacement);
    nestedslotboxmalloc_free(head, second);
    nestedslotboxmalloc_destroy(head);
    free(head);
    return EXIT_SUCCESS;
}

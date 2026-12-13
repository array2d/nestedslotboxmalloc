#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <slotsboxmalloc/slotsboxmalloc.h>

int main(void) {
    const size_t data_size = 32768;
    const size_t metadata_size = slotsboxmalloc_metadata_size(data_size, 4096);
    void *metadata = calloc(1, metadata_size);
    uint8_t data[32768];
    if (slotsboxmalloc_initialize(metadata, metadata_size, data_size) != 0)
        return EXIT_FAILURE;

    uint64_t first = slotsboxmalloc_allocate(metadata, 23);
    uint64_t second = slotsboxmalloc_allocate(metadata, 600);
    if (first != 488 || second != 31744 ||
        slotsboxmalloc_allocated_size(metadata, first) != 24 ||
        slotsboxmalloc_allocated_size(metadata, first + 8) != 0 ||
        slotsboxmalloc_allocated_size(metadata, second) != 1024)
        return EXIT_FAILURE;

    memset(slotsboxmalloc_data_pointer(metadata, data, second), 0x5a, 600);
    slotsboxmalloc_free(metadata, first);
    uint64_t replacement = slotsboxmalloc_allocate(metadata, 8);
    printf("first=%" PRIu64 " second=%" PRIu64 " replacement=%" PRIu64 "\n",
           first, second, replacement);
    if (replacement != 504 || data[second] != 0x5a || data[second + 599] != 0x5a)
        return EXIT_FAILURE;
    slotsboxmalloc_free(metadata, replacement);
    slotsboxmalloc_free(metadata, second);
    free(metadata);
    return EXIT_SUCCESS;
}

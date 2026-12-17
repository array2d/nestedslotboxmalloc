#define _POSIX_C_SOURCE 200809L
#define BLOCKMALLOC_IMPLEMENTATION
#define NESTEDSLOTBOXMALLOC_IMPLEMENTATION
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

enum { width = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, budget = 128 << 20, objects = 94720, workers = 8, stripe = objects / workers };
static const size_t requests[] = {23, 64, 128, 256, 600, 1024, 2312, 4096};
struct extent { size_t offset, length; };
static struct extent ordered[objects];
static size_t span = 8;

static size_t unit(size_t request) {
    size_t bytes = 8;
    while (request > bytes * (width - 1)) bytes *= width;
    return bytes;
}

static size_t rounded(size_t request) {
    size_t bytes = unit(request);
    return (request + bytes - 1) / bytes * bytes;
}

static int compare_offsets(const void *first, const void *second) {
    const struct extent *left = first, *right = second;
    return (left->offset > right->offset) - (left->offset < right->offset);
}

static size_t maximum_run(size_t start, size_t end, size_t bytes) {
    size_t box = bytes * width;
    size_t first = (start + bytes - 1) / bytes * bytes;
    size_t stop = end / bytes * bytes;
    if (stop <= first) return 0;
    size_t boundary = (first / box + 1) * box;
    if (stop <= boundary) return stop - first;
    if (stop >= boundary + box) return box;
    return stop - boundary > boundary - first ? stop - boundary : boundary - first;
}

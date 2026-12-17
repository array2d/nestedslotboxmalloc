#include "placement.h"
static struct extent live[objects];
static nestedslotboxmalloc_head *initialize(size_t pool) {
    size_t bytes = nestedslotboxmalloc_metadata_size(pool);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    assert(head && !nestedslotboxmalloc_initialize(head, bytes, span, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING));
    if (span > budget) assert(nestedslotboxmalloc_allocate(head, span - budget) == budget);
    return head;
}

static void destroy(nestedslotboxmalloc_head *head) {
    if (span > budget) nestedslotboxmalloc_free(head, budget);
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static int reconstruct(const size_t *histogram, int descending) {
    nestedslotboxmalloc_head *head = initialize(4u << 20);
    size_t count = 0;
    for (unsigned group = 0; group < 8; group++) {
        unsigned kind = descending ? 7 - group : group;
        for (size_t index = 0; index < histogram[kind]; index++) {
            size_t offset = nestedslotboxmalloc_allocate(head, requests[kind]);
            if (offset == UINT64_MAX) goto finished;
            size_t length = nestedslotboxmalloc_allocated_size(head, offset);
            assert(length == rounded(requests[kind]) && offset <= budget - length);
            ordered[count++] = (struct extent){offset, length};
        }
    }
finished:
    qsort(ordered, count, sizeof(*ordered), compare_offsets);
    for (size_t index = 1; index < count; index++) assert(ordered[index].offset >= ordered[index-1].offset + ordered[index-1].length);
    for (size_t index = 0; index < count; index++) nestedslotboxmalloc_free(head, ordered[index].offset);
    destroy(head);
    return count == objects;
}

static size_t history[17 * objects];

static unsigned visit(unsigned chunk, unsigned epoch, unsigned step) {
    unsigned rank = step / chunk % workers;
    return (rank + epoch) % workers * stripe + step / (workers * chunk) * chunk + step % chunk;
}

static int retry_with_one_more_record(unsigned chunk, unsigned stop, size_t capacity) {
    size_t pool = ((capacity + 1) * (6 * width + (capacity < 8192 ? 2 : 4)) + 7) & ~(size_t)7;
    nestedslotboxmalloc_head *head = initialize(pool);
    assert(head->node_pool.capacity == capacity + 1);
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    nestedslotboxmalloc_record_index held = nestedslotboxmalloc_allocate_record(&context);
    assert(held > 0);
    size_t *locations = calloc(objects, sizeof(*locations));
    assert(locations);
    for (unsigned position = 0; position <= stop; position++) {
        unsigned epoch = position / objects;
        unsigned index = visit(chunk, epoch, position % objects);
        size_t size = requests[(index + epoch) % 8];
        if (epoch) nestedslotboxmalloc_free(head, locations[index]);
        if (position == stop) {
            assert(nestedslotboxmalloc_allocate(head, size) == UINT64_MAX);
            assert(nestedslotboxmalloc_allocate(head, size) == UINT64_MAX);
            nestedslotboxmalloc_return_record(&context, held);
        }
        locations[index] = nestedslotboxmalloc_allocate(head, size);
        if (position < stop) assert(locations[index] == history[position]);
        else if (locations[index] != UINT64_MAX) {
            assert(head->node_pool.used_blocks == capacity + 1);
            assert(nestedslotboxmalloc_allocated_size(head, locations[index]) == rounded(size));
            assert(locations[index] <= budget - rounded(size));
        }
    }
    int accepted = 1;
    size_t count = 0;
    for (unsigned index = 0; index < objects; index++) {
        if (locations[index] == UINT64_MAX) {
            accepted = 0;
            continue;
        }
        ordered[count++] = (struct extent){locations[index], nestedslotboxmalloc_allocated_size(head, locations[index])};
    }
    assert(count == objects - 1 + (size_t)accepted);
    qsort(ordered, count, sizeof(*ordered), compare_offsets);
    for (size_t index = 1; index < count; index++) assert(ordered[index].offset >= ordered[index-1].offset + ordered[index-1].length);
    for (size_t index = 0; index < count; index++) nestedslotboxmalloc_free(head, ordered[index].offset);
    free(locations);
    destroy(head);
    return accepted;
}

static void measure(unsigned chunk) {
    nestedslotboxmalloc_head *head = initialize(4u << 20);
    size_t histogram[8] = {0};
    unsigned epoch = 0, step = 0;
    size_t request = 0;
    for (; epoch <= 16; epoch++) {
        for (step = 0; step < objects; step++) {
            unsigned index = visit(chunk, epoch, step);
            unsigned kind = (index + epoch) % 8;
            if (epoch) {
                nestedslotboxmalloc_free(head, live[index].offset);
                live[index].length = 0;
                histogram[(kind + 7) % 8]--;
            }
            histogram[kind]++;
            size_t offset = nestedslotboxmalloc_allocate(head, requests[kind]);
            if (offset == UINT64_MAX) {
                request = requests[kind];
                assert(nestedslotboxmalloc_allocate(head, request) == UINT64_MAX);
                goto finished;
            }
            size_t length = nestedslotboxmalloc_allocated_size(head, offset);
            assert(rounded(requests[kind]) == length && offset <= budget - length);
            history[epoch * objects + step] = offset;
            live[index] = (struct extent){offset, length};
        }
        for (size_t kind = 0; kind < 8; kind++) assert(histogram[kind] == objects / 8);
    }
finished:
    assert(epoch > 0);
    size_t count = 0, free_bytes = budget, run = 0, start = 0;
    for (size_t index = 0; index < objects; index++) {
        if (!live[index].length) continue;
        assert(nestedslotboxmalloc_allocated_size(head, live[index].offset) == live[index].length);
        ordered[count++] = live[index];
    }
    assert(count == objects - (request != 0));
    qsort(ordered, count, sizeof(*ordered), compare_offsets);
    for (size_t index = 0; index <= count; index++) {
        size_t end = index == count ? budget : ordered[index].offset;
        assert(start <= end);
        size_t gap = maximum_run(start, end, unit(request));
        if (gap > run) run = gap;
        if (index == count) break;
        start = end + ordered[index].length;
        free_bytes -= ordered[index].length;
    }
    printf("%u,%u,%u,%u,%zu,%zu,%zu,%zu,%zu,%zu,%zu,", width, chunk, epoch - 1, step, request, rounded(request),
           free_bytes, request ? run : 0, (size_t)head->node_pool.used_blocks, (size_t)head->node_pool.malloc_blocks, (size_t)head->node_pool.capacity);
    for (size_t index = 0; index < count; index++) nestedslotboxmalloc_free(head, ordered[index].offset);
    size_t capacity = head->node_pool.capacity;
    destroy(head);
    int extra = request ? retry_with_one_more_record(chunk, epoch * objects + step, capacity) : -1;
    int descending = request ? reconstruct(histogram, 1) : -1;
    int ascending = request ? reconstruct(histogram, 0) : -1;
    printf("%d,%d,%d\n", descending, ascending, extra);
    fflush(stdout);
}

int main(void) {
    while (span < budget) span *= width;
    measure(stripe);
    measure(8);
    measure(1);
}

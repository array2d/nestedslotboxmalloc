#define _GNU_SOURCE
#include "placement.h"
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <time.h>
#ifdef __linux__
#include <sched.h>
#endif

struct allocation {size_t offset, request, identity;};
struct outcome {size_t completed, rejected, instant;};
struct state {
    struct allocation allocations[objects];
    struct outcome outcomes[workers];
};
static struct state *state;
static unsigned char *body;
static nestedslotboxmalloc_head *head;
static size_t participants, count, rounds, rotate;
static int sockets[workers][2];
static pid_t children[workers];

static void *shared(size_t bytes) {
    void *memory = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    assert(memory != MAP_FAILED);
    return memory;
}

static size_t clock_reading(void) {
    struct timespec instant;
    assert(clock_gettime(CLOCK_MONOTONIC, &instant) == 0);
    return (size_t)instant.tv_sec * 1000000000 + instant.tv_nsec;
}

static void check_object(struct allocation object) {
    unsigned char *data = body + object.offset;
    assert(!memcmp(data, &object.identity, sizeof(object.identity)));
    for (size_t index = sizeof(object.identity); index < object.request; index++)
        assert(data[index] == (unsigned char)object.identity);
}

static void change(size_t rank, size_t epoch) {
    size_t length = count / participants;
    size_t first = (rank + epoch) % participants * length;
    struct outcome *result = &state->outcomes[rank];
    *result = (struct outcome){0};
    for (size_t index = first; index < first + length; index++) {
        struct allocation *object = &state->allocations[index];
        if (epoch) {
            assert(object->identity == (epoch - 1) * count + index + 1);
            check_object(*object);
            nestedslotboxmalloc_free(head, object->offset);
            object->request = 0;
        }
        size_t request = requests[(index + rotate * epoch) % 8];
        size_t offset = nestedslotboxmalloc_allocate(head, request);
        if (offset == UINT64_MAX) {
            result->instant = clock_reading();
            result->rejected = request;
            break;
        }
        assert(offset <= budget - rounded(request) && !(offset % 8));
        *object = (struct allocation){offset, request, epoch * count + index + 1};
        memset(body + offset, (unsigned char)object->identity, request);
        memcpy(body + offset, &object->identity, sizeof(object->identity));
        result->completed++;
    }
}

static void worker(size_t rank) {
    int channel = sockets[rank][1];
    for (size_t index = 0; index < participants; index++) {
        close(sockets[index][0]);
        if (index != rank) close(sockets[index][1]);
    }
#ifdef __linux__
    cpu_set_t permitted;
    assert(!sched_getaffinity(0, sizeof(permitted), &permitted));
    size_t ordinal = 0;
    int processor = 0;
    for (; processor < CPU_SETSIZE; processor++)
        if (CPU_ISSET(processor, &permitted) && ordinal++ == rank) break;
    assert(processor < CPU_SETSIZE);
    CPU_ZERO(&permitted);
    CPU_SET(processor, &permitted);
    assert(!sched_setaffinity(0, sizeof(permitted), &permitted));
#endif
    unsigned char epoch;
    while (read(channel, &epoch, 1) == 1) {
        change(rank, epoch);
        assert(write(channel, &epoch, 1) == 1);
    }
    _exit(0);
}

static size_t inspect(size_t request, size_t *available) {
    size_t live_count = 0, start = 0, largest = 0;
    *available = budget;
    for (size_t index = 0; index < count; index++) {
        struct allocation object = state->allocations[index];
        if (!object.request) continue;
        check_object(object);
        size_t length = nestedslotboxmalloc_allocated_size(head, object.offset);
        assert(length == rounded(object.request) && object.offset <= budget - length);
        ordered[live_count++] = (struct extent){object.offset, length};
    }
    if (!request) assert(live_count == count);
    qsort(ordered, live_count, sizeof(*ordered), compare_offsets);
    for (size_t index = 0; index <= live_count; index++) {
        size_t end = index == live_count ? budget : ordered[index].offset;
        assert(start <= end);
        size_t gap = maximum_run(start, end, unit(request));
        if (gap > largest) largest = gap;
        if (index == live_count) break;
        start = end + ordered[index].length;
        *available -= ordered[index].length;
    }
    return request ? largest : 0;
}

int main(int arguments, char **values) {
    assert(arguments == 6);
    participants = strtoul(values[1], NULL, 10);
    count = strtoul(values[2], NULL, 10);
    rounds = strtoul(values[3], NULL, 10);
    rotate = strtoul(values[4], NULL, 10);
    assert((participants == workers || participants == 1) && count && count <= objects && !(count % 64));
    assert(rounds && rounds <= 16 && rotate <= 1);
    while (span < budget) span *= width;
    size_t base = 4u << 20, record = 6 * width;
    size_t header = base / (record + 2) < 8192 ? 2 : 4;
    size_t capacity = base / (record + header) + strtoul(values[5], NULL, 10);
    size_t pool = ((capacity + 1) * (record + header) + 7) & ~(size_t)7;
    size_t bytes = nestedslotboxmalloc_metadata_size(pool);
    head = shared(bytes);
    state = shared(sizeof(*state));
    body = shared(budget);
    assert(!nestedslotboxmalloc_initialize(head, bytes, span, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING));
    if (span > budget) assert(nestedslotboxmalloc_allocate(head, span - budget) == budget);
    assert(head->node_pool.capacity == capacity + 1);
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    nestedslotboxmalloc_record_index held = nestedslotboxmalloc_allocate_record(&context);
    assert(held > 0);
    for (size_t rank = 0; rank < participants; rank++)
        assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets[rank]));
    for (size_t rank = 0; rank < participants; rank++) {
        children[rank] = fork();
        assert(children[rank] >= 0);
        if (!children[rank]) worker(rank);
    }
    for (size_t rank = 0; rank < participants; rank++) close(sockets[rank][1]);
    unsigned char epoch;
    size_t request = 0, failed = 0, completed = 0;
    for (epoch = 0; epoch <= rounds; epoch++) {
        for (size_t rank = 0; rank < participants; rank++)
            assert(write(sockets[rank][0], &epoch, 1) == 1);
        size_t earliest = UINT64_MAX;
        completed = 0;
        for (size_t rank = 0; rank < participants; rank++) {
            unsigned char response;
            assert(read(sockets[rank][0], &response, 1) == 1 && response == epoch);
            struct outcome result = state->outcomes[rank];
            completed += result.completed;
            if (result.rejected) {
                failed++;
                if (result.instant < earliest) {
                    earliest = result.instant;
                    request = result.rejected;
                }
            }
        }
        if (failed) break;
        assert(completed == count);
    }
    for (size_t rank = 0; rank < participants; rank++) {
        close(sockets[rank][0]);
        int status;
        assert(waitpid(children[rank], &status, 0) == children[rank] && WIFEXITED(status) && !WEXITSTATUS(status));
    }
    size_t available = 0, largest = inspect(request, &available);
    size_t occupied = head->node_pool.used_blocks - 1;
    size_t peak = head->node_pool.malloc_blocks - 1;
    assert(occupied <= peak && peak <= capacity);
    size_t attempt = UINT64_MAX;
    int accepted = -1, extra = -1;
    if (request) {
        attempt = nestedslotboxmalloc_allocate(head, request);
        if (attempt == UINT64_MAX) attempt = nestedslotboxmalloc_allocate(head, request);
        accepted = attempt != UINT64_MAX;
    }
    nestedslotboxmalloc_return_record(&context, held);
    if (!accepted) {
        attempt = nestedslotboxmalloc_allocate(head, request);
        extra = attempt != UINT64_MAX;
    }
    if (attempt != UINT64_MAX) {
        assert(nestedslotboxmalloc_allocated_size(head, attempt) == rounded(request));
        assert(largest >= rounded(request) && attempt <= budget - rounded(request));
        for (size_t index = 0; index < count; index++) {
            struct allocation object = state->allocations[index];
            if (object.request) assert(attempt >= object.offset + rounded(object.request) || attempt + rounded(request) <= object.offset);
        }
        nestedslotboxmalloc_free(head, attempt);
    }
    for (size_t index = 0; index < count; index++) {
        struct allocation object = state->allocations[index];
        if (object.request) nestedslotboxmalloc_free(head, object.offset);
    }
    if (span > budget) nestedslotboxmalloc_free(head, budget);
    assert(head->node_pool.used_blocks == 1);
    nestedslotboxmalloc_destroy(head);
    printf("%u,%zu,%zu,%zu,%zu,%d,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%d,%d\n",
           width, participants, count, rounds, rotate, request ? (int)epoch : -1, completed, failed,
           request, rounded(request), available, largest, occupied, peak, capacity, accepted, extra);
}

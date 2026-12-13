#define _GNU_SOURCE
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { body_size = 128 * 1024 * 1024, maximum_workers = 16, group_size = 16, live_count = 1024 };

static uint64_t nanoseconds(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) abort();
    return (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

static void *shared_memory(size_t size) {
    void *memory = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) abort();
    return memory;
}

static void send_bytes(int channel, const void *source, size_t length) {
    const uint8_t *bytes = source;
    while (length) {
        ssize_t written = write(channel, bytes, length);
        if (written <= 0) abort();
        bytes += written;
        length -= written;
    }
}

static void receive_bytes(int channel, void *destination, size_t length) {
    uint8_t *bytes = destination;
    while (length) {
        ssize_t received = read(channel, bytes, length);
        if (received <= 0) abort();
        bytes += received;
        length -= received;
    }
}

static void join_worker(void) {
    int status;
    if (wait(&status) < 0 || !WIFEXITED(status) || WEXITSTATUS(status)) abort();
}

static void report(unsigned round, const char *operation, unsigned processes, size_t bytes,
                   size_t objects, uint64_t elapsed) {
    printf("%u,%s,%u,%zu,%zu,%" PRIu64 ",%.6f\n", round, operation, processes,
           bytes, objects, elapsed, objects * 1000.0 / elapsed);
}

typedef void (*allocate_group)(void *, const size_t *, uint64_t *, size_t);
typedef void (*release_group)(void *, const uint64_t *, size_t);

static void allocate_single(void *head, const size_t *sizes, uint64_t *offsets, size_t count) {
    for (size_t index = 0; index < count; ++index) {
        offsets[index] = nestedslotboxmalloc_allocate(head, sizes[index]);
        if (offsets[index] == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    }
}

static void release_single(void *head, const uint64_t *offsets, size_t count) {
    for (size_t index = 0; index < count; ++index) nestedslotboxmalloc_free(head, offsets[index]);
}

static void run_worker(void *head, uint8_t *body, unsigned worker, size_t groups,
                       allocate_group allocate, release_group release,
                       uint64_t *offsets, int ready, int start, uint64_t *finish) {
    const size_t choices[] = {8, 23, 64, 128, 256, 504, 505, 512, 513, 600, 1024, 2048, 4096};
    size_t sizes[live_count], trace[8192];
    uint32_t seed = 123456789 + worker;
    for (size_t index = 0; index < 8192; ++index) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        trace[index] = choices[seed % (sizeof(choices) / sizeof(*choices))];
    }
    uint8_t markers[live_count / group_size];
    memset(markers, worker * group_size, sizeof(markers));
    memcpy(sizes, trace, sizeof(sizes));
    allocate(head, sizes, offsets, live_count);
    for (size_t index = 0; index < live_count; ++index) {
        uint8_t *object = body + offsets[index];
        object[0] = object[sizes[index] - 1] = (uint8_t)(markers[index / group_size] + index % group_size);
    }
    uint8_t signal = 1;
    for (size_t group = 0; group < groups + 8192 / group_size + live_count / group_size; ++group) {
        if (group == 8192 / group_size) {
            send_bytes(ready, &signal, 1);
            close(ready);
            receive_bytes(start, &signal, 1);
        }
        if (group == groups + 8192 / group_size) *finish = nanoseconds();
        size_t position = group * group_size % live_count;
        for (size_t index = position; index < position + group_size; ++index) {
            uint8_t *object = body + offsets[index];
            uint8_t marker = (uint8_t)(markers[index / group_size] + index % group_size);
            if (object[0] != marker || object[sizes[index] - 1] != marker) abort();
        }
        if (group >= groups + 8192 / group_size) continue;
        memcpy(sizes + position, trace + group * group_size % 8192, group_size * sizeof(size_t));
        release(head, offsets + position, group_size);
        allocate(head, sizes + position, offsets + position, group_size);
        uint8_t marker = ++markers[position / group_size];
        for (size_t index = 0; index < group_size; ++index) {
            uint8_t *object = body + offsets[position + index];
            object[0] = object[sizes[position + index] - 1] = (uint8_t)(marker + index);
        }
    }
}

void measure_contention(unsigned round, unsigned workers, const char *name, void *head, uint8_t *body,
                        allocate_group allocate, release_group release) {
    const size_t objects = 1048576;
    uint64_t *offsets = shared_memory(workers * live_count * sizeof(*offsets));
    uint64_t *finishes = shared_memory(workers * sizeof(*finishes));
    int ready[2], start[2];
    if (pipe(ready) || pipe(start)) abort();
    for (unsigned worker = 0; worker < workers; ++worker) {
        pid_t child = fork();
        if (child < 0) abort();
        if (!child) {
            close(ready[0]);
            close(start[1]);
            run_worker(head, body, worker, objects / workers / group_size, allocate, release,
                       offsets + worker * live_count, ready[1], start[0], finishes + worker);
            _exit(0);
        }
    }
    close(ready[1]);
    close(start[0]);
    uint8_t signals[maximum_workers];
    receive_bytes(ready[0], signals, workers);
    uint64_t begin = nanoseconds();
    send_bytes(start[1], signals, workers);
    uint64_t end = begin;
    for (unsigned worker = 0; worker < workers; ++worker) join_worker();
    for (unsigned worker = 0; worker < workers; ++worker)
        if (finishes[worker] > end) end = finishes[worker];
    report(round, name, workers, 0, objects, end - begin);
    close(ready[0]);
    close(start[1]);
    release(head, offsets, workers * live_count);
    munmap(offsets, workers * live_count * sizeof(*offsets));
    munmap(finishes, workers * sizeof(*finishes));
}

static void compare_nestedslotboxmalloc(unsigned round, unsigned workers, uint8_t *body) {
    size_t head_size = nestedslotboxmalloc_metadata_size(4 * 1024 * 1024);
    void *head = shared_memory(head_size);
    if (nestedslotboxmalloc_initialize(head, head_size, body_size, NESTEDSLOTBOXMALLOC_SEPARATE)) abort();
    measure_contention(round, workers, "nestedslotboxmalloc", head, body, allocate_single, release_single);
    nestedslotboxmalloc_destroy(head);
    munmap(head, head_size);
}

static void handoff(unsigned round, size_t size, bool shared) {
    const size_t objects = size == 64 ? 65536 : 67108864 / size;
    size_t head_size = nestedslotboxmalloc_metadata_size(4 * 1024 * 1024);
    void *head = shared_memory(head_size);
    uint8_t *body = shared_memory(body_size);
    int messages[2], replies[2];
    if (nestedslotboxmalloc_initialize(head, head_size, body_size, NESTEDSLOTBOXMALLOC_SEPARATE) || pipe(messages) || pipe(replies)) abort();
    pid_t child = fork();
    if (child < 0) abort();
    uint8_t signal = 1;
    if (!child) {
        close(messages[1]);
        close(replies[0]);
        uint8_t *expected = malloc(size);
        if (!expected) abort();
        send_bytes(replies[1], &signal, 1);
        for (size_t index = 0; index < objects; ++index) {
            uint64_t offset;
            uint8_t *object;
            if (shared) {
                receive_bytes(messages[0], &offset, sizeof(offset));
                object = body + offset;
            } else {
                object = malloc(size);
                if (!object) abort();
                receive_bytes(messages[0], object, size);
            }
            memset(expected, (uint8_t)index, size);
            if (memcmp(object, expected, size)) abort();
            if (shared) nestedslotboxmalloc_free(head, offset);
            else free(object);
            if ((index + 1) % 64 == 0) send_bytes(replies[1], &signal, 1);
        }
        free(expected);
        _exit(0);
    }
    close(messages[0]);
    close(replies[1]);
    receive_bytes(replies[0], &signal, 1);
    uint64_t begin = nanoseconds();
    for (size_t index = 0; index < objects; ++index) {
        if (shared) {
            uint64_t offset = nestedslotboxmalloc_allocate(head, size);
            if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
            memset(body + offset, (uint8_t)index, size);
            send_bytes(messages[1], &offset, sizeof(offset));
        } else {
            uint8_t *object = malloc(size);
            if (!object) abort();
            memset(object, (uint8_t)index, size);
            send_bytes(messages[1], object, size);
            free(object);
        }
        if ((index + 1) % 64 == 0) receive_bytes(replies[0], &signal, 1);
    }
    uint64_t elapsed = nanoseconds() - begin;
    join_worker();
    report(round, shared ? "offset" : "copy", 2, size, objects, elapsed);
    close(messages[1]);
    close(replies[0]);
    nestedslotboxmalloc_destroy(head);
    munmap(head, head_size);
    munmap(body, body_size);
}

#ifdef COMPARE_BOOST_INTERPROCESS
void compare_boost(unsigned round, unsigned workers, uint8_t *body, size_t size, int sequential);
enum { allocator_count = 3 };
#else
enum { allocator_count = 1 };
#endif

int main(void) {
    puts("round,operation,processes,object_bytes,objects,elapsed_nanoseconds,million_objects_per_second");
    for (unsigned round = 1; round <= 7; ++round) {
        for (unsigned workers = 1; workers <= maximum_workers; workers *= 2) {
            for (unsigned index = 0; index < allocator_count; ++index) {
                unsigned allocator = (round - 1 + index) % allocator_count;
                uint8_t *body = shared_memory(body_size);
                if (allocator == 0) compare_nestedslotboxmalloc(round, workers, body);
#ifdef COMPARE_BOOST_INTERPROCESS
                else compare_boost(round, workers, body, body_size, allocator == 2);
#endif
                munmap(body, body_size);
            }
        }
        const size_t sizes[] = {64, 4096, 65536};
        for (unsigned index = 0; index < 3; ++index) {
            handoff(round, sizes[index], round % 2 == 0);
            handoff(round, sizes[index], round % 2 != 0);
        }
    }
    return 0;
}

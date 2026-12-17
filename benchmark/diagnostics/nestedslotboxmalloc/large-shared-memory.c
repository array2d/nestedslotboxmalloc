#define _GNU_SOURCE
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
#include <err.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BODY_BYTES (UINT64_C(8) << 30)
enum { object_bytes = 32768, object_count = BODY_BYTES / object_bytes, passes = 4, maximum_processes = 16 };

static void *head;
static uint64_t *body;
static uint64_t *offsets;
static const char *implementation;
static unsigned round_number;
static size_t head_bytes;

static uint64_t nanoseconds(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) err(1, "clock_gettime");
    return (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

static void *shared_memory(size_t size) {
    void *memory = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) err(1, "mmap");
    return memory;
}

static void report(const char *phase, unsigned processes, uint64_t operations, uint64_t elapsed) {
    printf("%s,%u,%" PRIu64 ",%zu,%u,%u,%s,%u,%" PRIu64 ",%" PRIu64 "\n",
           implementation, round_number, BODY_BYTES, head_bytes, object_bytes, object_count,
           phase, processes, operations, elapsed);
}

static void check_full(void) {
    unsigned char seen[object_count] = {0};
    for (unsigned index = 0; index < object_count; ++index) {
        uint64_t offset = offsets[index];
        if (offset >= BODY_BYTES || offset % object_bytes || seen[offset / object_bytes]++ ||
            nestedslotboxmalloc_allocated_size(head, offset) != object_bytes)
            errx(1, "invalid object %u at byte %" PRIu64, index, offset);
    }
    for (uint64_t index = 0; index < object_count; ++index) offsets[index] = index * object_bytes;
    if (nestedslotboxmalloc_allocate(head, 8) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) errx(1, "allocation beyond capacity");
}

static void check_residency(void) {
    size_t page_count = BODY_BYTES / sysconf(_SC_PAGESIZE);
    unsigned char *pages = malloc(page_count);
    if (!pages) err(1, "malloc");
    if (mincore(body, BODY_BYTES, (void *)pages)) err(1, "mincore");
    for (size_t index = 0; index < page_count; ++index)
        if (!(pages[index] & 1)) errx(1, "page %zu absent after write", index);
    free(pages);
}

static void wait_for_child(void) {
    int status;
    pid_t child = wait(&status);
    if (child < 0) err(1, "wait");
    if (!WIFEXITED(status) || WEXITSTATUS(status)) errx(1, "child %ld wait status %#x", (long)child, status);
}

static void replace_objects(unsigned first, unsigned limit, unsigned stride) {
    for (unsigned index = first; index < limit; index += stride) {
        nestedslotboxmalloc_free(head, offsets[index]);
        offsets[index] = nestedslotboxmalloc_allocate(head, object_bytes);
        if (offsets[index] == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) errx(1, "replacement %u failed", index);
    }
}

static void measure_replacement(unsigned processes, unsigned stride, uint64_t *finished) {
    int ready[2], start[2];
    if (pipe(ready) || pipe(start)) err(1, "pipe");
    unsigned count = object_count / processes;
    for (unsigned worker = 0; worker < processes; ++worker) {
        pid_t child = fork();
        if (child < 0) err(1, "fork worker");
        if (!child) {
            close(start[1]);
            close(ready[0]);
            unsigned first = stride == 1 ? worker * count : worker;
            unsigned limit = first + count * stride;
            replace_objects(first, limit, stride);
            char signal;
            if (write(ready[1], "!", 1) != 1) err(1, "signal ready");
            close(ready[1]);
            if (read(start[0], &signal, 1) != 0) err(1, "wait for start");
            for (unsigned pass = 0; pass < passes; ++pass) replace_objects(first, limit, stride);
            finished[worker] = nanoseconds();
            _exit(0);
        }
    }
    close(ready[1]);
    close(start[0]);
    for (unsigned worker = 0; worker < processes; ++worker) {
        char signal;
        if (read(ready[0], &signal, 1) != 1) errx(1, "missing ready signal");
    }
    close(ready[0]);
    uint64_t begin = nanoseconds();
    close(start[1]);
    for (unsigned worker = 0; worker < processes; ++worker) wait_for_child();
    uint64_t end = 0;
    for (unsigned worker = 0; worker < processes; ++worker)
        if (finished[worker] > end) end = finished[worker];
    check_full();
    report(stride == 1 ? "range" : "interleaved", processes, passes * object_count, end - begin);
}

static uint64_t pattern(uint64_t word) {
    return (word + round_number) * UINT64_C(0x9e3779b97f4a7c15);
}

static void verify_body(const char *phase) {
    const volatile uint64_t *words = body;
    uint64_t begin = nanoseconds();
    for (uint64_t word = 0; word < BODY_BYTES / sizeof(*words); ++word) {
        uint64_t observed = words[word];
        if (observed != pattern(word))
            errx(1, "%s round %u %s byte %" PRIu64 " expected %#" PRIx64 " found %#" PRIx64 " reread %#" PRIx64,
                 implementation, round_number, phase, word * sizeof(*words), pattern(word), observed, words[word]);
    }
    report(phase, 1, BODY_BYTES, nanoseconds() - begin);
}

static int theoretical_head_only(unsigned depth) {
    unsigned bits = NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX;
    if (!depth || depth > 60 / bits) return 2;
    uint64_t capacity = UINT64_C(8) << (depth * bits);
    uint64_t prefix[60 / NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX];
    head_bytes = nestedslotboxmalloc_metadata_size(4u << 20);
    head = shared_memory(head_bytes);
    if (nestedslotboxmalloc_initialize(head, head_bytes, capacity, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING))
        errx(1, "theoretical initialization failed");
    uint64_t span = capacity, last = 0;
    for (unsigned level = 0; level < depth; ++level) {
        uint64_t width = span / NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
        last = nestedslotboxmalloc_allocate(head, width);
        prefix[level] = nestedslotboxmalloc_allocate(head, span - width);
        if (last != capacity - width || prefix[level] != capacity - span ||
            nestedslotboxmalloc_allocated_size(head, last) != width ||
            nestedslotboxmalloc_allocated_size(head, prefix[level]) != span - width)
            errx(1, "invalid interval at level %u", level);
        if (width > 8) nestedslotboxmalloc_free(head, last);
        span = width;
    }
    if (nestedslotboxmalloc_allocate(head, 8) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE)
        errx(1, "allocation beyond logical end");
    pid_t releaser = fork();
    if (releaser < 0) err(1, "fork releaser");
    if (!releaser) {
        nestedslotboxmalloc_free(head, last);
        _exit(0);
    }
    wait_for_child();
    uint64_t *elapsed = shared_memory(sizeof(*elapsed));
    pid_t successor = fork();
    if (successor < 0) err(1, "fork successor");
    if (!successor) {
        if (nestedslotboxmalloc_allocate(head, 8) != last) errx(1, "offset handoff failed");
        uint64_t begin = nanoseconds();
        for (unsigned step = 0; step < 32768; ++step) {
            nestedslotboxmalloc_free(head, last);
            if (nestedslotboxmalloc_allocate(head, 8) != last) errx(1, "lost final slot");
        }
        *elapsed = nanoseconds() - begin;
        nestedslotboxmalloc_free(head, last);
        for (unsigned level = depth; level > 0; --level)
            nestedslotboxmalloc_free(head, prefix[level - 1]);
        _exit(0);
    }
    wait_for_child();
    uint64_t width = capacity / NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    if (nestedslotboxmalloc_allocate(head, capacity - width) != width ||
        nestedslotboxmalloc_allocate(head, width) != 0) errx(1, "incomplete reclamation");
    nestedslotboxmalloc_free(head, 0);
    nestedslotboxmalloc_free(head, width);
    nestedslotboxmalloc_destroy(head);
    printf("%" PRIu64 ",%zu,%" PRIu64 ",%" PRIu64 "\n", capacity, head_bytes, last, *elapsed);
    return 0;
}

static int dense_head_only(unsigned depth, size_t pool) {
    unsigned bits = NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX;
    if (!depth || depth > 60 / bits) return 2;
    uint64_t capacity = UINT64_C(8) << (depth * bits);
    size_t count = capacity / 8;
    unsigned char *seen = shared_memory(count / 8);
    head_bytes = nestedslotboxmalloc_metadata_size(pool);
    head = shared_memory(head_bytes);
    size_t short_count = 0;
    if (!nestedslotboxmalloc_initialize(head, head_bytes - 8, capacity, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) {
        while (nestedslotboxmalloc_allocate(head, 8) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE)
            if (++short_count >= count) errx(1, "smaller pool already sufficient");
        nestedslotboxmalloc_destroy(head);
    }
    if (nestedslotboxmalloc_initialize(head, head_bytes, capacity, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING))
        errx(1, "dense initialization failed");
    for (size_t index = 0; index < count; ++index) {
        uint64_t offset = nestedslotboxmalloc_allocate(head, 8);
        if (offset >= capacity || offset % 8) errx(1, "dense allocation failed at %zu", index);
        unsigned bit = 1u << (offset / 8 % 8);
        if (seen[offset / 64] & bit) errx(1, "duplicate offset");
        seen[offset / 64] |= bit;
    }
    if (nestedslotboxmalloc_allocate(head, 8) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE)
        errx(1, "allocation beyond dense capacity");
    for (size_t offset = 0; offset < capacity; offset += 8)
        nestedslotboxmalloc_free(head, offset);
    nestedslotboxmalloc_destroy(head);
    printf("%zu,%zu,%zu\n", head_bytes, count, short_count);
    return 0;
}

static void tensor_shape_head_only(unsigned stride, int change) {
    enum { pairs = 24, tensors = pairs * 2, token_bytes = 4096 * 2, original = 16384 * token_bytes };
    uint64_t span = 8, positions[tensors], sizes[tensors], charges[tensors];
    while (span < BODY_BYTES) span *= NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    head_bytes = nestedslotboxmalloc_metadata_size(4u << 20);
    head = shared_memory(head_bytes);
    if (nestedslotboxmalloc_initialize(head, head_bytes, span, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING))
        errx(1, "tensor shape initialization failed");
    if (span > BODY_BYTES && nestedslotboxmalloc_allocate(head, span - BODY_BYTES) != BODY_BYTES)
        errx(1, "invalid tensor tail");
    for (unsigned index = 0; index < tensors; ++index) {
        sizes[index] = original;
        positions[index] = nestedslotboxmalloc_allocate(head, original);
        if (positions[index] == UINT64_MAX) errx(1, "initial tensor fill failed");
    }
    unsigned completed = 0;
    uint64_t rejected = 0, previous_charge = 0;
    for (;;) {
        uint64_t requested = 0, charged = 0;
        for (unsigned index = 0; index < tensors; ++index) {
            uint64_t start = positions[index];
            charges[index] = nestedslotboxmalloc_allocated_size(head, start);
            if (charges[index] < sizes[index] || charges[index] > BODY_BYTES || start > BODY_BYTES - charges[index])
                errx(1, "invalid tensor extent");
            for (unsigned other = 0; other < index; ++other)
                if (positions[other] < start + charges[index] && start < positions[other] + charges[other])
                    errx(1, "overlapping tensors");
            requested += sizes[index];
            charged += charges[index];
        }
        if (requested != (uint64_t)tensors * original) errx(1, "tensor demand changed");
        previous_charge = charged;
        if (completed == pairs) break;
        unsigned first = stride == 1 ? 2 * completed : completed;
        for (unsigned index = first; index <= first + stride; index += stride) {
            nestedslotboxmalloc_free(head, positions[index]);
            positions[index] = UINT64_MAX;
        }
        for (unsigned index = first; index <= first + stride; index += stride) {
            sizes[index] = original + (index == first ? change : -change) * token_bytes;
            positions[index] = nestedslotboxmalloc_allocate(head, sizes[index]);
            if (positions[index] == UINT64_MAX) {
                rejected = sizes[index];
                break;
            }
        }
        if (rejected) break;
        ++completed;
    }
    for (unsigned index = 0; index < tensors; ++index)
        if (positions[index] != UINT64_MAX) nestedslotboxmalloc_free(head, positions[index]);
    if (span > BODY_BYTES) nestedslotboxmalloc_free(head, BODY_BYTES);
    nestedslotboxmalloc_destroy(head);
    if (munmap(head, head_bytes)) err(1, "munmap");
    printf("%u,%u,%d,%u,%" PRIu64 ",%" PRIu64 "\n", NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE,
           stride, change, completed, previous_charge, rejected);
}

static uint64_t place_buffer(size_t requested, size_t expected) {
    uint64_t offset = nestedslotboxmalloc_allocate(head, requested);
    if (offset > (128u << 20) - expected || nestedslotboxmalloc_allocated_size(head, offset) != expected)
        errx(1, "invalid placement for %zu bytes", requested);
    return offset;
}

static void companion_capacity(unsigned companions) {
    enum { width = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, capacity = 128u << 20 };
    const uint64_t span = width == 64 ? capacity : UINT64_C(2) << 30;
    const unsigned count = width == 64 ? (capacity / 512 - companions) / 2 : 119776;
    uint64_t temporary[706];
    head_bytes = nestedslotboxmalloc_metadata_size(4u << 20);
    head = shared_memory(head_bytes);
    offsets = shared_memory((count + companions) * sizeof(*offsets));
    if (nestedslotboxmalloc_initialize(head, head_bytes, span, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING))
        errx(1, "capacity initialization failed");
    if (span > capacity && nestedslotboxmalloc_allocate(head, span - capacity) != capacity)
        errx(1, "invalid capacity tail");
    unsigned placed = 0;
    if (width == 128) {
        for (; placed < 318 * 128; ++placed) offsets[placed] = place_buffer(600, 600);
        for (unsigned parent = 0; parent < 706; ++parent) {
            for (unsigned leaf = 0; leaf < 112; ++leaf) offsets[placed++] = place_buffer(600, 600);
            temporary[parent] = place_buffer(16 * 1024, 16 * 1024);
        }
        for (unsigned parent = 0; parent < 706; ++parent) nestedslotboxmalloc_free(head, temporary[parent]);
    } else {
        for (; placed < count; ++placed) offsets[placed] = place_buffer(600, 1024);
    }
    if (placed != count) errx(1, "incorrect number of large objects");
    for (unsigned index = 0; index < companions; ++index) offsets[placed++] = place_buffer(424, 424);
    if (nestedslotboxmalloc_allocate(head, 600) != UINT64_MAX) errx(1, "exceeded packing bound");
    unsigned char *used = shared_memory(capacity / 8);
    for (unsigned index = 0; index < placed; ++index) {
        uint64_t start = offsets[index];
        size_t length = nestedslotboxmalloc_allocated_size(head, start);
        if (start > capacity || length > capacity - start || !length || (start | length) % 8)
            errx(1, "invalid interval");
        for (uint64_t unit = start / 8; unit < (start + length) / 8; ++unit)
            if (used[unit]++) errx(1, "overlapping intervals");
    }
    while (placed) nestedslotboxmalloc_free(head, offsets[--placed]);
    if (span > capacity) nestedslotboxmalloc_free(head, capacity);
    nestedslotboxmalloc_destroy(head);
    if (munmap(used, capacity / 8) || munmap(offsets, (count + companions) * sizeof(*offsets)) ||
        munmap(head, head_bytes)) err(1, "munmap");
    printf("%u,%u,%u\n", width, companions, count);
}

int main(int argument_count, char **arguments) {
    if (argument_count == 2 && !strcmp(arguments[1], "companion-capacity")) {
        if (NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE != 64 && NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE != 128) return 2;
        const unsigned samples[] = {0, 16384, 22590, 22591, 22592, 22593, 32768, 65536, 87381};
        for (unsigned index = 0; index < sizeof(samples) / sizeof(*samples); ++index) companion_capacity(samples[index]);
        return 0;
    }
    if (argument_count == 2 && !strcmp(arguments[1], "tensor-shape-head-only")) {
        for (unsigned stride = 1; stride <= 24; stride *= 24)
            for (int change = -1; change <= 1; ++change) tensor_shape_head_only(stride, change);
        return 0;
    }
    if (argument_count == 4 && !strcmp(arguments[1], "dense-head-only"))
        return dense_head_only((unsigned)strtoul(arguments[2], NULL, 10), strtoull(arguments[3], NULL, 10));
    if (argument_count != 3) return 2;
    if (!strcmp(arguments[1], "theoretical-head-only"))
        return theoretical_head_only((unsigned)strtoul(arguments[2], NULL, 10));
    implementation = arguments[1];
    round_number = (unsigned)strtoul(arguments[2], NULL, 10);
    setvbuf(stdout, NULL, _IOLBF, 0);
    head_bytes = nestedslotboxmalloc_metadata_size(4u << 20);
    head = shared_memory(head_bytes);
    body = shared_memory(BODY_BYTES);
    offsets = shared_memory(object_count * sizeof(*offsets));
    uint64_t *finished = shared_memory(maximum_processes * sizeof(*finished));
    if (nestedslotboxmalloc_initialize(head, head_bytes, BODY_BYTES, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING))
        errx(1, "initialization failed");

    uint64_t begin = nanoseconds();
    for (unsigned index = 0; index < object_count; ++index)
        offsets[index] = nestedslotboxmalloc_allocate(head, object_bytes);
    report("allocate", 1, object_count, nanoseconds() - begin);
    check_full();

    begin = nanoseconds();
    for (uint64_t word = 0; word < BODY_BYTES / sizeof(*body); ++word) body[word] = pattern(word);
    report("write", 1, BODY_BYTES, nanoseconds() - begin);
    if (mprotect(body, BODY_BYTES, PROT_READ)) err(1, "protect Body");
    check_residency();
    verify_body("precheck");
    for (unsigned processes = 1; processes <= maximum_processes; processes *= 2) {
        measure_replacement(processes, 1, finished);
        if (processes > 1) measure_replacement(processes, processes, finished);
    }

    pid_t reader = fork();
    if (reader < 0) err(1, "fork reader");
    if (!reader) {
        verify_body("verify");
        begin = nanoseconds();
        for (unsigned index = 0; index < object_count; ++index)
            nestedslotboxmalloc_free(head, offsets[index]);
        report("release", 1, object_count, nanoseconds() - begin);
        _exit(0);
    }
    wait_for_child();
    uint64_t root_slot = BODY_BYTES / NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    uint64_t large = nestedslotboxmalloc_allocate(head, BODY_BYTES - root_slot);
    uint64_t small = nestedslotboxmalloc_allocate(head, root_slot);
    if (!((large == 0 && small == BODY_BYTES - root_slot) || (large == root_slot && small == 0)))
        errx(1, "root offsets %" PRIu64 " and %" PRIu64, large, small);
    if (nestedslotboxmalloc_allocated_size(head, large) != BODY_BYTES - root_slot ||
        nestedslotboxmalloc_allocated_size(head, small) != root_slot) errx(1, "incorrect root object sizes");
    nestedslotboxmalloc_free(head, large);
    nestedslotboxmalloc_free(head, small);
    nestedslotboxmalloc_destroy(head);
    return 0;
}

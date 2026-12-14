#define _GNU_SOURCE
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
#include <err.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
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

int main(int argument_count, char **arguments) {
    if (argument_count != 3) return 2;
    implementation = arguments[1];
    round_number = (unsigned)strtoul(arguments[2], NULL, 10);
    setvbuf(stdout, NULL, _IOLBF, 0);
    head_bytes = nestedslotboxmalloc_metadata_size(4u << 20);
    head = shared_memory(head_bytes);
    body = shared_memory(BODY_BYTES);
    offsets = shared_memory(object_count * sizeof(*offsets));
    uint64_t *finished = shared_memory(maximum_processes * sizeof(*finished));
    if (nestedslotboxmalloc_initialize(head, head_bytes, BODY_BYTES, NESTEDSLOTBOXMALLOC_SEPARATE))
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

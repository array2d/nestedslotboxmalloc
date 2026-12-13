#define _GNU_SOURCE
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
#include <dlfcn.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif

enum { maximum_workers = 8, trace_length = 8192, body_size = 128 * 1024 * 1024 };

typedef struct {
    const char *name;
    size_t workers, live_count, iterations;
    const size_t *sizes;
    size_t size_count;
} workload;

typedef struct {
    volatile uint8_t *pointer;
    size_t size;
    uint8_t marker;
} object;

typedef struct {
    size_t position, size;
} request;

typedef struct {
    const workload *scenario;
    uint32_t seed;
    uint64_t finished, requested_bytes, usable_bytes;
} worker;

static void *head;
static uint8_t *body;
typedef struct {
    atomic_int started;
    atomic_size_t ready, finished;
    worker workers[maximum_workers];
} shared_run;

static shared_run *run;

static void *shared_memory(size_t size) {
    void *address = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_SHARED, -1, 0);
    if (address == MAP_FAILED) abort();
    return address;
}

static uint64_t nanoseconds(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) abort();
    return (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

static uint32_t random_number(uint32_t *state) {
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state;
}

static void acquire(object *entry, size_t size, uint8_t marker) {
    if (head) {
        uint64_t offset = nestedslotboxmalloc_allocate(head, size);
        if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE || offset > body_size - size) abort();
        entry->pointer = nestedslotboxmalloc_data_pointer(body, offset);
    } else {
        entry->pointer = malloc(size);
        if (!entry->pointer) abort();
    }
    entry->size = size;
    entry->marker = marker;
    entry->pointer[0] = marker;
    entry->pointer[size - 1] = marker;
}

static void release(object *entry) {
    if (entry->pointer[0] != entry->marker || entry->pointer[entry->size - 1] != entry->marker) abort();
    if (head) nestedslotboxmalloc_free(head, entry->pointer - body);
    else free((void *)entry->pointer);
}

static void replace(object *live, const request *trace, size_t count) {
    for (size_t index = 0; index < count; ++index) {
        request next = trace[index % trace_length];
        object *entry = &live[next.position];
        release(entry);
        acquire(entry, next.size, (uint8_t)index);
    }
}

static void *run_worker(void *argument) {
    worker *current = argument;
    const workload *scenario = current->scenario;
    object *live = calloc(scenario->live_count, sizeof(*live));
    request *trace = malloc(trace_length * sizeof(*trace));
    if (!live || !trace) abort();
    for (size_t index = 0; index < trace_length; ++index) {
        trace[index].position = random_number(&current->seed) % scenario->live_count;
        trace[index].size = scenario->sizes[random_number(&current->seed) % scenario->size_count];
    }
    for (size_t index = 0; index < scenario->live_count; ++index)
        acquire(&live[index], scenario->sizes[index % scenario->size_count], (uint8_t)index);
    replace(live, trace, trace_length);
    ++run->ready;
    while (!run->started) {}
    replace(live, trace, scenario->iterations);
    current->finished = nanoseconds();
    ++run->finished;
    while (run->finished != scenario->workers) nanosleep(&(struct timespec){.tv_nsec = 100000}, NULL);
    for (size_t index = 0; index < scenario->live_count; ++index) {
        object *entry = &live[index];
        size_t capacity;
        if (head) capacity = nestedslotboxmalloc_allocated_size(head, entry->pointer - body);
#ifdef __APPLE__
        else capacity = malloc_size((void *)entry->pointer);
#else
        else capacity = malloc_usable_size((void *)entry->pointer);
#endif
        if (capacity < entry->size) abort();
        current->requested_bytes += entry->size;
        current->usable_bytes += capacity;
        release(entry);
    }
    free(trace);
    free(live);
    return NULL;
}

static const char *provider(const char *symbol) {
    Dl_info information;
    if (!dladdr(dlsym(RTLD_DEFAULT, symbol), &information)) abort();
    const char *last_slash = strrchr(information.dli_fname, '/');
    return last_slash ? last_slash + 1 : information.dli_fname;
}

static void measure(const workload *scenario, const char *allocator, unsigned round, int processes) {
    size_t head_size = nestedslotboxmalloc_metadata_size(4 * 1024 * 1024);
    if (!strcmp(allocator, "nestedslotboxmalloc")) {
        head = shared_memory(head_size);
        body = shared_memory(body_size);
        if (nestedslotboxmalloc_initialize(head, head_size, body_size, NESTEDSLOTBOXMALLOC_SEPARATE)) abort();
    }
    pthread_t threads[maximum_workers];
    pid_t children[maximum_workers];
    run = shared_memory(sizeof(*run));
    worker *workers = run->workers;
    for (size_t index = 0; index < scenario->workers; ++index) {
        workers[index].scenario = scenario;
        workers[index].seed = 123456789u + index;
        if (processes) {
            children[index] = fork();
            if (children[index] < 0) abort();
            if (!children[index]) {
                run_worker(&workers[index]);
                _exit(0);
            }
        } else if (pthread_create(&threads[index], NULL, run_worker, &workers[index])) abort();
    }
    while (run->ready != scenario->workers) {}
    uint64_t start = nanoseconds();
    run->started = 1;
    uint64_t end = start, requested = 0, usable = 0;
    for (size_t index = 0; index < scenario->workers; ++index) {
        if (processes) {
            int status;
            if (waitpid(children[index], &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status)) abort();
        } else if (pthread_join(threads[index], NULL)) abort();
        if (workers[index].finished > end) end = workers[index].finished;
        requested += workers[index].requested_bytes;
        usable += workers[index].usable_bytes;
    }
    size_t pairs = scenario->iterations * scenario->workers;
    printf("%u,%s,%s,%s,%s,%zu,%zu,%zu,%" PRIu64 ",%.6f,%" PRIu64 ",%" PRIu64 "\n",
           round, allocator, provider(head ? "nestedslotboxmalloc_allocate" : "malloc"),
           scenario->name, processes ? "process" : "thread", scenario->workers, scenario->live_count, pairs, end - start,
           pairs * 1000.0 / (end - start), requested, usable);
    munmap(run, sizeof(*run));
    if (head) {
        nestedslotboxmalloc_destroy(head);
        munmap(head, head_size);
        munmap(body, body_size);
    }
    head = NULL;
    body = NULL;
}

int main(int count, char **arguments) {
    if (count == 1) {
        puts("round,allocator,provider,workload,worker_type,workers,live_per_worker,pairs,elapsed_nanoseconds,million_pairs_per_second,requested_bytes,usable_bytes");
        return 0;
    }
    if (count != 3) return EXIT_FAILURE;
    const char *allocator = arguments[1];
    if (strcmp(allocator, "nestedslotboxmalloc") &&
        (strcmp(allocator, provider("malloc")) || strcmp(allocator, provider("free")))) {
        fprintf(stderr, "Expected %s, found malloc in %s and free in %s\n", allocator, provider("malloc"), provider("free"));
        return EXIT_FAILURE;
    }
#ifdef __linux__
    if (strcmp(allocator, "nestedslotboxmalloc") && strcmp(allocator, provider("malloc_usable_size")))
        return EXIT_FAILURE;
#endif
    unsigned round = (unsigned)strtoul(arguments[2], NULL, 10);
    const size_t fixed[] = {64};
    const size_t mixed[] = {8, 23, 64, 128, 256, 504, 505, 512, 513, 600, 1024, 2048, 4096};
    const size_t large[] = {32768, 65536, 131072, 262144, 524288, 1048576};
    const size_t mixed_count = sizeof(mixed) / sizeof(*mixed);
    const workload scenarios[] = {
        {"reuse", 1, 1, 1048576, fixed, 1},
        {"scattered", 1, 1024, 1048576, fixed, 1},
        {"mixed", 1, 1024, 524288, mixed, mixed_count},
        {"large", 1, 32, 131072, large, sizeof(large) / sizeof(*large)},
        {"mixed", 4, 1024, 262144, mixed, mixed_count},
        {"mixed", 8, 1024, 262144, mixed, mixed_count}
    };
    for (size_t index = 0; index < sizeof(scenarios) / sizeof(*scenarios); ++index) {
        const workload *scenario = &scenarios[index];
        if (!strcmp(allocator, "nestedslotboxmalloc") && scenario->workers > 1)
            measure(scenario, allocator, round, 1);
        measure(scenario, allocator, round, 0);
    }
    return EXIT_SUCCESS;
}

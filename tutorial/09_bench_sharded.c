#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <slotsboxmalloc/slotsboxmalloc.h>

#define OPS_PER_THREAD 50000
#define META_SIZE (256 * 1024)
#define DATA_SIZE (2ULL * 1024 * 1024)
static const size_t kSizes[] = {8, 64, 512, 4096};

static _Atomic long total_ops = 0;

void* bench_thread(void *arg) {
    void *metadata = arg;
    long ops = 0;
    for (int i = 0; i < OPS_PER_THREAD; i++) {
        size_t sz = kSizes[i & 3];
        uint64_t off = slotsboxmalloc_allocate(metadata, sz);
        if (off == SLOTSBOXMALLOC_ALLOCATION_FAILURE) continue;
        slotsboxmalloc_free(metadata, off);
        ops++;
    }
    total_ops += ops;
    return NULL;
}

int main(int argc, char **argv) {
    int n_threads = 8;
    if (argc > 1) n_threads = atoi(argv[1]);
    if (n_threads < 1) n_threads = 1;

    uint8_t *instances = calloc(n_threads, META_SIZE);
    if (!instances) return EXIT_FAILURE;
    for (int i = 0; i < n_threads; i++) {
        if (slotsboxmalloc_initialize(instances + (size_t)i * META_SIZE, META_SIZE, DATA_SIZE))
            return EXIT_FAILURE;
    }

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    pthread_t *threads = malloc(n_threads * sizeof(pthread_t));
    for (int i = 0; i < n_threads; i++)
        if (pthread_create(&threads[i], NULL, bench_thread, instances + (size_t)i * META_SIZE)) return EXIT_FAILURE;
    for (int i = 0; i < n_threads; i++)
        pthread_join(threads[i], NULL);

    clock_gettime(CLOCK_MONOTONIC, &t1);
    double elapsed = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;

    double per_thread = total_ops / elapsed / n_threads;
    printf("threads=%d  ops=%ld  time=%.3fs  total_throughput=%.0f ops/s  per_thread=%.0f ops/s\n",
           n_threads, (long)total_ops, elapsed, total_ops / elapsed, per_thread);

    free(instances);
    free(threads);
    return total_ops == (long)n_threads * OPS_PER_THREAD ? EXIT_SUCCESS : EXIT_FAILURE;
}

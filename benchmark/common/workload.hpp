#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

constexpr size_t arena_bytes = size_t{8} << 30;
constexpr unsigned objects = 32768;

static unsigned char *shared(size_t bytes) {
    void *memory = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) std::abort();
    return static_cast<unsigned char *>(memory);
}

#include <allocator.hpp>

struct Barrier {
    pthread_barrier_t barrier;

    void initialize(unsigned count, pthread_barrierattr_t *attributes) {
        if (pthread_barrier_init(&barrier, attributes, count)) std::abort();
    }

    void wait() {
        int result = pthread_barrier_wait(&barrier);
        if (result && result != PTHREAD_BARRIER_SERIAL_THREAD) std::abort();
    }

    ~Barrier() { if (pthread_barrier_destroy(&barrier)) std::abort(); }
};

struct Participants {
    Barrier attached, finished, stages[3];
    uint64_t offsets[objects];

    Participants(unsigned groups, unsigned workers) {
        pthread_barrierattr_t attributes;
        if (pthread_barrierattr_init(&attributes) ||
            pthread_barrierattr_setpshared(&attributes, PTHREAD_PROCESS_SHARED)) std::abort();
        attached.initialize(2, &attributes);
        finished.initialize(groups * workers + 1, &attributes);
        for (auto &stage : stages) stage.initialize(workers + 1, &attributes);
        if (pthread_barrierattr_destroy(&attributes)) std::abort();
    }
};

inline void fill_object(void *data, unsigned index, unsigned length) {
    std::memset(data, index, length);
    std::memcpy(data, &index, sizeof(index));
}

inline void verify_object(void *data, unsigned index, unsigned length) {
    unsigned char expected[4096];
    fill_object(expected, index, length);
    if (std::memcmp(expected, data, length)) {
        std::fprintf(stderr, "Object %u (%u bytes) failed verification in process %ld\n", index, length, long(getpid()));
        std::abort();
    }
}

template<class Operation, class Controller>
void run(unsigned groups, unsigned workers, Operation operation, Controller control) {
    Allocator pool;
    auto *participants = new (shared(sizeof(Participants))) Participants(groups, workers);
    std::vector<std::thread> threads;
    unsigned count = groups * workers;
    auto participate = [&](unsigned worker) {
        unsigned group = worker / workers, rank = worker % workers;
        unsigned processor = (rank + group) % 16;
        cpu_set_t affinity;
        CPU_ZERO(&affinity);
        CPU_SET(processor, &affinity);
        if (sched_setaffinity(0, sizeof(affinity), &affinity)) std::abort();
        pool.attach(worker, count, processor);
        participants->attached.wait();
        operation(pool, *participants, group, rank);
        participants->finished.wait();
    };
    for (unsigned worker = 0; worker < count; ++worker) {
        if constexpr (USE_THREADS) {
            threads.emplace_back(participate, worker);
        } else {
            pid_t child = fork();
            if (child < 0) std::abort();
            if (!child) {
                participate(worker);
                _exit(0);
            }
        }
        participants->attached.wait();
    }
    control(*participants);
    participants->finished.wait();
    if constexpr (USE_THREADS) {
        for (auto &thread : threads) thread.join();
    } else {
        for (unsigned worker = 0; worker < count; ++worker) {
            int status;
            if (wait(&status) < 0 || status) std::abort();
        }
    }
    participants->~Participants();
}

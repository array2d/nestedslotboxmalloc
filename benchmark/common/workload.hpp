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

inline size_t arena_bytes = size_t{8} << 30;
constexpr unsigned objects = 32768;

#include "shared-memory.hpp"

[[maybe_unused]] static std::string shared_memory_name() {
    return "slotbox-" + std::to_string(getpid()) + "-" +
           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}

#include <allocator.hpp>

#ifdef __APPLE__
#include <atomic>
struct Barrier {
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    std::atomic<unsigned> arrivals{0}, generation{0};
    unsigned count;

    void initialize(unsigned participants) { count = participants; }

    void wait() {
        unsigned current = generation.load();
        if (arrivals.fetch_add(1) + 1 == count) {
            arrivals.store(0);
            generation.fetch_add(1);
        } else {
            while (generation.load() == current) std::this_thread::yield();
        }
    }
};
#else
struct Barrier {
    pthread_barrier_t barrier;

    void initialize(unsigned count) {
        pthread_barrierattr_t attributes;
        if (pthread_barrierattr_init(&attributes) ||
            pthread_barrierattr_setpshared(&attributes, PTHREAD_PROCESS_SHARED) ||
            pthread_barrier_init(&barrier, &attributes, count) ||
            pthread_barrierattr_destroy(&attributes)) std::abort();
    }

    void wait() {
        int result = pthread_barrier_wait(&barrier);
        if (result && result != PTHREAD_BARRIER_SERIAL_THREAD) std::abort();
    }

    ~Barrier() { if (pthread_barrier_destroy(&barrier)) std::abort(); }
};

#endif

struct Participants {
    Barrier attached, finished, stages[3];
    uint64_t offsets[objects];

    Participants(unsigned groups, unsigned workers) {
        attached.initialize(2);
        finished.initialize(groups * workers + 1);
        for (auto &stage : stages) stage.initialize(workers + 1);
    }
};

inline void fill_object(void *data, unsigned index, unsigned length) {
    std::memset(data, index, length);
    std::memcpy(data, &index, sizeof(index));
}

inline void verify_object(void *data, unsigned index, unsigned length) {
    unsigned char expected[4096];
    auto *bytes = static_cast<unsigned char *>(data);
    if (std::memcmp(bytes, &index, sizeof(index))) std::abort();
    std::memset(expected, index, std::min<size_t>(length, sizeof(expected)));
    for (size_t offset = sizeof(index); offset < length; offset += sizeof(expected))
        if (std::memcmp(expected, bytes + offset, std::min(sizeof(expected), length - offset))) std::abort();
}

template<class Operation, class Controller>
void run(unsigned groups, unsigned workers, Operation operation, Controller control) {
    Allocator pool;
    auto *participants = new (control_memory(sizeof(Participants))) Participants(groups, workers);
    std::vector<std::thread> threads;
    unsigned count = groups * workers;
#ifndef __APPLE__
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof(allowed), &allowed)) std::abort();
    std::vector<unsigned> processors;
    for (unsigned index = 0; index < CPU_SETSIZE; ++index)
        if (CPU_ISSET(index, &allowed)) processors.push_back(index);
#endif
    auto participate = [&](unsigned worker) {
        unsigned group = worker / workers, rank = worker % workers;
#ifdef __APPLE__
        unsigned processor = worker;
#else
        unsigned processor = processors.at((rank + group) % 16);
        cpu_set_t affinity;
        CPU_ZERO(&affinity);
        CPU_SET(processor, &affinity);
        if (sched_setaffinity(0, sizeof(affinity), &affinity)) std::abort();
#endif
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

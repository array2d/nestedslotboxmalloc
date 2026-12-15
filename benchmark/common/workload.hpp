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

static unsigned char *control_memory(size_t bytes) {
    void *memory = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) std::abort();
    return static_cast<unsigned char *>(memory);
}

[[maybe_unused]] static unsigned char *shared(size_t bytes) {
    constexpr size_t reservation = size_t{7} << 40;
    static auto *base = static_cast<unsigned char *>(mmap(nullptr, reservation, PROT_NONE,
                                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    static size_t used = 0;
    size_t extent = (bytes + 65535) & ~size_t{65535};
    if (base == MAP_FAILED || extent > reservation - used) std::abort();
    auto *start = base + used;
    used += extent;
    if (mmap(start, bytes, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED | MAP_ANONYMOUS, -1, 0) != start)
        std::abort();
    return start;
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

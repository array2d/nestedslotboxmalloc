#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <new>
#include <pthread.h>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

constexpr size_t arena_bytes = size_t{128} << 20;
constexpr unsigned objects = 2048;
constexpr unsigned epochs = 8;
constexpr unsigned samples = objects * epochs;
constexpr unsigned maximum_workers = 16;

static void require(bool condition) {
    if (!condition) std::abort();
}

#include "../common/shared-memory.hpp"

[[maybe_unused]] static std::string shared_memory_name() {
    return std::getenv("LIFETIME_NAME");
}

#include <allocator.hpp>

static uint64_t now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Exchange {
    pthread_barrier_t barrier;
    uint64_t offsets[objects];
    uint64_t allocations[samples];
    uint64_t releases[samples];
    uint64_t begin[maximum_workers], end[maximum_workers];

    void wait() {
        int result = pthread_barrier_wait(&barrier);
        require(result == 0 || result == PTHREAD_BARRIER_SERIAL_THREAD);
    }
};

static unsigned length(unsigned index, unsigned fixed) {
    constexpr unsigned sizes[] = {23, 64, 128, 256, 600, 1024, 2312, 4096};
    return fixed ? fixed : sizes[index % 8];
}

static void process(Exchange &state, Allocator &pool, unsigned role, unsigned workers,
                    unsigned fixed, bool measure) {
    cpu_set_t cores;
    CPU_ZERO(&cores);
    CPU_SET(role, &cores);
    require(!sched_setaffinity(0, sizeof(cores), &cores));
    pool.attach(role, workers, 0);
    state.wait();
    unsigned width = objects / workers;
    for (unsigned step = 0; step <= epochs + 1; ++step) {
        state.wait();
        state.begin[role] = now();
        for (unsigned item = 0; item < width; ++item) {
            unsigned index = ((role + step) % workers) * width + item;
            unsigned size = length(index, fixed);
            uint64_t &offset = state.offsets[index];
            unsigned sample = (step - 1) * objects + index;
            bool record = measure && step && step <= epochs;
            if (step) {
                auto *value = static_cast<unsigned char *>(pool.address(offset));
                uint64_t expected = uint64_t(step - 1) * objects + index;
                require(!std::memcmp(value, &expected, sizeof(expected)));
                for (unsigned byte = sizeof(expected); byte < size; ++byte)
                    require(value[byte] == static_cast<unsigned char>(expected));
                auto start = record ? now() : 0;
                pool.release(offset, size);
                if (record) state.releases[sample] = now() - start;
            }
            if (step <= epochs) {
                auto start = record ? now() : 0;
                offset = pool.allocate(size);
                if (record) state.allocations[sample] = now() - start;
                auto *value = static_cast<unsigned char *>(pool.address(offset));
                uint64_t identity = uint64_t(step) * objects + index;
                std::memset(value, identity, size);
                std::memcpy(value, &identity, sizeof(identity));
            }
        }
        state.end[role] = now();
        state.wait();
    }
    _exit(0);
}

int main(int count, char **arguments) {
    require(count == 4);
    unsigned workers = std::stoul(arguments[1]);
    unsigned fixed = std::stoul(arguments[2]);
    bool measure = std::stoul(arguments[3]);
    require(workers && workers <= maximum_workers && objects % workers == 0);
    require(fixed == 600 || fixed == 0);
    Allocator pool;
    auto &state = *new (control_memory(sizeof(Exchange))) Exchange{};
    pthread_barrierattr_t attributes;
    require(!pthread_barrierattr_init(&attributes));
    require(!pthread_barrierattr_setpshared(&attributes, PTHREAD_PROCESS_SHARED));
    require(!pthread_barrier_init(&state.barrier, &attributes, workers + 1));
    require(!pthread_barrierattr_destroy(&attributes));
    pid_t children[maximum_workers];
    for (unsigned role = 0; role < workers; ++role) {
        children[role] = fork();
        require(children[role] >= 0);
        if (!children[role]) process(state, pool, role, workers, fixed, measure);
    }
    state.wait();
    uint64_t elapsed = 0;
    for (unsigned step = 0; step <= epochs + 1; ++step) {
        state.wait();
        state.wait();
        if (step && step <= epochs)
            elapsed += *std::max_element(state.end, state.end + workers) -
                       *std::min_element(state.begin, state.begin + workers);
        if (step <= epochs) {
            std::pair<uint64_t, unsigned> intervals[objects];
            for (unsigned index = 0; index < objects; ++index)
                intervals[index] = {state.offsets[index], length(index, fixed)};
            std::sort(intervals, intervals + objects);
            for (unsigned index = 1; index < objects; ++index)
                require(intervals[index].first - intervals[index - 1].first >= intervals[index - 1].second);
        }
    }
    for (unsigned index = 0; index < workers; ++index) {
        int status;
        require(waitpid(children[index], &status, 0) == children[index] && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    require(!pthread_barrier_destroy(&state.barrier));
    std::string membership;
    std::getline(std::ifstream("/proc/self/cgroup"), membership);
    uint64_t peak;
    require(bool(std::ifstream("/sys/fs/cgroup" + membership.substr(3) + "/memory.peak") >> peak));
    std::printf("%lu,%lu", elapsed, peak);
    if (measure) {
        for (auto *times : {state.allocations, state.releases}) {
            std::sort(times, times + samples);
            for (unsigned rank : {500, 990, 999})
                std::printf(",%lu", times[(samples * rank + 999) / 1000 - 1]);
        }
    }
    std::puts("");
}

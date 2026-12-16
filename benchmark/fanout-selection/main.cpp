#include "../common/workload.hpp"
#include <array>
#include <csignal>
#include <cinttypes>

#ifdef COUNT_SEARCH
extern "C" uint64_t search_totals[8];
#endif

using Clock = std::chrono::steady_clock;

static inline uint64_t now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

#ifdef SINGLE_PATH
int main(int count, char **arguments) {
    if (count != 4) return 2;
    size_t capacity = std::stoull(arguments[1]);
    unsigned words = std::stoul(arguments[2]), iterations = std::stoul(arguments[3]);
    cpu_set_t affinity;
    CPU_ZERO(&affinity);
    CPU_SET(0, &affinity);
    if (sched_setaffinity(0, sizeof(affinity), &affinity)) std::abort();
    arena_bytes = capacity;
    Allocator pool;
    pool.attach(0, 1, 0);
    size_t span = 8;
    while (span < capacity) span *= BOX_FANOUT;
    size_t available = capacity;
    while (span > BOX_FANOUT * 8) {
        span /= BOX_FANOUT;
        if (pool.allocate(available - span) != span) std::abort();
        available = span;
    }
    for (unsigned slot = BOX_FANOUT; slot; --slot)
        if (pool.allocate(8) != (slot - 1) * 8) std::abort();
    if (nestedslotboxmalloc_allocate(pool.head, 8) != UINT64_MAX) std::abort();
    size_t offset = 8 * (64 * ((BOX_FANOUT + 63) / 64 - words) + 1);
    pool.release(offset, 8);
    for (unsigned index = 0; index < 4096; ++index) {
        if (pool.allocate(8) != offset) std::abort();
        pool.release(offset, 8);
    }
#ifdef COUNT_SEARCH
    std::memset(search_totals, 0, sizeof(search_totals));
#else
    uint64_t elapsed = 0;
#endif
    for (unsigned index = 0; index < iterations; ++index) {
#ifndef COUNT_SEARCH
        uint64_t start = now();
#endif
        uint64_t position = nestedslotboxmalloc_allocate(pool.head, 8);
#ifndef COUNT_SEARCH
        elapsed += now() - start;
#endif
        if (position != offset) std::abort();
        pool.release(position, 8);
    }
#ifdef COUNT_SEARCH
    for (unsigned index = 0; index < 8; ++index)
        std::printf("%s%" PRIu64, index ? "," : "", search_totals[index]);
    std::puts("");
#else
    std::printf("%" PRIu64 "\n", elapsed);
#endif
    return 0;
}
#else
struct alignas(64) Sample {
    uint64_t start, finish, completed, failed_size;
    uint64_t search[8];
};

static uint64_t percentile(uint64_t *values, size_t count) {
    auto *position = values + count - count / 100 - 1;
    std::nth_element(values, position, values + count);
    return *position;
}

int main(int count, char **arguments) {
    if (count != 7) return 2;
    unsigned workers = std::stoul(arguments[1]), batch = std::stoul(arguments[2]);
    unsigned epochs = std::stoul(arguments[3]);
    std::string workload = arguments[4], mode = arguments[5];
    size_t capacity = std::stoull(arguments[6]) << 20;
    arena_bytes = capacity;
    if (!workers || workers > 16 || !batch || batch % 8 || batch % workers || !epochs) return 2;
    unsigned stripe = batch / workers;
    bool verify = mode == "verify", latency = mode == "latency";
    std::array<unsigned, 8> sizes = {23, 64, 128, 256, 600, 1024, 2312, 4096};
    if (workload == "fixed") sizes.fill(600);
    if (workload == "boundary") sizes = {503, 504, 505, 511, 512, 513, 514, 1025};
    if (workload == "tensor") sizes = {1024, 16384, 32768, 131072, 163840, 524288, 1179648, 2228224};
    if (workload == "wide") sizes = {1024, 32768, 131072, 2228224, 4194304, 16777216, 134348800, 1073741824};
    bool rotate = workload != "stable" && workload != "fixed";
    auto size_at = [&](size_t index, unsigned epoch) { return sizes[(index + rotate * epoch) % 8]; };
    auto *offsets = reinterpret_cast<uint64_t *>(control_memory(batch * sizeof(uint64_t)));
    auto *samples = reinterpret_cast<Sample *>(control_memory((epochs + 1) * workers * sizeof(Sample)));
    auto *delays = reinterpret_cast<uint64_t *>(control_memory(batch * 2 * sizeof(uint64_t)));
    auto *stop = control_memory(1);
    auto work = [&](Allocator &pool, Participants &participants, unsigned, unsigned rank) {
        auto &stage = participants.stages[0];
        for (unsigned epoch = 0; epoch <= epochs; ++epoch) {
            Sample &sample = samples[epoch * workers + rank];
            size_t first = (rank + epoch) % workers * stripe;
            stage.wait();
#ifdef COUNT_SEARCH
            std::memset(search_totals, 0, sizeof(search_totals));
#endif
            uint64_t failure = 0;
            size_t index = first;
            uint64_t start = now();
            for (; index < first + stripe; ++index) {
                unsigned length = size_at(index, epoch);
                uint64_t before = latency ? now() : 0;
                if (epoch) {
                    unsigned previous = size_at(index, epoch - 1);
                    if (verify) verify_object(pool.address(offsets[index]), (epoch - 1) * batch + index + 1, previous);
                    pool.release(offsets[index], previous);
                }
#if defined(TREE_REGIONS) || defined(BITMAP_REGIONS)
                if (!epoch) pool.preferred = (uint64_t{index} * 11400714819323198485ull) >> 32;
#endif
                uint64_t middle = latency ? now() : 0;
#ifdef BOX_FANOUT
                auto position = nestedslotboxmalloc_allocate(pool.head, length);
#else
                auto position = pool.allocate(length);
#endif
                if (latency) {
                    uint64_t finish = now();
                    delays[index] = finish - before;
                    delays[batch + index] = finish - middle;
                }
                if (position == UINT64_MAX) {
#ifdef REPLAY_BITMAP
                    pool.audit_holes(offsets, batch, epoch, index, size_at);
#endif
                    failure = length;
                    break;
                }
                offsets[index] = position;
                if (verify) {
#ifdef BOX_FANOUT
                    size_t size = nestedslotboxmalloc_allocated_size(pool.head, position);
                    if (size < length || position + size > capacity) std::abort();
#elif defined(BITMAP_REGIONS)
                    if (pool.inspect(position, false) != (length + 7u) / 8 * 8) std::abort();
#endif
                    fill_object(pool.address(position), epoch * batch + index + 1, length);
                }
            }
            sample.finish = now();
            sample.start = start;
            sample.completed = index - first;
            sample.failed_size = failure;
#ifdef COUNT_SEARCH
            std::copy_n(search_totals, 8, sample.search);
#endif
            stage.wait();
            stage.wait();
            if (*stop) return;
        }
        size_t first = (rank + epochs + 1) % workers * stripe;
        for (size_t index = first; index < first + stripe; ++index) {
            unsigned length = size_at(index, epochs);
            if (verify) verify_object(pool.address(offsets[index]), epochs * batch + index + 1, length);
            pool.release(offsets[index], length);
        }
    };
    struct sigaction action{};
    action.sa_flags = SA_SIGINFO | SA_NOCLDSTOP | SA_RESTART;
    action.sa_sigaction = [](int, siginfo_t *information, void *) {
        if (information->si_code != CLD_EXITED || information->si_status)
            _exit(128 + information->si_status);
    };
    if (sigaction(SIGCHLD, &action, nullptr)) std::abort();
    run(1, workers, work, [&](Participants &participants) {
        auto &stage = participants.stages[0];
        for (unsigned epoch = 0; epoch <= epochs; ++epoch) {
            stage.wait();
            stage.wait();
            uint64_t earliest = UINT64_MAX, latest = 0, completed = 0, failure = 0, totals[8]{};
            for (unsigned rank = 0; rank < workers; ++rank) {
                auto &sample = samples[epoch * workers + rank];
                earliest = std::min(earliest, sample.start);
                latest = std::max(latest, sample.finish);
                completed += sample.completed;
                if (sample.failed_size) failure = sample.failed_size;
                for (unsigned field = 0; field < 8; ++field) totals[field] += sample.search[field];
            }
            *stop = failure != 0;
            if (verify && !failure) {
                std::vector<std::pair<uint64_t, unsigned>> intervals;
                for (unsigned index = 0; index < batch; ++index)
                    intervals.emplace_back(offsets[index], size_at(index, epoch));
                std::sort(intervals.begin(), intervals.end());
                for (unsigned index = 1; index < batch; ++index)
                    if (intervals[index - 1].first + intervals[index - 1].second > intervals[index].first) std::abort();
            }
            std::printf("%u,%lu,%lu,%lu,%lu,%lu", epoch, completed, failure, latest - earliest,
                        latency && !failure ? percentile(delays, batch) : 0,
                        latency && !failure ? percentile(delays + batch, batch) : 0);
            for (auto value : totals) std::printf(",%lu", value);
            std::puts("");
            stage.wait();
            if (*stop) break;
        }
    });
}
#endif

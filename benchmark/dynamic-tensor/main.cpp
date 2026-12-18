#include "../common/workload.hpp"
#include <cinttypes>
#include <csignal>
#include <fstream>

#if defined(TENSOR_BUDGET) && defined(BOX_FANOUT)
extern "C" unsigned long record_usage(void *);
extern "C" unsigned long record_peak(void *);
extern "C" unsigned long record_capacity(void *);
#endif

struct Event {
    unsigned stream, object, bytes;
    bool release;
};

struct alignas(64) Sample {
    uint64_t start, finish, released;
    unsigned failure;
};

static uint64_t now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static uint64_t percentile(uint64_t *values, size_t count) {
    auto *position = values + count - count / 100 - 1;
    std::nth_element(values, position, values + count);
    return *position;
}

static uint64_t allocate(Allocator &pool, size_t bytes) {
#ifdef BOX_FANOUT
    return nestedslotboxmalloc_allocate(pool.head, bytes);
#elif defined(TENSOR_BOOST)
    return pool.try_allocate(bytes);
#else
    return pool.allocate(bytes);
#endif
}

using Interval = std::pair<uint64_t, uint64_t>;

static uint64_t overlap(const std::vector<Interval> &old, const std::vector<Interval> &current) {
    uint64_t bytes = 0;
    size_t index = 0;
    for (auto [start, end] : current) {
        while (index < old.size() && old[index].second <= start) ++index;
        for (size_t next = index; next < old.size() && old[next].first < end; ++next)
            bytes += std::min(end, old[next].second) - std::max(start, old[next].first);
    }
    return bytes;
}

static void payload(Allocator &pool, uint64_t offset, unsigned identity, unsigned bytes, bool release) {
    auto *pointer = static_cast<unsigned char *>(pool.address(offset));
    auto operation = release ? verify_object : fill_object;
    if (bytes <= 524288) {
        operation(pointer, identity, bytes);
    } else {
        for (unsigned start : {0u, bytes / 2, bytes - 8}) operation(pointer + start, identity, 8);
    }
}

int main(int count, char **arguments) {
#if defined(BOX_FANOUT) && defined(TENSOR_HISTORY)
    if (count == 8) {
        std::string policy = arguments[--count];
        if (policy == "first-fit") Allocator::placement = NESTEDSLOTBOXMALLOC_FIRST_FIT;
        else if (policy == "sibling-best-fit") Allocator::placement = NESTEDSLOTBOXMALLOC_SIBLING_BEST_FIT;
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
        else if (policy == "live-weighted-fit") Allocator::placement = NESTEDSLOTBOXMALLOC_LIVE_WEIGHTED_FIT;
#endif
        else if (policy != "grouped") return 2;
    }
#endif
    if (count != 7) return 2;
    unsigned workers = std::stoul(arguments[1]), repeats = std::stoul(arguments[2]);
    arena_bytes = std::stoull(arguments[3]) << 20;
    std::string mode = arguments[4];
    bool audit = mode == "audit", verify = audit || mode == "verify", latency = mode == "latency";
    std::ifstream input(arguments[5]);
    bool rotate = std::string(arguments[6]) == "rotate";
    unsigned phases, objects;
    if (!(input >> phases >> objects)) return 2;
    std::vector<unsigned> shifts(phases);
    for (auto &value : shifts) input >> value;
    std::vector<std::vector<Event>> schedule(phases * workers);
    unsigned phase, stream, bytes;
    int identity;
    size_t events = 0;
    while (input >> phase >> stream >> identity >> bytes) {
        unsigned rank = (stream + (rotate ? shifts.at(phase) : 0)) % workers;
        schedule.at(phase * workers + rank).push_back({stream, unsigned(std::abs(identity) - 1), bytes, identity < 0});
        ++events;
    }
    if (!input.eof() || events != 2 * objects) return 2;
    auto *offsets = reinterpret_cast<uint64_t *>(control_memory(objects * sizeof(uint64_t)));
    auto *lengths = reinterpret_cast<unsigned *>(control_memory(objects * sizeof(unsigned)));
    auto *samples = reinterpret_cast<Sample *>(control_memory(workers * sizeof(Sample)));
    size_t operations = size_t{repeats} * objects;
    auto *delays = latency ? reinterpret_cast<uint64_t *>(control_memory(operations * 16)) : nullptr;
    auto *stop = control_memory(1);
    auto *retry = reinterpret_cast<unsigned *>(control_memory(2 * sizeof(unsigned)));
#ifdef TENSOR_BUDGET
    struct Budget {
        size_t bytes, records, capacity, peak, current;
    };
    auto *budget = reinterpret_cast<Budget *>(control_memory(sizeof(Budget)));
#endif
#ifdef TENSOR_GAPS
    constexpr bool retry_failure = true;
#else
    bool retry_failure = audit;
#endif
    auto work = [&](Allocator &pool, Participants &participants, unsigned, unsigned rank) {
        auto &barrier = participants.stages[0];
        auto &sample = samples[rank];
        for (unsigned pass = 0; pass < repeats; ++pass) {
            for (unsigned step = 0; step < phases; ++step) {
                auto &commands = schedule[step * workers + rank];
                barrier.wait();
                sample.start = now();
                for (auto event : commands) {
                    auto &offset = offsets[event.object];
                    unsigned marker = event.object + 1;
                    if (verify && event.release) payload(pool, offset, marker, event.bytes, true);
#if defined(TREE_REGIONS) || defined(BITMAP_REGIONS)
                    if (!step && !event.release) pool.preferred = (uint64_t{event.stream} * 11400714819323198485ull) >> 32;
#endif
                    uint64_t before = latency ? now() : 0;
                    if (event.release) {
                        pool.release(offset, event.bytes);
                    } else {
                        offset = allocate(pool, event.bytes);
                    }
                    if (latency)
                        delays[(event.release ? operations : 0) + pass * objects + event.object] = now() - before;
                    if (!event.release && offset == UINT64_MAX) {
                        sample.failure = event.bytes;
                        break;
                    }
                    if (verify && !event.release) {
#ifdef BOX_FANOUT
                        size_t size = nestedslotboxmalloc_allocated_size(pool.head, offset);
                        if (size < event.bytes || offset + size > arena_bytes) std::abort();
#elif defined(BITMAP_REGIONS)
                        if (pool.inspect(offset, false) != (event.bytes + pool.unit - 1) / pool.unit * pool.unit) std::abort();
#endif
                        payload(pool, offset, marker, event.bytes, false);
                    }
                    lengths[event.object] = event.release ? 0 : event.bytes;
                    sample.released += event.release;
                }
                sample.finish = now();
                barrier.wait();
#ifdef TENSOR_BUDGET
                if (rank == 0) {
#ifdef BOX_FANOUT
                    *budget = {pool.bytes, pool.bytes - nestedslotboxmalloc_metadata_size(0),
                               record_capacity(pool.head), record_peak(pool.head), record_usage(pool.head)};
#else
                    budget->bytes = pool.words * 16 + BITMAP_REGIONS * sizeof(Allocator::Region);
#ifdef BITMAP_SUMMARY
                    budget->bytes += pool.words * 2 * sizeof(Allocator::Run);
#endif
#endif
                }
#endif
                barrier.wait();
                if (*stop) {
                    if (retry_failure) {
                        if (rank == retry[0]) {
                            auto position = allocate(pool, sample.failure);
                            if (position != UINT64_MAX) {
                                retry[1] = 1;
                                pool.release(position, sample.failure);
                            }
                        }
                        barrier.wait();
                    }
                    for (unsigned index = rank; index < objects; index += workers)
                        if (lengths[index]) pool.release(offsets[index], lengths[index]);
                    return;
                }
            }
        }
    };
#ifndef __APPLE__
    struct sigaction action{};
    action.sa_flags = SA_SIGINFO | SA_NOCLDSTOP | SA_RESTART;
    action.sa_sigaction = [](int, siginfo_t *information, void *) {
        if (information->si_code != CLD_EXITED || information->si_status)
            _exit(128 + information->si_status);
    };
    if (sigaction(SIGCHLD, &action, nullptr)) std::abort();
#endif
    run(1, workers, work, [&](Participants &participants) {
        auto &barrier = participants.stages[0];
        uint64_t elapsed = 0, released = 0, begin = 0, finish = 0;
        unsigned failed = 0, completed = 0;
        uint64_t reused = 0, replaced = 0;
        std::vector<Interval> holes;
        for (unsigned step = 0; step < phases * repeats; ++step) {
            barrier.wait();
            barrier.wait();
            uint64_t earliest = UINT64_MAX, latest = 0;
            for (unsigned rank = 0; rank < workers; ++rank) {
                earliest = std::min(earliest, samples[rank].start);
                latest = std::max(latest, samples[rank].finish);
                if (samples[rank].failure && !failed) {
                    failed = samples[rank].failure;
                    retry[0] = rank;
                }
            }
            if (step == 0) begin = earliest;
            finish = latest;
            elapsed += latest - earliest;
            completed += !failed;
            if (audit && !failed && step && step + 1 < phases) {
                std::vector<Interval> ranges;
                for (unsigned rank = 0; rank < workers; ++rank)
                    for (auto event : schedule[step * workers + rank]) {
                        if (event.release != bool(step % 2)) std::abort();
                        auto start = offsets[event.object];
                        ranges.emplace_back(start, start + event.bytes);
                        if (!event.release) replaced += event.bytes;
                    }
                std::sort(ranges.begin(), ranges.end());
                if (step % 2) holes.swap(ranges);
                else reused += overlap(holes, ranges);
            }
            if (verify && !failed) {
                std::vector<std::pair<uint64_t, unsigned>> intervals;
                for (unsigned index = 0; index < objects; ++index)
                    if (lengths[index]) intervals.emplace_back(offsets[index], lengths[index]);
                std::sort(intervals.begin(), intervals.end());
                for (size_t index = 1; index < intervals.size(); ++index)
                    if (intervals[index - 1].first + intervals[index - 1].second > intervals[index].first)
                        std::abort();
                if ((step + 1) % phases == 0 && !intervals.empty()) std::abort();
            }
#ifdef TENSOR_GAPS
            if (failed) {
                std::printf("%u", retry[0]);
                for (unsigned index = 0; index < objects; ++index)
                    if (lengths[index]) std::printf(" %u:%" PRIu64, index + 1, offsets[index]);
                std::printf(",");
            }
#endif
            *stop = failed != 0;
            barrier.wait();
            if (failed && retry_failure) barrier.wait();
            if (failed) break;
        }
        for (unsigned rank = 0; rank < workers; ++rank) released += samples[rank].released;
        if (!failed && released != operations) std::abort();
#ifdef TENSOR_GAPS
        if (!failed) std::printf("-,");
#endif
#ifdef TENSOR_BUDGET
        std::printf("%zu,%zu,%zu,%zu,%zu,", budget->bytes, budget->records, budget->capacity, budget->peak, budget->current);
#endif
#ifdef TENSOR_HISTORY
        std::printf("%u,%" PRIu64 ",%" PRIu64 ",%u,", completed, replaced, reused, retry[1]);
#else
        (void)completed;
        (void)replaced;
        (void)reused;
#endif
        std::printf("%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%u,%" PRIu64 ",%" PRIu64 "\n", elapsed, finish - begin, released, failed,
                    latency && !failed ? percentile(delays, operations) : 0,
                    latency && !failed ? percentile(delays + operations, operations) : 0);
    });
}

#include "../common/workload.hpp"
#include <sys/resource.h>
#include <numeric>
#include <random>

struct Measurement {
    long long nanoseconds;
    long minor_faults;
};

template<class Operation>
static void measure(Measurement &measurement, Operation operation) {
    using Clock = std::chrono::steady_clock;
    rusage before, after;
    if (getrusage(RUSAGE_SELF, &before)) std::abort();
    auto start = Clock::now();
    operation();
    auto end = Clock::now();
    if (getrusage(RUSAGE_SELF, &after)) std::abort();
    measurement = {std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count(),
                   after.ru_minflt - before.ru_minflt};
}

int main(int count, char **arguments) {
    if (count < 3 || count > 5) return 2;
    unsigned request = std::stoul(arguments[1]);
    bool timed = count > 3;
    unsigned stride = timed ? 0 : std::stoul(arguments[2]);
    std::string layout = timed ? arguments[2] : "stride";
    std::string writer = timed ? arguments[3] : "third";
    if (request != 23 && request != 600 && !(timed && request == 4096)) return 2;
    if (timed && layout != "none" && layout != "prefix" && layout != "striped" && layout != "random") return 2;
    if (stride != 0 && stride != 8 && stride != 64) return 2;
    if ((layout == "random") != (count == 5)) return 2;
    if (writer != "producer" && writer != "third") return 2;
    unsigned refill = writer == "producer" ? 0 : 2;

    unsigned indices[objects], replacements = 0;
    if (layout == "random") {
        std::iota(indices, indices + objects, 0u);
        std::shuffle(indices, indices + objects, std::mt19937(std::stoul(arguments[4])));
        replacements = objects - objects / 8;
        std::sort(indices, indices + replacements);
    } else {
        if (layout == "striped") stride = 8;
        unsigned first = layout == "prefix" ? objects / 8 : 0;
        for (unsigned index = first; index < objects; ++index)
            if (!stride || index % stride) indices[replacements++] = index;
    }

    struct Trial {
        Measurement create, inspect, release, allocate, write, readback;
        uint64_t replacement[objects];
        unsigned matches;
    };
    auto &trial = *new (shared(sizeof(Trial))) Trial{};
    auto work = [&](Allocator &pool, Participants &participants, unsigned group, unsigned) {
        auto *original = participants.offsets;
        auto &stage = participants.stages[group];
        auto phase = [&](auto operation) {
            stage.wait();
            operation();
            stage.wait();
        };
        auto check_and_release = [&] {
            measure(trial.readback, [&] {
                unsigned next = 0;
                for (unsigned index = 0; index < objects; ++index) {
                    if (next < replacements && indices[next] == index) {
                        verify_object(pool.address(trial.replacement[next]), objects + next, request);
                        ++next;
                    } else {
                        verify_object(pool.address(original[index]), index, request);
                    }
                }
            });
            uint64_t released[objects];
            for (unsigned index = 0; index < replacements; ++index)
                released[index] = original[indices[index]];
            std::sort(released, released + replacements);
            for (unsigned index = 0; index < replacements; ++index) {
                auto offset = trial.replacement[index];
                trial.matches += std::binary_search(released, released + replacements, offset);
                pool.release(offset, request);
            }
            unsigned next = 0;
            for (unsigned index = 0; index < objects; ++index) {
                if (next < replacements && indices[next] == index) ++next;
                else pool.release(original[index], request);
            }
        };
        if (group == 0) phase([&] {
            measure(trial.create, [&] {
                for (unsigned index = 0; index < objects; ++index) {
                    original[index] = pool.allocate(request);
                    fill_object(pool.address(original[index]), index, request);
                }
            });
        });
        if (group == 1) phase([&] {
            measure(trial.inspect, [&] {
                for (unsigned index = 0; index < objects; ++index)
                    verify_object(pool.address(original[index]), index, request);
            });
            measure(trial.release, [&] {
                for (unsigned index = 0; index < replacements; ++index)
                    pool.release(original[indices[index]], request);
            });
        });
        if (group == refill) phase([&] {
            if (!timed) {
                for (unsigned index = 0; index < replacements; ++index) {
                    trial.replacement[index] = pool.allocate(request);
                    fill_object(pool.address(trial.replacement[index]), objects + index, request);
                }
                return check_and_release();
            }
            measure(trial.allocate, [&] {
                for (unsigned index = 0; index < replacements; ++index)
                    trial.replacement[index] = pool.allocate(request);
            });
            measure(trial.write, [&] {
                for (unsigned index = 0; index < replacements; ++index)
                    fill_object(pool.address(trial.replacement[index]), objects + index, request);
            });
        });
        if (timed && group == 1) phase(check_and_release);
    };
    run(refill ? 3 : 2, 1, work, [&](Participants &participants) {
        auto advance = [&](unsigned group) {
            participants.stages[group].wait();
            participants.stages[group].wait();
        };
        advance(0);
        advance(1);
        advance(refill);
        if (timed) advance(1);
    });
    std::printf("%u,%u,%u", objects, replacements, trial.matches);
    if (timed) {
        for (auto measurement : {trial.create, trial.inspect, trial.release, trial.allocate, trial.write, trial.readback})
            std::printf(",%lld,%ld", measurement.nanoseconds, measurement.minor_faults);
    }
    std::puts("");
}

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <set>
#include <string>
#include <vector>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

constexpr size_t arena_bytes = size_t{128} << 20;

static void require(bool success) {
    if (!success) {
        perror("lifetime");
        std::abort();
    }
}

#include "../common/shared-memory.hpp"

[[maybe_unused]] static std::string shared_memory_name() {
    return std::getenv("LIFETIME_NAME");
}

#include <allocator.hpp>

struct Entry {
    uint64_t offset;
    uint64_t identity;
    unsigned bytes;
    bool retained;
};

struct State {
    Entry entries[16384];
    unsigned count;
    unsigned round;
    bool drain;
    uint64_t elapsed;
    long minor_faults;
};

static uint64_t now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static void exchange_bytes(int descriptor, char value) {
    require(write(descriptor, &value, 1) == 1);
}

static char receive(int descriptor) {
    char value;
    require(read(descriptor, &value, 1) == 1);
    return value;
}

struct Worker {
    int requests[2], responses[2];
    pid_t process;
    void start(unsigned role, Allocator &pool, State &state, bool count_faults) {
        require(pipe(requests) == 0 && pipe(responses) == 0);
        process = fork();
        require(process >= 0);
        if (process == 0) {
            close(requests[1]);
            close(responses[0]);
            alarm(60);
            pool.attach(role, 3, 0);
            exchange_bytes(responses[1], 'a');
            for (;;) {
                char operation = receive(requests[0]);
                if (operation == 'x') _exit(0);
                rusage before, after;
                if (count_faults) require(getrusage(RUSAGE_SELF, &before) == 0);
                auto start = now();
                for (unsigned index = 0; index < state.count; ++index) {
                    auto &entry = state.entries[index];
                    if (entry.retained && operation != 'v' && !state.drain) continue;
                    if (operation == 'a') {
                        entry.identity = ((uint64_t(state.round + 1) << 32) + index + 1) * 11400714819323198485ull;
                        entry.offset = pool.allocate(entry.bytes);
                    } else if (operation == 'f') {
                        pool.release(entry.offset, entry.bytes);
                    } else {
                        auto *begin = static_cast<uint64_t *>(pool.address(entry.offset));
                        auto *end = begin + entry.bytes / sizeof(uint64_t);
                        if (operation == 'w') std::fill(begin, end, entry.identity);
                        else for (auto word = begin; word != end; ++word)
                            if (*word != entry.identity) {
                                std::fprintf(stderr, "content mismatch %u %u %llu %td\n", state.round, index,
                                             static_cast<unsigned long long>(entry.offset), word - begin);
                                _exit(2);
                            }
                    }
                }
                state.elapsed = now() - start;
                if (count_faults) {
                    require(getrusage(RUSAGE_SELF, &after) == 0);
                    state.minor_faults = after.ru_minflt - before.ru_minflt;
                }
                exchange_bytes(responses[1], operation);
            }
        }
        close(requests[0]);
        close(responses[1]);
        require(receive(responses[0]) == 'a');
    }
    uint64_t run(char operation, State &state) {
        exchange_bytes(requests[1], operation);
        require(receive(responses[0]) == operation);
        return state.elapsed;
    }
    void stop() {
        exchange_bytes(requests[1], 'x');
        int status;
        require(waitpid(process, &status, 0) == process && status == 0);
    }
};

struct Group {
    unsigned bytes, count;
};

static std::vector<Group> workload(const std::string &name) {
    if (name == "mixed") return {{512, 4096}, {600, 3456}, {4096, 512}, {32768, 64}};
    if (name == "512") return {{512, 16384}};
    if (name == "600") return {{600, 13952}};
    if (name == "4096") return {{4096, 2048}};
    std::abort();
}

static void shuffle_indices(std::vector<unsigned> &indices, std::mt19937 &generator) {
    for (unsigned remaining = indices.size(); remaining > 1; --remaining) {
        unsigned mask = UINT32_MAX >> __builtin_clz(remaining - 1);
        unsigned selected;
        do selected = generator() & mask; while (selected >= remaining);
        auto first = indices.end() - remaining;
        std::iter_swap(first, first + selected);
    }
}

static uint64_t charge(const std::string &directory, const char *field) {
    std::ifstream input(directory + "/memory." + field);
    uint64_t bytes;
    require(static_cast<bool>(input >> bytes));
    return bytes;
}

int main(int count, char **arguments) {
    require(count == 6);
    auto groups = workload(arguments[1]);
    std::string distribution = arguments[2];
    require(distribution == "prefix" || distribution == "random");
    std::mt19937 generator(std::stoul(arguments[3]));
    std::string experiment = arguments[4];
    bool limited = experiment == "budget" || experiment == "rewrite";
    require(limited || experiment == "timing");
    std::string directory;
    if (limited) {
        std::string membership;
        std::getline(std::ifstream("/proc/self/cgroup"), membership);
        require(membership.compare(0, 3, "0::") == 0);
        directory = "/sys/fs/cgroup" + membership.substr(3);
        require(charge(directory, "swap.max") == 0 && charge(directory, "oom.group") == 1);
        require(charge(directory, "max") == std::stoull(arguments[5]) * 1048576);
    }

    auto *state = new (control_memory(sizeof(State))) State{};
    for (auto group : groups)
        for (unsigned index = 0; index < group.count; ++index)
            state->entries[state->count++].bytes = group.bytes;
    Allocator pool;
    Worker workers[3];
    for (unsigned role = 0; role < 3; ++role) workers[role].start(role, pool, *state, experiment == "rewrite");
    uint64_t page_size = getpagesize();
    std::set<uint64_t> touched;
    for (unsigned round = 0; round <= 8; ++round) {
        state->round = round;
        if (round) {
            unsigned first = 0;
            for (auto group : groups) {
                std::vector<unsigned> candidates;
                for (unsigned index = first; index < first + group.count; ++index)
                    if (!state->entries[index].retained) candidates.push_back(index);
                if (distribution == "random") shuffle_indices(candidates, generator);
                for (unsigned rank = 0; rank < group.count / 64; ++rank)
                    state->entries[candidates[rank]].retained = true;
                first += group.count;
            }
        }
        uint64_t fingerprint = 14695981039346656037ull;
        unsigned replacements = 0;
        std::set<uint64_t> freed;
        for (unsigned index = 0; index < state->count; ++index) {
            const auto &entry = state->entries[index];
            fingerprint = (fingerprint ^ entry.retained) * 1099511628211ull;
            if (!entry.retained) {
                ++replacements;
                if (round) freed.insert(entry.offset);
            }
        }
        uint64_t releasing = round ? workers[1].run('f', *state) : 0;
        auto &writer = workers[round % 2 ? 2 : 0];
        uint64_t allocating = writer.run('a', *state);
        uint64_t writing = writer.run('w', *state);
        long first_faults = state->minor_faults;
        uint64_t rewriting = experiment == "rewrite" ? writer.run('w', *state) : 0;
        long second_faults = state->minor_faults;
        uint64_t verifying = workers[1].run('v', *state);
        std::vector<std::pair<uint64_t, uint64_t>> ranges;
        std::set<uint64_t> current;
        unsigned matches = 0;
        uint64_t payload = 0;
        for (unsigned index = 0; index < state->count; ++index) {
            const auto &entry = state->entries[index];
            require(entry.offset % 8 == 0);
            if (!entry.retained) matches += freed.count(entry.offset);
            payload += entry.bytes;
            auto end = entry.offset + entry.bytes;
            ranges.emplace_back(entry.offset, end);
            for (uint64_t page = entry.offset / page_size; page <= (end - 1) / page_size; ++page)
                current.insert(page);
        }
        std::sort(ranges.begin(), ranges.end());
        for (size_t index = 1; index < ranges.size(); ++index)
            require(ranges[index-1].second <= ranges[index].first);
        touched.insert(current.begin(), current.end());
        std::printf("%u,%u,%u,%llu,%llu,%zu,%zu,%u,%llu,%llu,%llu,%llu", round, state->count, replacements,
            static_cast<unsigned long long>(payload), static_cast<unsigned long long>(fingerprint),
            current.size() * page_size, touched.size() * page_size, matches,
            static_cast<unsigned long long>(releasing), static_cast<unsigned long long>(allocating),
            static_cast<unsigned long long>(writing), static_cast<unsigned long long>(verifying));
        if (experiment == "budget")
            std::printf(",%llu", static_cast<unsigned long long>(charge(directory, "peak")));
        if (experiment == "rewrite")
            std::printf(",%ld,%llu,%ld", first_faults, static_cast<unsigned long long>(rewriting), second_faults);
        std::printf("\n");
        std::fflush(stdout);
    }
    state->drain = true;
    workers[1].run('f', *state);
    for (auto &worker : workers) worker.stop();
}

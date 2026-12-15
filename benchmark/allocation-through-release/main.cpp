#include "../common/workload.hpp"
#include <iterator>

static unsigned next_request(uint32_t &seed) {
    constexpr unsigned sizes[] = {8, 23, 64, 128, 256, 504, 505, 512, 513, 600, 1024, 2048, 4096};
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return sizes[seed % std::size(sizes)];
}

int main(int count, char **arguments) {
    if (count != 4) return 2;
    auto workers = std::stoul(arguments[1]);
    auto request = std::stoul(arguments[2]);
    auto batch_size = std::stoul(arguments[3]);
    if ((workers != 1 && workers != 8 && workers != 16) ||
        (request && request < sizeof(unsigned)) || request > (1UL << 30) ||
        !batch_size || batch_size > objects || batch_size % workers) return 2;
    unsigned lengths[objects];
    uint32_t seed = 123456789;
    for (unsigned index = 0; index < batch_size; ++index)
        lengths[index] = request ? request : next_request(seed);

    auto work = [&](Allocator &pool, Participants &participants, unsigned group, unsigned rank) {
        auto *offsets = participants.offsets;
        unsigned first = rank * (batch_size / workers), end = first + batch_size / workers;
        auto phase = [&](auto operation) {
            participants.stages[group].wait();
            for (unsigned index = first; index < end; ++index) operation(index);
            participants.stages[group].wait();
        };
        if (group == 0) {
            phase([&](unsigned index) { offsets[index] = pool.allocate(lengths[index]); });
            phase([&](unsigned index) { fill_object(pool.address(offsets[index]), index + 1, lengths[index]); });
        } else {
            phase([&](unsigned index) { verify_object(pool.address(offsets[index]), index + 1, lengths[index]); });
            phase([&](unsigned index) { pool.release(offsets[index], lengths[index]); });
        }
    };
    long long elapsed[4];
    run(2, workers, work, [&](Participants &participants) {
        auto previous = std::chrono::steady_clock::now();
        for (unsigned phase = 0; phase < 4; ++phase) {
            auto &barrier = participants.stages[phase / 2];
            barrier.wait();
            barrier.wait();
            auto end = std::chrono::steady_clock::now();
            elapsed[phase] = std::chrono::duration_cast<std::chrono::nanoseconds>(end - previous).count();
            previous = end;
        }
    });
    std::printf("%lu,%lld,%lld,%lld,%lld\n", batch_size, elapsed[0], elapsed[1], elapsed[2], elapsed[3]);
}

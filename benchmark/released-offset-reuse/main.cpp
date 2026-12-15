#include "../common/workload.hpp"

int main(int count, char **arguments) {
    if (count != 3) return 2;
    auto request = std::stoul(arguments[1]);
    auto stride = std::stoul(arguments[2]);
    if ((request != 23 && request != 600) || (stride != 0 && stride != 8 && stride != 64)) return 2;
    auto retained = [stride](unsigned index) { return stride && index % stride == 0; };
    unsigned replacements = objects - (stride ? objects / stride : 0);
    auto *matches = new (control_memory(sizeof(unsigned))) unsigned(0);

    auto work = [&](Allocator &pool, Participants &participants, unsigned group, unsigned) {
        auto *original = participants.offsets;
        participants.stages[group].wait();
        if (group == 0) {
            for (unsigned index = 0; index < objects; ++index) {
                original[index] = pool.allocate(request);
                fill_object(pool.address(original[index]), index, request);
            }
        }
        if (group == 1) {
            for (unsigned index = 0; index < objects; ++index)
                verify_object(pool.address(original[index]), index, request);
            for (unsigned index = 0; index < objects; ++index)
                if (!retained(index)) pool.release(original[index], request);
        }
        if (group == 2) {
            uint64_t released[objects], replacement[objects];
            unsigned released_count = 0;
            for (unsigned index = 0; index < objects; ++index)
                if (!retained(index)) released[released_count++] = original[index];
            std::sort(released, released + released_count);
            for (unsigned index = 0; index < replacements; ++index) {
                replacement[index] = pool.allocate(request);
                fill_object(pool.address(replacement[index]), objects + index, request);
            }
            for (unsigned index = 0; index < objects; ++index)
                if (retained(index)) verify_object(pool.address(original[index]), index, request);
            for (unsigned index = 0; index < replacements; ++index) {
                verify_object(pool.address(replacement[index]), objects + index, request);
                *matches += std::binary_search(released, released + released_count, replacement[index]);
            }
            for (unsigned index = 0; index < replacements; ++index) pool.release(replacement[index], request);
            for (unsigned index = 0; index < objects; ++index)
                if (retained(index)) pool.release(original[index], request);
        }
        participants.stages[group].wait();
    };
    run(3, 1, work, [](Participants &participants) {
        for (auto &stage : participants.stages) {
            stage.wait();
            stage.wait();
        }
    });
    std::printf("%u,%u,%u\n", objects, replacements, *matches);
}

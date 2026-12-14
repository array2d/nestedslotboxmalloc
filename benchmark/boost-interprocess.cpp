#include <boost/interprocess/managed_external_buffer.hpp>
#include <boost/interprocess/mem_algo/simple_seq_fit.hpp>
#include <cstdint>
#include <cstdlib>

using namespace boost::interprocess;

extern "C" void measure_contention(unsigned, unsigned, const char *, void *, uint8_t *,
                                   void (*)(void *, const size_t *, uint64_t *, size_t),
                                   void (*)(void *, const uint64_t *, size_t));

template<class Algorithm>
static void compare(unsigned round, unsigned workers, const char *name, uint8_t *body, size_t size) {
    using Segment = basic_managed_external_buffer<char, Algorithm, iset_index>;
    Segment segment(create_only, body, size);
    measure_contention(round, workers, name, &segment, body,
        [](void *memory, const size_t *sizes, uint64_t *offsets, size_t count) {
            auto &pool = *static_cast<Segment *>(memory);
            for (size_t index = 0; index < count; ++index)
                offsets[index] = pool.get_handle_from_address(pool.allocate(sizes[index]));
        },
        [](void *memory, const uint64_t *offsets, size_t count) {
            auto &pool = *static_cast<Segment *>(memory);
            for (size_t index = 0; index < count; ++index)
                pool.deallocate(pool.get_address_from_handle(offsets[index]));
        });
    if (!segment.all_memory_deallocated()) std::abort();
}

extern "C" void compare_boost(unsigned round, unsigned workers, uint8_t *body, size_t size, int sequential) {
    if (sequential)
        compare<simple_seq_fit<mutex_family>>(round, workers, "simple_seq_fit", body, size);
    else
        compare<rbtree_best_fit<mutex_family>>(round, workers, "rbtree_best_fit", body, size);
}

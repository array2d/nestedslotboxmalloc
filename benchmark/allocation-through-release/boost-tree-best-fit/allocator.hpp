#include "../../common/boost-interprocess.hpp"

#ifdef TREE_REGIONS
struct Allocator {
    using Region = basic_managed_external_buffer<char, rbtree_best_fit<mutex_family, offset_ptr<void>, 8>, iset_index>;
    unsigned char *body = shared(arena_bytes);
    size_t width = arena_bytes / TREE_REGIONS;
    Region regions[TREE_REGIONS];
    unsigned preferred;
    Allocator() {
        for (unsigned index = 0; index < TREE_REGIONS; ++index)
            regions[index] = Region(create_only, body + index * width, width);
    }
    void attach(unsigned rank, unsigned, unsigned) { preferred = rank % TREE_REGIONS; }
    uint64_t allocate(size_t size) {
        for (unsigned attempt = 0; attempt < TREE_REGIONS; ++attempt) {
            auto &region = regions[(preferred + attempt) % TREE_REGIONS];
            if (auto *memory = region.allocate(size, std::nothrow))
                return static_cast<unsigned char *>(memory) - body;
        }
        return UINT64_MAX;
    }
    void *address(uint64_t offset) { return body + offset; }
    void release(uint64_t offset, unsigned) {
        preferred = offset / width;
        regions[preferred].deallocate(address(offset));
    }
};
#else
using Allocator = BoostAllocator<rbtree_best_fit<mutex_family>>;
#endif

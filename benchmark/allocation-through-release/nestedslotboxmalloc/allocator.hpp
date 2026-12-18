extern "C" {
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
}

struct Allocator {
    static inline nestedslotboxmalloc_placement placement = NESTEDSLOTBOXMALLOC_BIN_PACKING;
#if defined(TENSOR_MATCHED_BUDGET)
    size_t bytes = TENSOR_MATCHED_BUDGET * ((arena_bytes >> 19) * 40 + 4096);
#elif defined(TENSOR_RECORD_MEBIBYTES)
    size_t bytes = nestedslotboxmalloc_metadata_size(size_t{TENSOR_RECORD_MEBIBYTES} << 20);
#else
    size_t bytes = nestedslotboxmalloc_metadata_size(4u << 20);
#endif
    void *head = shared(bytes);
    unsigned char *body = shared(arena_bytes);
    void attach(unsigned process, unsigned, unsigned) {
        if (process) return;
        size_t logical = 8;
        while (logical < arena_bytes) logical *= NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
        if (nestedslotboxmalloc_initialize(head, bytes, logical, NESTEDSLOTBOXMALLOC_SEPARATE, placement))
            std::abort();
        if (logical > arena_bytes && nestedslotboxmalloc_allocate(head, logical - arena_bytes) != arena_bytes)
            std::abort();
    }
    uint64_t allocate(size_t size) {
        uint64_t offset = nestedslotboxmalloc_allocate(head, size);
        if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) std::abort();
        return offset;
    }
    void *address(uint64_t offset) { return nestedslotboxmalloc_data_pointer(body, offset); }
    void release(uint64_t offset, unsigned) { nestedslotboxmalloc_free(head, offset); }
    ~Allocator() { nestedslotboxmalloc_destroy(head); }
};

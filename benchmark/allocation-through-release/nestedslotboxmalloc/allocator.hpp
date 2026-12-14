extern "C" {
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
}

struct Allocator {
    size_t bytes = nestedslotboxmalloc_metadata_size(4u << 20);
    void *head = shared(bytes);
    unsigned char *body = shared(arena_bytes);
    void attach(unsigned process, unsigned, unsigned) {
        if (!process && nestedslotboxmalloc_initialize(head, bytes, arena_bytes, NESTEDSLOTBOXMALLOC_SEPARATE))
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

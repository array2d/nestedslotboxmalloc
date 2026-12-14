extern "C" {
void backbone_alloc_init(void *, size_t, int);
void slab_init();
void *salloc(size_t, int);
void sfree(void *, size_t, int);
}

struct Allocator {
    unsigned char *region = shared(arena_bytes);
    int processor;
    void attach(unsigned worker, unsigned, unsigned logical_processor) {
        processor = logical_processor;
        backbone_alloc_init(region, arena_bytes, worker == 0);
        if (!worker) slab_init();
    }
    uint64_t allocate(size_t size) {
        void *pointer = salloc(size, processor);
        if (!pointer) std::abort();
        return static_cast<unsigned char *>(pointer) - region;
    }
    void *address(uint64_t offset) { return region + offset; }
    void release(uint64_t offset, unsigned size) { sfree(address(offset), size, processor); }
};

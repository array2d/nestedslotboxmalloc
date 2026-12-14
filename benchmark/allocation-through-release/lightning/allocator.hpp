#include "allocator.h"
#include <filesystem>

struct Allocator {
    size_t bytes = (sizeof(LightningStoreHeader) / 4096 + 1) * 4096 + arena_bytes;
    char *body = reinterpret_cast<char *>(shared(bytes));
    LightningAllocator *pool;
    unsigned owner;
    void attach(unsigned process, unsigned, unsigned) {
        owner = process;
        std::string log = "/log-" + std::to_string(getpid());
        if (std::filesystem::exists("/dev/shm" + log)) std::abort();
        pool = new LightningAllocator(body, bytes);
        if (shm_unlink(log.c_str())) std::abort();
        if (!process) pool->Initialize(owner);
    }
    uint64_t allocate(size_t size) { return pool->Malloc(owner, size); }
    void *address(uint64_t offset) { return pool->OffsetToPointer(offset); }
    void release(uint64_t offset, unsigned) { pool->Free(owner, offset); }
};

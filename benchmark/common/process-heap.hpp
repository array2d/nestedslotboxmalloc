#include <dlfcn.h>
#include <filesystem>

struct Allocator {
    Allocator() {
        Dl_info information;
        for (void *symbol : {reinterpret_cast<void *>(std::malloc), reinterpret_cast<void *>(std::free)})
            if (!dladdr(symbol, &information) ||
                std::filesystem::path(information.dli_fname).filename() != provider) std::abort();
    }
    void attach(unsigned, unsigned, unsigned) {}
    uint64_t allocate(size_t size) {
        void *pointer = std::malloc(size);
        if (!pointer) std::abort();
        return reinterpret_cast<uintptr_t>(pointer);
    }
    void *address(uint64_t offset) { return reinterpret_cast<void *>(offset); }
    void release(uint64_t offset, unsigned) { std::free(address(offset)); }
};

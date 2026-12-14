#include "cxlalloc.h"
#include <filesystem>

struct Allocator {
    std::string name = "slotbox-" + std::to_string(getpid()) + "-" +
                       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    void attach(unsigned process, unsigned workers, unsigned) { cxlalloc_init_process(name.c_str(), -1, "shm", arena_bytes, workers, process); }
    uint64_t allocate(size_t size) {
        uint64_t offset;
        if (!cxlalloc_pointer_to_offset(cxlalloc_malloc(size), &offset)) std::abort();
        return offset;
    }
    void *address(uint64_t offset) { return cxlalloc_offset_to_pointer(offset); }
    void release(uint64_t offset, unsigned) { cxlalloc_free(address(offset)); }
    ~Allocator() {
        for (const auto &file : std::filesystem::directory_iterator("/dev/shm"))
            if (file.path().filename().string().find(name + "-") == 0)
                if (shm_unlink(("/" + file.path().filename().string()).c_str())) std::abort();
    }
};

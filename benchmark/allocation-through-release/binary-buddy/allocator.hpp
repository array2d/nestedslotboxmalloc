#include "buddy_alloc.h"

struct Allocator {
    unsigned char *body = shared(arena_bytes);
    size_t bytes = buddy_sizeof_alignment(arena_bytes, 8);
    buddy *pool = buddy_init_alignment(shared(bytes), body, arena_bytes, 8);
    pthread_mutex_t *lock = reinterpret_cast<pthread_mutex_t *>(shared(sizeof(pthread_mutex_t)));
    void attach(unsigned process, unsigned, unsigned) {
        if (process) return;
        pthread_mutexattr_t attributes;
        if (!pool || pthread_mutexattr_init(&attributes) ||
            pthread_mutexattr_setpshared(&attributes, PTHREAD_PROCESS_SHARED) ||
            pthread_mutex_init(lock, &attributes) || pthread_mutexattr_destroy(&attributes)) std::abort();
    }
    uint64_t allocate(size_t size) {
        if (pthread_mutex_lock(lock)) std::abort();
        void *memory = buddy_malloc(pool, size);
        if (pthread_mutex_unlock(lock) || !memory) std::abort();
        return static_cast<unsigned char *>(memory) - body;
    }
    void *address(uint64_t offset) { return body + offset; }
    void release(uint64_t offset, unsigned) {
        if (pthread_mutex_lock(lock)) std::abort();
        buddy_free(pool, address(offset));
        if (pthread_mutex_unlock(lock)) std::abort();
    }
    ~Allocator() { pthread_mutex_destroy(lock); }
};

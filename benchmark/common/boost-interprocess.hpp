#include <boost/interprocess/managed_external_buffer.hpp>

using namespace boost::interprocess;

template<class Algorithm>
struct BoostAllocator {
    basic_managed_external_buffer<char, Algorithm, iset_index> pool{create_only, shared(arena_bytes), arena_bytes};
    void attach(unsigned, unsigned, unsigned) {}
    uint64_t allocate(size_t size) { return pool.get_handle_from_address(pool.allocate(size)); }
    uint64_t try_allocate(size_t size) {
        auto *memory = pool.allocate(size, std::nothrow);
        return memory ? static_cast<uint64_t>(pool.get_handle_from_address(memory)) : UINT64_MAX;
    }
    void *address(uint64_t offset) { return pool.get_address_from_handle(offset); }
    void release(uint64_t offset, unsigned) { pool.deallocate(address(offset)); }
    ~BoostAllocator() { if (!pool.all_memory_deallocated()) std::abort(); }
};

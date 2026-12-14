#include <boost/interprocess/managed_external_buffer.hpp>
#include <boost/interprocess/mem_algo/simple_seq_fit.hpp>
#include <chrono>
#include <cstdio>
#include <sched.h>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "allocator.h"
#include "buddy_alloc.h"
#include "cxlalloc.h"
extern "C" {
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
}

using namespace boost::interprocess;
constexpr size_t arena_bytes = 128u << 20;
constexpr unsigned batch = 64, warmup = 4096, objects = 262144;

static unsigned char *shared(size_t bytes) {
    void *memory = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) std::abort();
    return static_cast<unsigned char *>(memory);
}

struct Nested {
    size_t bytes = nestedslotboxmalloc_metadata_size(4u << 20);
    void *head = shared(bytes);
    unsigned char *body = shared(arena_bytes);
    void attach(unsigned process, unsigned = 2) {
        if (!process && nestedslotboxmalloc_initialize(head, bytes, arena_bytes, NESTEDSLOTBOXMALLOC_SEPARATE))
            std::abort();
    }
    uint64_t allocate(size_t size) {
        uint64_t offset = nestedslotboxmalloc_allocate(head, size);
        if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) std::abort();
        return offset;
    }
    void *address(uint64_t offset) { return nestedslotboxmalloc_data_pointer(body, offset); }
    void release(uint64_t offset) { nestedslotboxmalloc_free(head, offset); }
    ~Nested() { nestedslotboxmalloc_destroy(head); }
};

struct Buddy {
    unsigned char *body = shared(arena_bytes);
    size_t bytes = buddy_sizeof_alignment(arena_bytes, 8);
    buddy *pool = buddy_init_alignment(shared(bytes), body, arena_bytes, 8);
    pthread_mutex_t *lock = reinterpret_cast<pthread_mutex_t *>(shared(sizeof(pthread_mutex_t)));
    void attach(unsigned process, unsigned = 2) {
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
    void release(uint64_t offset) {
        if (pthread_mutex_lock(lock)) std::abort();
        buddy_free(pool, address(offset));
        if (pthread_mutex_unlock(lock)) std::abort();
    }
    ~Buddy() { pthread_mutex_destroy(lock); }
};

template<class Algorithm>
struct Boost {
    basic_managed_external_buffer<char, Algorithm, iset_index> pool{create_only, shared(arena_bytes), arena_bytes};
    void attach(unsigned, unsigned = 2) {}
    uint64_t allocate(size_t size) { return pool.get_handle_from_address(pool.allocate(size)); }
    void *address(uint64_t offset) { return pool.get_address_from_handle(offset); }
    void release(uint64_t offset) { pool.deallocate(address(offset)); }
    ~Boost() { if (!pool.all_memory_deallocated()) std::abort(); }
};

struct Lightning {
    size_t bytes = (sizeof(LightningStoreHeader) / 4096 + 1) * 4096 + arena_bytes;
    char *body = reinterpret_cast<char *>(shared(bytes));
    LightningAllocator *pool;
    unsigned owner;
    void attach(unsigned process, unsigned = 2) {
        owner = process;
        std::string log = "/log-" + std::to_string(getpid());
        if (std::filesystem::exists("/dev/shm" + log)) std::abort();
        pool = new LightningAllocator(body, bytes);
        if (shm_unlink(log.c_str())) std::abort();
        if (!process) pool->Initialize(owner);
    }
    uint64_t allocate(size_t size) { return pool->Malloc(owner, size); }
    void *address(uint64_t offset) { return pool->OffsetToPointer(offset); }
    void release(uint64_t offset) { pool->Free(owner, offset); }
};

struct Cxlalloc {
    std::string name = "slotbox-" + std::to_string(getpid()) + "-" +
                       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    void attach(unsigned process, unsigned workers = 2) { cxlalloc_init_process(name.c_str(), -1, "shm", arena_bytes, workers, process); }
    uint64_t allocate(size_t size) {
        uint64_t offset;
        if (!cxlalloc_pointer_to_offset(cxlalloc_malloc(size), &offset)) std::abort();
        return offset;
    }
    void *address(uint64_t offset) { return cxlalloc_offset_to_pointer(offset); }
    void release(uint64_t offset) { cxlalloc_free(address(offset)); }
    ~Cxlalloc() {
        for (const auto &file : std::filesystem::directory_iterator("/dev/shm"))
            if (file.path().filename().string().find(name + "-") == 0)
                if (shm_unlink(("/" + file.path().filename().string()).c_str())) std::abort();
    }
};

template<class Value>
static void send(int channel, const Value &value) {
    if (write(channel, &value, sizeof(value)) != ssize_t(sizeof(value))) std::abort();
}

template<class Value>
static void receive(int channel, Value &value) {
    if (read(channel, &value, sizeof(value)) != ssize_t(sizeof(value))) std::abort();
}

template<class Allocator>
static long long transfer(size_t bytes, bool remote) {
    Allocator pool;
    int messages[2], replies[2];
    if (pipe(messages) || pipe(replies)) std::abort();
    uint64_t offsets[batch];
    unsigned char signal = 1;
    pid_t child = fork();
    if (child < 0) std::abort();
    cpu_set_t affinity;
    CPU_ZERO(&affinity);
    CPU_SET(child ? 0 : 1, &affinity);
    if (sched_setaffinity(0, sizeof(affinity), &affinity)) std::abort();
    if (!child) {
        close(messages[1]);
        close(replies[0]);
        receive(messages[0], signal);
        pool.attach(1);
        unsigned char *expected = new unsigned char[bytes];
        send(replies[1], signal);
        for (unsigned base = 0; base < warmup + objects; base += batch) {
            receive(messages[0], offsets);
            for (unsigned index = 0; index < batch; ++index) {
                std::memset(expected, base + index, bytes);
                if (std::memcmp(expected, pool.address(offsets[index]), bytes)) std::abort();
                if (remote) pool.release(offsets[index]);
            }
            send(replies[1], signal);
        }
        _exit(0);
    }
    close(messages[0]);
    close(replies[1]);
    pool.attach(0);
    send(messages[1], signal);
    receive(replies[0], signal);
    using Clock = std::chrono::steady_clock;
    Clock::time_point begin;
    for (unsigned base = 0; base < warmup + objects; base += batch) {
        if (base == warmup) begin = Clock::now();
        for (unsigned index = 0; index < batch; ++index) {
            offsets[index] = pool.allocate(bytes);
            std::memset(pool.address(offsets[index]), base + index, bytes);
        }
        send(messages[1], offsets);
        receive(replies[0], signal);
        if (!remote) for (auto offset : offsets) pool.release(offset);
    }
    auto elapsed = Clock::now() - begin;
    int status;
    if (waitpid(child, &status, 0) != child || status) std::abort();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
}

constexpr unsigned replacements = 262144, group_size = 16, trace_size = 8192;
constexpr long long sustained_window = 2000000000;

struct Measurement {
    long long elapsed;
    unsigned completed;
};

static long long nanoseconds() {
    using namespace std::chrono;
    return duration_cast<std::chrono::nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

template<class Allocator>
static Measurement replace(unsigned workers, unsigned positions, long long window) {
    Allocator pool;
    int ready[2], start[2], done[2], finish[2];
    if (pipe(ready) || pipe(start) || pipe(done) || pipe(finish)) std::abort();
    unsigned char signal = 1;
    unsigned live = positions / workers;
    for (unsigned worker = 0; worker < workers; ++worker) {
        pid_t child = fork();
        if (child < 0) std::abort();
        if (child) {
            receive(ready[0], signal);
            continue;
        }
        pool.attach(worker, workers);
        constexpr unsigned sizes[] = {8, 23, 64, 128, 256, 504, 505, 512, 513, 600, 1024, 2048, 4096};
        unsigned trace[trace_size], lengths[1024];
        uint64_t offsets[1024];
        unsigned char markers[1024];
        uint32_t seed = 123456789 + worker;
        for (auto &size : trace) {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            size = sizes[seed % 13];
        }
        auto place = [&](unsigned index, unsigned size, unsigned char marker) {
            lengths[index] = size;
            offsets[index] = pool.allocate(size);
            auto *memory = static_cast<unsigned char *>(pool.address(offsets[index]));
            memory[0] = memory[size - 1] = markers[index] = marker;
        };
        auto check = [&](unsigned index) {
            auto *memory = static_cast<unsigned char *>(pool.address(offsets[index]));
            if (memory[0] != markers[index] || memory[lengths[index] - 1] != markers[index]) std::abort();
        };
        for (unsigned index = 0; index < live; ++index) place(index, trace[index], worker * group_size + index);
        auto replace_group = [&](unsigned base) {
            unsigned first = base % live;
            for (unsigned index = first; index < first + group_size; ++index) check(index);
            for (unsigned index = first; index < first + group_size; ++index) pool.release(offsets[index]);
            for (unsigned index = 0; index < group_size; ++index)
                place(first + index, trace[(base + index) % trace_size], markers[first + index] + 1);
        };
        for (unsigned base = 0; base < trace_size; base += group_size) replace_group(base);
        send(ready[1], signal);
        long long deadline;
        receive(start[0], deadline);
        unsigned completed = 0;
        if (window) {
            do {
                for (unsigned index = 0; index < 1024; index += group_size) replace_group(completed + index);
                completed += 1024;
            } while (nanoseconds() < deadline);
        } else {
            for (; completed < replacements / workers; completed += group_size) replace_group(completed);
        }
        send(done[1], Measurement{nanoseconds(), completed});
        receive(finish[0], signal);
        for (unsigned index = 0; index < live; ++index) {
            check(index);
            pool.release(offsets[index]);
        }
        _exit(0);
    }
    unsigned char signals[16] = {};
    long long deadlines[16];
    unsigned completed = 0;
    long long begin = nanoseconds(), end = begin;
    for (unsigned index = 0; index < workers; ++index) deadlines[index] = begin + window;
    size_t length = workers * sizeof(*deadlines);
    if (write(start[1], deadlines, length) != ssize_t(length)) std::abort();
    for (unsigned index = 0; index < workers; ++index) {
        Measurement result;
        receive(done[0], result);
        if (result.elapsed > end) end = result.elapsed;
        completed += result.completed;
    }
    if (write(finish[1], signals, workers) != workers) std::abort();
    for (unsigned index = 0; index < workers; ++index) {
        int status;
        if (wait(&status) < 0 || status) std::abort();
    }
    return {end - begin, completed};
}

template<class Allocator>
static Measurement measure(unsigned workers, size_t bytes, bool remote, unsigned positions, long long window) {
    if (bytes) return {transfer<Allocator>(bytes, remote), objects};
    return replace<Allocator>(workers, positions, window);
}

int main(int count, char **arguments) {
    if (count != 5) return 2;
    std::string allocator = arguments[1];
    size_t bytes = std::stoul(arguments[2]);
    std::string owner = arguments[3];
    unsigned workers = 2;
    long long window = 0;
    unsigned positions = 0;
    if (owner == "worker" || owner == "sustained" || owner == "expanded") {
        if (owner != "worker") {
            if (bytes != 16) return 2;
            window = sustained_window;
        }
        positions = owner == "expanded" ? 16384 : 1024;
        owner = "worker";
        if (bytes != 1 && bytes != 2 && bytes != 4 && bytes != 8 && bytes != 16) return 2;
        workers = bytes;
        bytes = 0;
    } else if ((owner != "consumer" && owner != "producer") || !bytes || bytes > 4096) return 2;
    bool remote = owner == "consumer";
    Measurement result;
    if (allocator == "nestedslotboxmalloc") result = measure<Nested>(workers, bytes, remote, positions, window);
    else if (allocator == "binary_buddy") result = measure<Buddy>(workers, bytes, remote, positions, window);
    else if (allocator == "tree_best_fit") result = measure<Boost<rbtree_best_fit<mutex_family>>>(workers, bytes, remote, positions, window);
    else if (allocator == "sequential_fit") result = measure<Boost<simple_seq_fit<mutex_family>>>(workers, bytes, remote, positions, window);
    else if (allocator == "lightning") result = measure<Lightning>(workers, bytes, remote, positions, window);
    else if (allocator == "cxlalloc") result = measure<Cxlalloc>(workers, bytes, remote, positions, window);
    else return 2;
    std::printf("%s,%s,%u,%zu,%s,%u,%u,%u,%lld,%u,%lld\n", arguments[4], allocator.c_str(), workers, bytes,
                owner.c_str(), bytes ? batch : group_size, bytes ? warmup : trace_size,
                result.completed, result.elapsed, positions, window);
}

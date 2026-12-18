/*
 *  miaobyte.ai@gmail.com 信任传播签名 2026/12/15 信任度：最高
 * Nested Slot Boxes
 *
 * 1. We aim to set the performance standard for shared-memory allocation.
 *    We want high throughput under contention, low allocation and release
 *    latency, and as much memory as possible available for application data.
 *
 * 2. We judge performance across processes. One process can allocate an object,
 *    another can free it, and a third can reuse the space without either of
 *    the first two having to run again.
 *
 * 3. We never trade shared capacity for single-process speed. No process or
 *    thread may own a private allocation region or a private cache of free space.
 *
 * 4. Independent allocations and releases should proceed concurrently.
 *    Object offsets must remain stable across processes until release.
 *    The application alone controls its data and the lifetime of each object.
 *
 * 5. Our goal is to keep Nested Slot Boxes a pure allocation algorithm.
 *    It runs only when called, with no resident threads or background
 *    maintenance. It never compacts memory or moves live objects.
 *
 * 6. We want the same algorithm to allocate space in a large fixed-size
 *    file or on a large fixed-size block device.
 *    We want the same algorithm to manage physical memory on bare metal
 *    without an operating system.
 */

#ifndef NESTEDSLOTBOXMALLOC_H
#define NESTEDSLOTBOXMALLOC_H

#include <stdint.h>
#include <stddef.h>

#ifndef NESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE
#define NESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE int32_t
#endif

#ifndef NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE
#define NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE 64
#endif

#if NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE < 16 || NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE > 1024 || \
    (NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE & (NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE - 1))
#error "NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE must be a power of two from 16 to 1024"
#endif

#define NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX (unsigned)__builtin_ctz(NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE)
#define NESTEDSLOTBOXMALLOC_SLOT_INDEX_MASK (NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE - 1)
#define NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS NESTEDSLOTBOXMALLOC_SLOT_INDEX_MASK
#define NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE UINT64_MAX

typedef enum {
    NESTEDSLOTBOXMALLOC_SEPARATE,
    NESTEDSLOTBOXMALLOC_CONTIGUOUS
} nestedslotboxmalloc_layout;

typedef enum {
    NESTEDSLOTBOXMALLOC_BIN_PACKING,
    NESTEDSLOTBOXMALLOC_SPREAD,
    NESTEDSLOTBOXMALLOC_FIRST_FIT,
    NESTEDSLOTBOXMALLOC_SIBLING_BEST_FIT,
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
    NESTEDSLOTBOXMALLOC_LIVE_WEIGHTED_FIT,
#endif
    NESTEDSLOTBOXMALLOC_PLACEMENT_COUNT
} nestedslotboxmalloc_placement;

int nestedslotboxmalloc_initialize(void *memory, size_t memory_size, size_t body_size,
                                   nestedslotboxmalloc_layout layout, nestedslotboxmalloc_placement placement);
void nestedslotboxmalloc_destroy(void *head_memory);
uint64_t nestedslotboxmalloc_allocate(void *head_memory, size_t size);
void nestedslotboxmalloc_free(void *head_memory, uint64_t object_offset);
uint64_t nestedslotboxmalloc_allocated_size(void *head_memory, uint64_t object_offset);
void *nestedslotboxmalloc_data_pointer(void *body, uint64_t object_offset);
size_t nestedslotboxmalloc_metadata_size(size_t node_pool_size);
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
uint64_t nestedslotboxmalloc_live_count(const void *head_memory, unsigned level, unsigned slots);
#endif

#ifdef NESTEDSLOTBOXMALLOC_IMPLEMENTATION

#include <blockmalloc/blockmalloc.h>
#include <blockmalloc/lock.h>
#include <stdbool.h>
#include <limits.h>
#include <stdatomic.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <string.h>

/*
 *  miaobyte.ai@gmail.com 信任传播签名 2026/12/15 信任度：最高
 * 关于锁，nsb只使用blockmalloc中提供实现的锁；
*/

typedef NESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE nestedslotboxmalloc_record_index;
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
#define NESTEDSLOTBOXMALLOC_SIGNATURE _Generic((nestedslotboxmalloc_record_index)0, \
    int32_t: "nestedslotbox:live4", int64_t: "nestedslotbox:live8")
#else
#define NESTEDSLOTBOXMALLOC_SIGNATURE _Generic((nestedslotboxmalloc_record_index)0, \
    int32_t: "nestedslotbox:lock4", int64_t: "nestedslotbox:lock8")
#endif

#if NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE == 16
typedef uint16_t nestedslotboxmalloc_word;
#elif NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE == 32
typedef uint32_t nestedslotboxmalloc_word;
#else
typedef uint64_t nestedslotboxmalloc_word;
#endif

enum {
    NESTEDSLOTBOXMALLOC_MAXIMUM_LEVEL = (sizeof(size_t) * CHAR_BIT - 4) / NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX,
    NESTEDSLOTBOXMALLOC_SLOTS_PER_GROUP = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE <= 128 ?
        1 : NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE / 128,
    NESTEDSLOTBOXMALLOC_WORDS = (NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE + 63) / 64,
    NESTEDSLOTBOXMALLOC_INDEX_BYTES = sizeof(nestedslotboxmalloc_record_index),
    NESTEDSLOTBOXMALLOC_INLINE_LEAVES = NESTEDSLOTBOXMALLOC_INDEX_BYTES *
        (NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE < 64 ? NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE : 64) / 16,
    NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE = 4 * (NESTEDSLOTBOXMALLOC_INDEX_BYTES + 2),
    NESTEDSLOTBOXMALLOC_LEAF_PAGES =
        (NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE - NESTEDSLOTBOXMALLOC_INLINE_LEAVES +
         NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE - 1) / NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE,
    NESTEDSLOTBOXMALLOC_ACCESS_COUNT = 32,
    NESTEDSLOTBOXMALLOC_FRAGMENTED = UINT8_MAX
};

typedef _Atomic nestedslotboxmalloc_word nestedslotboxmalloc_bitmap[NESTEDSLOTBOXMALLOC_WORDS];

static inline uint64_t nestedslotboxmalloc_bit(unsigned slot) {
    return UINT64_C(1) << (slot % 64);
}

static inline uint64_t nestedslotboxmalloc_low_bits(unsigned count) {
    return count ? UINT64_MAX >> (64 - count) : 0;
}

static inline bool nestedslotboxmalloc_all_free(const nestedslotboxmalloc_bitmap available) {
    for (unsigned word = 0; word < NESTEDSLOTBOXMALLOC_WORDS; ++word)
        if (atomic_load_explicit(&available[word], memory_order_relaxed) != (nestedslotboxmalloc_word)UINT64_MAX)
            return false;
    return true;
}

typedef struct {
    uint8_t level;
    uint16_t multiple;
} nestedslotboxmalloc_usage;

static inline uint64_t nestedslotboxmalloc_slot_offset(uint8_t level, unsigned slot) {
    return (uint64_t)slot << ((level - 1) * NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX + 3);
}

static inline nestedslotboxmalloc_usage nestedslotboxmalloc_round_request(uint64_t slot_count) {
    nestedslotboxmalloc_usage usage = {0, 0};
    if (slot_count == 0) return usage;
    if (slot_count <= NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS) { usage.level = 1; usage.multiple = (uint16_t)slot_count; return usage; }
    uint64_t minimum_slot_width = slot_count / NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS + (slot_count % NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS != 0);
    uint32_t exponent = (uint32_t)((64 - __builtin_clzll(minimum_slot_width - 1) + NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX - 1) / NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX);
    uint32_t shift = exponent * NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX;
    usage.level = (uint8_t)(exponent + 1);
    usage.multiple = (uint16_t)((slot_count >> shift) + ((slot_count & ((1ULL << shift) - 1)) != 0));
    return usage;
}

typedef struct {
    nestedslotboxmalloc_bitmap free_mask;
    nestedslotboxmalloc_bitmap starts_and_lock;
} nestedslotboxmalloc_slots;

typedef union {
    struct {
        nestedslotboxmalloc_slots slots;
        nestedslotboxmalloc_bitmap child_mask;
        uint8_t level;
        union {
            nestedslotboxmalloc_record_index children[NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE];
            struct {
                nestedslotboxmalloc_record_index leaf_pages[NESTEDSLOTBOXMALLOC_LEAF_PAGES];
                nestedslotboxmalloc_slots inline_leaves[NESTEDSLOTBOXMALLOC_INLINE_LEAVES];
            };
        };
        nestedslotboxmalloc_bitmap open_children;
        _Atomic uint8_t child_run_bound[NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE];
        nestedslotboxmalloc_bitmap large_object_leaves;
    };
    nestedslotboxmalloc_slots leaves[NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE];
} nestedslotboxmalloc_node;

_Static_assert(__atomic_always_lock_free(8, 0) && __atomic_always_lock_free(1, 0), "shared offsets and leaf bounds must be lock-free");
_Static_assert(NESTEDSLOTBOXMALLOC_ACCESS_COUNT == 32 && __atomic_always_lock_free(4, 0),
               "one lock-free 32-bit mask covers all shared access records");
_Static_assert(__atomic_always_lock_free(sizeof(nestedslotboxmalloc_word), 0), "bitmap words must be lock-free");
_Static_assert(sizeof(nestedslotboxmalloc_node) == (NESTEDSLOTBOXMALLOC_INDEX_BYTES + 2) * NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, "one record per leaf page");
_Static_assert(sizeof(nestedslotboxmalloc_slots) * 4 == NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, "two bits per slot");

typedef union {
    struct {
        blockmalloc_mutex lock;
        uint64_t search_offsets[NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX];
        _Atomic uint64_t changes;
        _Atomic uint64_t protected_offset;
    };
    uint8_t cache_lines[(sizeof(blockmalloc_mutex) +
        (NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX + 2) * sizeof(uint64_t) + 63) / 64][64];
} nestedslotboxmalloc_access;

typedef struct {
    uint8_t signature[sizeof(NESTEDSLOTBOXMALLOC_SIGNATURE)];
    uint16_t slots_per_node;
    uint8_t placement;
    blockmalloc_mutex pool_lock;
    nestedslotboxmalloc_access access[NESTEDSLOTBOXMALLOC_ACCESS_COUNT];
    _Atomic uint32_t failed;
    _Atomic uint32_t registered_accesses;
    uint64_t body_size;
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
    _Atomic uint64_t live_objects[NESTEDSLOTBOXMALLOC_MAXIMUM_LEVEL][NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS];
#endif
    blocks_meta_t node_pool;
} nestedslotboxmalloc_head;

typedef struct {
    nestedslotboxmalloc_head *head;
    uint8_t *pool;
    nestedslotboxmalloc_node *nodes;
    nestedslotboxmalloc_access *access;
    bool contended;
    const uint64_t *run_loss;
} nestedslotboxmalloc_context;

static inline nestedslotboxmalloc_context nestedslotboxmalloc_tree(nestedslotboxmalloc_head *head) {
    uint8_t *pool = (uint8_t *)(head + 1);
    return (nestedslotboxmalloc_context){head, pool,
        (nestedslotboxmalloc_node *)(pool + block_payload_offset(&head->node_pool, 0)), NULL, false, NULL};
}

static inline nestedslotboxmalloc_access *nestedslotboxmalloc_enter(nestedslotboxmalloc_head *head) {
#ifdef __linux__
    extern int sched_getcpu(void);
    unsigned group = (unsigned)sched_getcpu() % NESTEDSLOTBOXMALLOC_ACCESS_COUNT;
#else
    uintptr_t thread = (uintptr_t)pthread_self();
    unsigned group = ((unsigned)getpid() + (thread >> 12) + (thread >> 23)) % NESTEDSLOTBOXMALLOC_ACCESS_COUNT;
#endif
    unsigned attempt = 0;
    while (!blockmalloc_mutex_try_lock(&head->access[group].lock, &head->failed)) {
        group = (group + 1) % NESTEDSLOTBOXMALLOC_ACCESS_COUNT;
        if (++attempt == NESTEDSLOTBOXMALLOC_ACCESS_COUNT) {
            blockmalloc_mutex_lock(&head->access[group].lock, &head->failed);
            break;
        }
    }
    uint32_t bit = UINT32_C(1) << group;
    if (!(atomic_load_explicit(&head->registered_accesses, memory_order_relaxed) & bit))
        atomic_fetch_or_explicit(&head->registered_accesses, bit, memory_order_seq_cst);
    return &head->access[group];
}

static inline void nestedslotboxmalloc_check_owners(void *memory) {
    nestedslotboxmalloc_head *head = memory;
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index) {
        blockmalloc_mutex *lock = &head->access[index].lock;
        if (blockmalloc_mutex_try_lock(lock, &head->failed)) blockmalloc_mutex_unlock(lock);
    }
}

static inline int nestedslotboxmalloc_find_free_run(uint64_t free_mask, int required_length) {
    uint64_t candidates = free_mask;
    int length = 1;
    while (length * 2 <= required_length) { candidates &= (candidates >> length); length *= 2; }
    if (length < required_length) candidates &= (candidates >> (required_length - length));
    return candidates ? (63 - __builtin_clzll(candidates)) : -1;
}

static inline int nestedslotboxmalloc_find_slot_run(const nestedslotboxmalloc_slots *slots, unsigned length) {
    unsigned following = 0;
    for (unsigned word = NESTEDSLOTBOXMALLOC_WORDS; word-- > 0;) {
        uint64_t available = atomic_load_explicit(&slots->free_mask[word], memory_order_relaxed);
        if (NESTEDSLOTBOXMALLOC_WORDS == 1) return nestedslotboxmalloc_find_free_run(available, length);
        if (!available) {
            following = 0;
            continue;
        }
        if (available == UINT64_MAX) {
            following += 64;
            if (following >= length) return word * 64 + following - length;
            continue;
        }
        if (following + __builtin_clzll(~available) >= length)
            return word * 64 + 64 + following - length;
        if (length <= 64) {
            int start = nestedslotboxmalloc_find_free_run(available, length);
            if (start >= 0) return word * 64 + start;
        }
        following = __builtin_ctzll(~available);
    }
    return -1;
}

typedef struct {
    unsigned length;
    int start;
    unsigned longest_remaining;
} nestedslotboxmalloc_fit;

static inline bool nestedslotboxmalloc_prefer_run(const uint64_t *loss, unsigned candidate, unsigned current) {
    if (loss && loss[candidate] != loss[current]) return loss[candidate] < loss[current];
    return candidate < current;
}

static inline nestedslotboxmalloc_fit nestedslotboxmalloc_best_run(const nestedslotboxmalloc_slots *slots,
        unsigned required, const uint64_t *loss) {
    nestedslotboxmalloc_fit best = {NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE + 1, -1, 0};
    unsigned begin = 0;
    for (unsigned word = 0; word <= NESTEDSLOTBOXMALLOC_WORDS; ++word) {
        uint64_t available = word == NESTEDSLOTBOXMALLOC_WORDS ? 0 :
            atomic_load_explicit(&slots->free_mask[word], memory_order_relaxed);
        while (available != UINT64_MAX) {
            unsigned end = word * 64 + __builtin_ctzll(~available);
            unsigned length = end - begin;
            if (length >= required && !nestedslotboxmalloc_prefer_run(loss, best.length, length)) {
                unsigned remaining = length - required;
                if (best.start >= 0 && best.length > remaining) remaining = best.length;
                best.length = length;
                best.start = (int)(end - required);
                length = remaining;
            }
            if (length > best.longest_remaining) best.longest_remaining = length;
            available &= available + 1;
            if (!available) {
                begin = (word + 1) * 64;
                break;
            }
            unsigned next = __builtin_ctzll(available);
            begin = word * 64 + next;
            available |= nestedslotboxmalloc_low_bits(next);
        }
    }
    return best;
}

static inline uint64_t nestedslotboxmalloc_change_run(nestedslotboxmalloc_slots *slots, uint64_t starts,
        unsigned start, unsigned length, bool release) {
    uint64_t bit = nestedslotboxmalloc_bit(start);
    unsigned word = start / 64;
    if (NESTEDSLOTBOXMALLOC_WORDS == 1 || word == 0) {
        starts = release ? starts & ~bit : starts | bit;
    } else {
        uint64_t current = atomic_load_explicit(&slots->starts_and_lock[word], memory_order_relaxed);
        atomic_store_explicit(&slots->starts_and_lock[word], release ? current & ~bit : current | bit, memory_order_relaxed);
    }
    while (length) {
        unsigned count = NESTEDSLOTBOXMALLOC_WORDS == 1 ? length : 64 - start % 64;
        if (count > length) count = length;
        uint64_t mask = nestedslotboxmalloc_low_bits(count) << (start % 64);
        uint64_t available = atomic_load_explicit(&slots->free_mask[word], memory_order_relaxed);
        atomic_store_explicit(&slots->free_mask[word], release ? available | mask : available & ~mask, memory_order_relaxed);
        start += count;
        length -= count;
        ++word;
    }
    return starts;
}

static inline uint64_t nestedslotboxmalloc_first_allocation(nestedslotboxmalloc_slots *slots,
        nestedslotboxmalloc_usage usage) {
    unsigned start = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE - usage.multiple;
    for (unsigned word = 0; word < NESTEDSLOTBOXMALLOC_WORDS; ++word) {
        unsigned count = start > word * 64 ? start - word * 64 : 0;
        atomic_init(&slots->free_mask[word], nestedslotboxmalloc_low_bits(count < 64 ? count : 64));
        atomic_init(&slots->starts_and_lock[word], word == start / 64 ? nestedslotboxmalloc_bit(start) : 0);
    }
    return nestedslotboxmalloc_slot_offset(usage.level, start);
}

static inline void nestedslotboxmalloc_initialize_node(nestedslotboxmalloc_node *box, uint8_t level) {
    box->level = level;
    for (unsigned word = 0; word < NESTEDSLOTBOXMALLOC_WORDS; ++word) {
        atomic_init(&box->slots.free_mask[word], (nestedslotboxmalloc_word)UINT64_MAX);
        atomic_init(&box->slots.starts_and_lock[word], 0);
        atomic_init(&box->child_mask[word], 0);
        atomic_init(&box->open_children[word], 0);
        atomic_init(&box->large_object_leaves[word], 0);
    }
    if (level == 2)
        for (unsigned page = 0; page < NESTEDSLOTBOXMALLOC_LEAF_PAGES; ++page) box->leaf_pages[page] = -1;
}

static inline nestedslotboxmalloc_slots *nestedslotboxmalloc_select_slots(
        const nestedslotboxmalloc_context *context, nestedslotboxmalloc_node *box, unsigned leaf) {
    if (leaf < NESTEDSLOTBOXMALLOC_INLINE_LEAVES) return &box->inline_leaves[leaf];
    unsigned index = leaf - NESTEDSLOTBOXMALLOC_INLINE_LEAVES;
    nestedslotboxmalloc_record_index page = box->leaf_pages[index / NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE];
    return &context->nodes[page].leaves[index % NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE];
}

static inline unsigned nestedslotboxmalloc_next_candidate(const nestedslotboxmalloc_bitmap bitmap,
        const nestedslotboxmalloc_bitmap excluded,
        unsigned first, unsigned limit, memory_order order) {
    while (first < limit) {
        uint64_t available = atomic_load_explicit(&bitmap[first / 64], order) & (UINT64_MAX << (first % 64));
        if (excluded) available &= ~atomic_load_explicit(&excluded[first / 64], memory_order_relaxed);
        if (available) {
            unsigned slot = first / 64 * 64 + __builtin_ctzll(available);
            return slot < limit ? slot : limit;
        }
        first = first / 64 * 64 + 64;
    }
    return limit;
}

static inline unsigned nestedslotboxmalloc_next_slot(const nestedslotboxmalloc_bitmap bitmap,
        unsigned first, unsigned limit, memory_order order) {
    return nestedslotboxmalloc_next_candidate(bitmap, NULL, first, limit, order);
}

static inline bool nestedslotboxmalloc_try_candidate(nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_slots *slots, uint64_t *starts) {
    if (blockmalloc_bit_try_lock(slots->starts_and_lock, starts)) return true;
    context->contended = true;
    return false;
}

static inline uint8_t nestedslotboxmalloc_prefix_groups(unsigned length) {
    return (length + NESTEDSLOTBOXMALLOC_SLOTS_PER_GROUP - 1) / NESTEDSLOTBOXMALLOC_SLOTS_PER_GROUP;
}

static inline int nestedslotboxmalloc_select_free_run(nestedslotboxmalloc_slots *slots, unsigned length,
        _Atomic uint8_t *prefix) {
    unsigned groups = prefix ? atomic_load_explicit(prefix, memory_order_relaxed) : NESTEDSLOTBOXMALLOC_FRAGMENTED;
    if (groups == NESTEDSLOTBOXMALLOC_FRAGMENTED)
        return nestedslotboxmalloc_find_slot_run(slots, length);
    if (!groups) return -1;
    unsigned word = (groups * NESTEDSLOTBOXMALLOC_SLOTS_PER_GROUP - 1) / 64;
    uint64_t available = atomic_load_explicit(&slots->free_mask[word], memory_order_relaxed);
    unsigned end = word * 64 + __builtin_popcountll(available);
    if (end < length) return -1;
    unsigned start = end - length;
    if (NESTEDSLOTBOXMALLOC_WORDS > 1 || start < length)
        atomic_store_explicit(prefix, nestedslotboxmalloc_prefix_groups(start), memory_order_relaxed);
    return start;
}

static inline int nestedslotboxmalloc_claim_shared_run(nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_slots *slots, unsigned length, _Atomic uint8_t *bound,
        const nestedslotboxmalloc_bitmap children) {
    bool best_fit = context->head->placement >= NESTEDSLOTBOXMALLOC_SIBLING_BEST_FIT;
    _Atomic uint8_t *prefix = best_fit ? NULL : bound;
    if ((!prefix || atomic_load_explicit(prefix, memory_order_relaxed) == NESTEDSLOTBOXMALLOC_FRAGMENTED) &&
        nestedslotboxmalloc_find_slot_run(slots, length) < 0) return -1;
    uint64_t starts;
    if (!nestedslotboxmalloc_try_candidate(context, slots, &starts)) return -1;
    int start = -1;
    if (slots != &context->nodes->slots && nestedslotboxmalloc_all_free(slots->free_mask))
        context->contended = true;
    else {
        if (best_fit) {
            nestedslotboxmalloc_fit fit = nestedslotboxmalloc_best_run(slots, length, context->run_loss);
            start = fit.start;
            unsigned count = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
            if (bound && (!children || nestedslotboxmalloc_next_slot(children, 0, count, memory_order_relaxed) == count))
                atomic_store_explicit(bound, nestedslotboxmalloc_prefix_groups(fit.longest_remaining), memory_order_relaxed);
        } else {
            start = nestedslotboxmalloc_select_free_run(slots, length, prefix);
        }
        if (start >= 0) starts = nestedslotboxmalloc_change_run(slots, starts, start, length, false);
    }
    blockmalloc_bit_unlock(slots->starts_and_lock, starts);
    return start;
}

static inline nestedslotboxmalloc_record_index nestedslotboxmalloc_allocate_record(const nestedslotboxmalloc_context *context) {
    nestedslotboxmalloc_head *head = context->head;
    blockmalloc_mutex_lock(&head->pool_lock, &head->failed);
    nestedslotboxmalloc_record_index index = (nestedslotboxmalloc_record_index)blocks_alloc(&head->node_pool, context->pool);
    blockmalloc_mutex_unlock(&head->pool_lock);
    return index;
}

static inline void nestedslotboxmalloc_return_record(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_record_index index) {
    blockmalloc_mutex_lock(&context->head->pool_lock, &context->head->failed);
    blocks_free(&context->head->node_pool, context->pool, index);
    blockmalloc_mutex_unlock(&context->head->pool_lock);
}

static inline unsigned nestedslotboxmalloc_reserve_leaf(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box, unsigned slot) {
    while (slot >= NESTEDSLOTBOXMALLOC_INLINE_LEAVES && slot < NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE) {
        unsigned page = (slot - NESTEDSLOTBOXMALLOC_INLINE_LEAVES) / NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE;
        if (box->leaf_pages[page] < 0)
            box->leaf_pages[page] = nestedslotboxmalloc_allocate_record(context);
        if (box->leaf_pages[page] >= 0) break;
        unsigned next = NESTEDSLOTBOXMALLOC_INLINE_LEAVES + (page + 1) * NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE;
        slot = nestedslotboxmalloc_next_slot(box->slots.free_mask, next,
                                            NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, memory_order_relaxed);
    }
    return slot;
}

static inline void nestedslotboxmalloc_mark_large_object(nestedslotboxmalloc_node *parent, unsigned slot, unsigned length) {
    if (length > NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE / 2)
        atomic_fetch_or_explicit(&parent->large_object_leaves[slot / 64], nestedslotboxmalloc_bit(slot), memory_order_relaxed);
}

static inline void nestedslotboxmalloc_publish_child(nestedslotboxmalloc_node *parent, unsigned slot) {
    unsigned word = slot / 64;
    uint64_t bit = nestedslotboxmalloc_bit(slot);
    uint64_t available = atomic_load_explicit(&parent->slots.free_mask[word], memory_order_relaxed);
    atomic_store_explicit(&parent->slots.free_mask[word], available & ~bit, memory_order_relaxed);
    uint64_t children = atomic_load_explicit(&parent->child_mask[word], memory_order_relaxed);
    atomic_store_explicit(&parent->child_mask[word], children | bit, memory_order_relaxed);
    atomic_fetch_or_explicit(&parent->open_children[word], bit, memory_order_seq_cst);
}

static inline uint64_t nestedslotboxmalloc_construct_child(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *parent, unsigned slot, nestedslotboxmalloc_usage usage) {
    uint64_t offset;
    if (parent->level == 2) {
        slot = nestedslotboxmalloc_reserve_leaf(context, parent, slot);
        if (slot == NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE) return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
        offset = nestedslotboxmalloc_first_allocation(nestedslotboxmalloc_select_slots(context, parent, slot), usage);
        nestedslotboxmalloc_mark_large_object(parent, slot, usage.multiple);
    } else {
        nestedslotboxmalloc_record_index index = nestedslotboxmalloc_allocate_record(context);
        if (index < 0) return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
        nestedslotboxmalloc_node *child = &context->nodes[index];
        nestedslotboxmalloc_initialize_node(child, parent->level - 1);
        offset = child->level == usage.level ?
            nestedslotboxmalloc_first_allocation(&child->slots, usage) :
            nestedslotboxmalloc_construct_child(context, child, 0, usage);
        if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) {
            nestedslotboxmalloc_return_record(context, index);
            return offset;
        }
        parent->children[slot] = index;
    }
    if (parent->level == 2 || context->head->placement >= NESTEDSLOTBOXMALLOC_SIBLING_BEST_FIT)
        atomic_store_explicit(&parent->child_run_bound[slot], parent->level == usage.level + 1 ?
            nestedslotboxmalloc_prefix_groups(NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE - usage.multiple) :
            NESTEDSLOTBOXMALLOC_FRAGMENTED, memory_order_relaxed);
    nestedslotboxmalloc_publish_child(parent, slot);
    return nestedslotboxmalloc_slot_offset(parent->level, slot) + offset;
}

static inline uint64_t nestedslotboxmalloc_create_child(nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *parent, nestedslotboxmalloc_usage usage) {
    uint64_t starts;
    if (!nestedslotboxmalloc_try_candidate(context, &parent->slots, &starts))
        return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    unsigned slot = nestedslotboxmalloc_next_slot(parent->slots.free_mask, 0,
                                                  NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, memory_order_relaxed);
    uint64_t offset = NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    if (slot == NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE ||
        (parent != context->nodes && nestedslotboxmalloc_all_free(parent->slots.free_mask)))
        context->contended = true;
    else
        offset = nestedslotboxmalloc_construct_child(context, parent, slot, usage);
    blockmalloc_bit_unlock(parent->slots.starts_and_lock, starts);
    return offset;
}

static inline unsigned nestedslotboxmalloc_search_group(unsigned length) {
    return sizeof(unsigned) * CHAR_BIT - 1 - __builtin_clz(length);
}

static inline void nestedslotboxmalloc_record_change(nestedslotboxmalloc_access *access) {
    uint64_t previous = atomic_load_explicit(&access->changes, memory_order_relaxed);
    atomic_store_explicit(&access->changes, previous + 1, memory_order_release);
}

static inline uint64_t nestedslotboxmalloc_count_changes(const nestedslotboxmalloc_head *head) {
    uint64_t count = 0;
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
        count += atomic_load_explicit(&head->access[index].changes, memory_order_acquire);
    return count;
}

static inline void nestedslotboxmalloc_protect(nestedslotboxmalloc_access *access, uint64_t offset) {
    atomic_store_explicit(&access->protected_offset, offset, memory_order_seq_cst);
}

static inline void nestedslotboxmalloc_leave(nestedslotboxmalloc_access *access) {
    atomic_store_explicit(&access->protected_offset, UINT64_MAX, memory_order_release);
    blockmalloc_mutex_unlock(&access->lock);
}

static inline void nestedslotboxmalloc_close_child(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *parent, unsigned slot, uint64_t offset) {
    uint64_t width = nestedslotboxmalloc_slot_offset(parent->level, 1);
    uint64_t base = offset & ~(width - 1);
    atomic_fetch_and_explicit(&parent->open_children[slot / 64], ~nestedslotboxmalloc_bit(slot), memory_order_seq_cst);
    uint32_t readers = atomic_load_explicit(&context->head->registered_accesses, memory_order_seq_cst);
    readers &= ~(UINT32_C(1) << (context->access - context->head->access));
    while (readers) {
        nestedslotboxmalloc_access *reader = &context->head->access[__builtin_ctz(readers)];
        readers &= readers - 1;
        for (unsigned attempt = 1;; ++attempt) {
            uint64_t position = atomic_load_explicit(&reader->protected_offset, memory_order_seq_cst);
            if (position - base >= width) break;
            blockmalloc_lock_wait(attempt, nestedslotboxmalloc_check_owners, context->head);
        }
    }
}

static inline bool nestedslotboxmalloc_detach_child(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *parent, unsigned slot) {
    uint64_t starts = blockmalloc_bit_lock(parent->slots.starts_and_lock, nestedslotboxmalloc_check_owners, context->head);
    unsigned word = slot / 64;
    uint64_t bit = nestedslotboxmalloc_bit(slot);
    uint64_t children = atomic_load_explicit(&parent->child_mask[word], memory_order_relaxed) & ~bit;
    atomic_store_explicit(&parent->child_mask[word], children, memory_order_relaxed);
    if (parent->level > 2) {
        nestedslotboxmalloc_return_record(context, parent->children[slot]);
    } else if (slot >= NESTEDSLOTBOXMALLOC_INLINE_LEAVES) {
        unsigned page = (slot - NESTEDSLOTBOXMALLOC_INLINE_LEAVES) / NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE;
        unsigned first = NESTEDSLOTBOXMALLOC_INLINE_LEAVES + page * NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE;
        unsigned limit = first + NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE;
        if (limit > NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE) limit = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
        if (nestedslotboxmalloc_next_slot(parent->child_mask, first, limit, memory_order_relaxed) == limit) {
            nestedslotboxmalloc_return_record(context, parent->leaf_pages[page]);
            parent->leaf_pages[page] = -1;
        }
    }
    uint64_t available = atomic_load_explicit(&parent->slots.free_mask[word], memory_order_relaxed) | bit;
    atomic_store_explicit(&parent->slots.free_mask[word], available, memory_order_relaxed);
    bool empty = nestedslotboxmalloc_all_free(parent->slots.free_mask);
    blockmalloc_bit_unlock(parent->slots.starts_and_lock, starts);
    return empty;
}

static inline unsigned nestedslotboxmalloc_slot_index(unsigned level, uint64_t offset) {
    return (offset >> ((level - 1) * NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX + 3)) &
           NESTEDSLOTBOXMALLOC_SLOT_INDEX_MASK;
}

static inline bool nestedslotboxmalloc_child_transition(const nestedslotboxmalloc_node *box) {
    for (unsigned word = 0; word < NESTEDSLOTBOXMALLOC_WORDS; ++word)
        if (atomic_load_explicit(&box->child_mask[word], memory_order_relaxed) !=
            atomic_load_explicit(&box->open_children[word], memory_order_relaxed)) return true;
    return false;
}

static inline bool nestedslotboxmalloc_enter_open_child(nestedslotboxmalloc_context *context,
        const nestedslotboxmalloc_node *parent, unsigned slot, unsigned preferred, uint64_t child_base,
        uint8_t minimum_groups) {
    if (parent->level == 2 &&
        atomic_load_explicit(&parent->child_run_bound[slot], memory_order_relaxed) < minimum_groups) return false;
    if (slot == preferred) return true;
    nestedslotboxmalloc_protect(context->access, child_base);
    if (atomic_load_explicit(&parent->open_children[slot / 64], memory_order_seq_cst) &
        nestedslotboxmalloc_bit(slot)) return true;
    context->contended = true;
    return false;
}

static inline unsigned nestedslotboxmalloc_best_child(nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *parent, uint64_t base, unsigned length, uint8_t minimum,
        const nestedslotboxmalloc_bitmap excluded) {
    const unsigned count = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    unsigned chosen = count, preferred_length = count + 1;
    for (unsigned first = 0; first < count;) {
        unsigned slot = nestedslotboxmalloc_next_candidate(parent->open_children, excluded, first, count,
                                                            memory_order_seq_cst);
        if (slot == count) break;
        first = slot + 1;
        if (parent->level > 2 &&
            atomic_load_explicit(&parent->child_run_bound[slot], memory_order_relaxed) < minimum) continue;
        uint64_t offset = base + nestedslotboxmalloc_slot_offset(parent->level, slot);
        if (!nestedslotboxmalloc_enter_open_child(context, parent, slot, count, offset, minimum)) continue;
        nestedslotboxmalloc_node *child = parent->level == 2 ? NULL : &context->nodes[parent->children[slot]];
        nestedslotboxmalloc_slots *slots = child ? &child->slots : nestedslotboxmalloc_select_slots(context, parent, slot);
        unsigned candidate = nestedslotboxmalloc_best_run(slots, length, context->run_loss).length;
        if (candidate > count && child && nestedslotboxmalloc_child_transition(child)) context->contended = true;
        if (nestedslotboxmalloc_prefer_run(context->run_loss, candidate, preferred_length)) {
            chosen = slot;
            preferred_length = candidate;
            if (candidate == length) break;
        }
    }
    return chosen;
}

static inline uint64_t nestedslotboxmalloc_find_allocation(nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box, uint64_t base, nestedslotboxmalloc_usage usage, uint64_t hint,
        _Atomic uint8_t *bound) {
    if (box->level == usage.level) {
        int start = nestedslotboxmalloc_claim_shared_run(context, &box->slots, usage.multiple, bound, box->child_mask);
        if (start >= 0) return nestedslotboxmalloc_slot_offset(usage.level, start);
        if (nestedslotboxmalloc_child_transition(box)) context->contended = true;
        return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    }
    unsigned preferred = nestedslotboxmalloc_slot_index(box->level, hint);
    uint8_t minimum = nestedslotboxmalloc_prefix_groups(usage.multiple);
    const _Atomic nestedslotboxmalloc_word *excluded = box->level == 2 &&
        usage.multiple > NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE / 2 ? box->large_object_leaves : NULL;
    if (box->level == usage.level + 1 && context->head->placement >= NESTEDSLOTBOXMALLOC_SIBLING_BEST_FIT) {
        preferred = nestedslotboxmalloc_best_child(context, box, base, usage.multiple, minimum, excluded);
        if (preferred < NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE) {
            hint = base + nestedslotboxmalloc_slot_offset(box->level, preferred);
            nestedslotboxmalloc_protect(context->access, hint);
        }
    }
    unsigned first = preferred, limit = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    for (;;) {
        unsigned slot = nestedslotboxmalloc_next_candidate(box->open_children, excluded, first, limit, memory_order_seq_cst);
        if (slot == limit) {
            if (!preferred || limit == preferred) break;
            first = 0;
            limit = preferred;
            continue;
        }
        first = slot + 1;
        uint64_t child_base = base + nestedslotboxmalloc_slot_offset(box->level, slot);
        if (!nestedslotboxmalloc_enter_open_child(context, box, slot, preferred, child_base, minimum)) continue;
        uint64_t offset;
        if (box->level == 2) {
            int start = nestedslotboxmalloc_claim_shared_run(context,
                nestedslotboxmalloc_select_slots(context, box, slot), usage.multiple, &box->child_run_bound[slot], NULL);
            if (start < 0) continue;
            nestedslotboxmalloc_mark_large_object(box, slot, usage.multiple);
            offset = nestedslotboxmalloc_slot_offset(1, start);
        } else {
            offset = nestedslotboxmalloc_find_allocation(context, &context->nodes[box->children[slot]],
                child_base, usage, slot == preferred ? hint : child_base,
                context->head->placement >= NESTEDSLOTBOXMALLOC_SIBLING_BEST_FIT ? &box->child_run_bound[slot] : NULL);
            if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) continue;
        }
        return nestedslotboxmalloc_slot_offset(box->level, slot) + offset;
    }
    if (nestedslotboxmalloc_child_transition(box)) context->contended = true;
    if (nestedslotboxmalloc_next_slot(box->slots.free_mask, 0, NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE,
                                      memory_order_relaxed) == NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE)
        return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    return nestedslotboxmalloc_create_child(context, box, usage);
}

static inline int nestedslotboxmalloc_initialize_root(nestedslotboxmalloc_head *head, unsigned level) {
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    if (blocks_alloc(&head->node_pool, context.pool) != 0) return -1;
    nestedslotboxmalloc_initialize_node(context.nodes, level);
    return 0;
}

size_t nestedslotboxmalloc_metadata_size(size_t node_pool_size) {
    if (node_pool_size > SIZE_MAX - sizeof(nestedslotboxmalloc_head)) return 0;
    return sizeof(nestedslotboxmalloc_head) + node_pool_size;
}

int nestedslotboxmalloc_initialize(void *memory, size_t memory_size, size_t body_size,
                                   nestedslotboxmalloc_layout layout, nestedslotboxmalloc_placement placement) {
    if ((unsigned)placement >= NESTEDSLOTBOXMALLOC_PLACEMENT_COUNT) return -1;
    size_t head_size = memory_size;
    if (layout == NESTEDSLOTBOXMALLOC_CONTIGUOUS) {
        if (memory_size < body_size || (memory_size & 7)) return -1;
        head_size -= body_size;
    } else if (layout != NESTEDSLOTBOXMALLOC_SEPARATE) return -1;
    if (!memory || ((uintptr_t)memory & 7) || head_size < sizeof(nestedslotboxmalloc_head)) return -1;
    if (body_size < 8 * NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE || (body_size & (body_size - 1))) return -1;
    unsigned exponent = __builtin_ctzll(body_size) - 3;
    if (exponent % NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX) return -1;

    nestedslotboxmalloc_head *head = memory;
    if (memcmp(head->signature, (uint8_t[sizeof(head->signature)]){0}, sizeof(head->signature))) return -1;
    size_t pool_size = (head_size - sizeof(*head)) & ~(size_t)7;
    blocks_meta_t node_pool;
    if (blocks_init_with_lock(&node_pool, pool_size, sizeof(nestedslotboxmalloc_node),
                              BLOCKMALLOC_CALLER_LOCK) != 0 ||
        !node_pool.capacity || node_pool.capacity > (UINT64_C(1) << (NESTEDSLOTBOXMALLOC_INDEX_BYTES * CHAR_BIT - 1))) return -1;

    memset(head, 0, sizeof(*head));
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
    for (unsigned level = 0; level < NESTEDSLOTBOXMALLOC_MAXIMUM_LEVEL; ++level)
        for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS; ++index)
            atomic_init(&head->live_objects[level][index], 0);
#endif
    head->body_size = body_size;
    head->placement = placement;
    head->node_pool = node_pool;
    if (nestedslotboxmalloc_initialize_root(head, exponent / NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX)) return -1;
    atomic_init(&head->failed, 0);
    atomic_init(&head->registered_accesses, 0);
    if (blockmalloc_mutex_initialize(&head->pool_lock)) return -1;
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index) {
        nestedslotboxmalloc_access *access = &head->access[index];
        atomic_init(&access->changes, 0);
        atomic_init(&access->protected_offset, UINT64_MAX);
        if (blockmalloc_mutex_initialize(&access->lock)) {
            while (index) blockmalloc_mutex_destroy(&head->access[--index].lock);
            blockmalloc_mutex_destroy(&head->pool_lock);
            return -1;
        }
    }
    head->slots_per_node = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    memcpy(head->signature, NESTEDSLOTBOXMALLOC_SIGNATURE, sizeof(head->signature));
    return 0;
}

static inline bool nestedslotboxmalloc_initialized(const nestedslotboxmalloc_head *head) {
    return head && head->slots_per_node == NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE &&
           memcmp(head->signature, NESTEDSLOTBOXMALLOC_SIGNATURE, sizeof(head->signature)) == 0;
}

#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
uint64_t nestedslotboxmalloc_live_count(const void *head_memory, unsigned level, unsigned slots) {
    const nestedslotboxmalloc_head *head = head_memory;
    if (!nestedslotboxmalloc_initialized(head) || level - 1 >= NESTEDSLOTBOXMALLOC_MAXIMUM_LEVEL ||
        slots - 1 >= NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS) return UINT64_MAX;
    return atomic_load_explicit(&head->live_objects[level - 1][slots - 1], memory_order_relaxed);
}

static inline void nestedslotboxmalloc_run_loss(const nestedslotboxmalloc_head *head,
        nestedslotboxmalloc_usage usage, uint64_t *loss) {
    const unsigned count = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    memset(loss, 0, (count + 1) * sizeof(*loss));
    for (unsigned size = 2; size < count; ++size) {
        uint64_t weight = atomic_load_explicit(&head->live_objects[usage.level - 1][size - 1], memory_order_relaxed);
        if (weight)
            for (unsigned length = size; length <= count; length += size) loss[length] += weight;
    }
    for (unsigned length = 1; length <= count; ++length) loss[length] += loss[length - 1];
    for (unsigned length = count; length >= usage.multiple; --length)
        loss[length] -= loss[length - usage.multiple] + loss[usage.multiple];
    loss[count + 1] = UINT64_MAX;
}
#endif

void nestedslotboxmalloc_destroy(void *head_memory) {
    nestedslotboxmalloc_head *head = head_memory;
    if (!nestedslotboxmalloc_initialized(head)) blockmalloc_lock_failure(EINVAL);
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
        blockmalloc_mutex_destroy(&head->access[index].lock);
    blockmalloc_mutex_destroy(&head->pool_lock);
    memset(head->signature, 0, sizeof(head->signature));
}

uint64_t nestedslotboxmalloc_allocate(void *head_memory, size_t size) {
    nestedslotboxmalloc_head *head = head_memory;
    if (!nestedslotboxmalloc_initialized(head) || !size || size > head->body_size - head->body_size / NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE)
        return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    nestedslotboxmalloc_usage usage = nestedslotboxmalloc_round_request((size + 7) / 8);
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    context.access = nestedslotboxmalloc_enter(head);
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
    uint64_t loss[NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE + 2];
    if (head->placement == NESTEDSLOTBOXMALLOC_LIVE_WEIGHTED_FIT) {
        nestedslotboxmalloc_run_loss(head, usage, loss);
        context.run_loss = loss;
    }
#endif
    bool spread = head->placement == NESTEDSLOTBOXMALLOC_SPREAD;
    unsigned group = spread ? 0 : nestedslotboxmalloc_search_group(usage.multiple);
    uint64_t hint = context.access->search_offsets[group];
    uint64_t offset;
    uint64_t changes = 0;
    for (unsigned attempt = 1;; ++attempt) {
        context.contended = false;
        nestedslotboxmalloc_protect(context.access, hint);
        offset = nestedslotboxmalloc_find_allocation(&context, context.nodes, 0, usage, hint, NULL);
        if (offset != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) {
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
            atomic_fetch_add_explicit(&head->live_objects[usage.level - 1][usage.multiple - 1], 1, memory_order_relaxed);
#endif
            uint64_t next = offset;
            if (spread) {
                uint64_t width = nestedslotboxmalloc_slot_offset(usage.level + 1, 1);
                next = (offset + width) & (head->body_size - width);
            }
            if (head->placement == NESTEDSLOTBOXMALLOC_BIN_PACKING || spread)
                context.access->search_offsets[group] = next;
            nestedslotboxmalloc_record_change(context.access);
            break;
        }
        atomic_store_explicit(&context.access->protected_offset, UINT64_MAX, memory_order_release);
        uint64_t observed = nestedslotboxmalloc_count_changes(head);
        if (!context.contended && attempt > 1 && changes == observed) break;
        changes = observed;
        blockmalloc_lock_wait(attempt, nestedslotboxmalloc_check_owners, head);
    }
    nestedslotboxmalloc_leave(context.access);
    return offset;
}

static inline unsigned nestedslotboxmalloc_object_length(const nestedslotboxmalloc_slots *slots,
        const nestedslotboxmalloc_node *box, unsigned level, unsigned start, uint64_t first_starts) {
    for (unsigned word = start / 64; word < NESTEDSLOTBOXMALLOC_WORDS; ++word) {
        uint64_t available = atomic_load_explicit(&slots->free_mask[word], memory_order_relaxed);
        uint64_t children = level == 1 ? 0 : atomic_load_explicit(&box->child_mask[word], memory_order_relaxed);
        uint64_t starts = word ? atomic_load_explicit(&slots->starts_and_lock[word], memory_order_relaxed) :
                                first_starts | (~(available | children) & 1);
        uint64_t boundaries = available | children | starts;
        if (word == start / 64) {
            uint64_t bit = nestedslotboxmalloc_bit(start);
            if (!(starts & bit)) return 0;
            boundaries &= -(bit << 1);
        }
        if (boundaries) return word * 64 + __builtin_ctzll(boundaries) - start;
    }
    return NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE - start;
}

static inline bool nestedslotboxmalloc_release_slots(nestedslotboxmalloc_node *parent,
        nestedslotboxmalloc_slots *slots, unsigned start, uint64_t starts, unsigned length, uint64_t offset) {
    if (parent) {
        unsigned slot = nestedslotboxmalloc_slot_index(parent->level, offset);
        if (parent->level == 2 && length > NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE / 2)
            atomic_fetch_and_explicit(&parent->large_object_leaves[slot / 64], ~nestedslotboxmalloc_bit(slot), memory_order_relaxed);
        _Atomic uint8_t *bound = &parent->child_run_bound[slot];
        if (atomic_load_explicit(bound, memory_order_relaxed) != NESTEDSLOTBOXMALLOC_FRAGMENTED)
            atomic_store_explicit(bound, NESTEDSLOTBOXMALLOC_FRAGMENTED, memory_order_relaxed);
    }
    starts = nestedslotboxmalloc_change_run(slots, starts, start, length, true);
    bool empty = nestedslotboxmalloc_all_free(slots->free_mask);
    blockmalloc_bit_unlock(slots->starts_and_lock, starts);
    return empty;
}

static inline bool nestedslotboxmalloc_access_slots(nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box, nestedslotboxmalloc_slots *slots, unsigned level,
        uint64_t offset, bool release, uint64_t *capacity, nestedslotboxmalloc_node *parent) {
    if (offset & (nestedslotboxmalloc_slot_offset(level, 1) - 1)) return false;
    unsigned start = nestedslotboxmalloc_slot_index(level, offset);
    uint64_t starts = blockmalloc_bit_lock(slots->starts_and_lock, nestedslotboxmalloc_check_owners, context->head);
    unsigned length = nestedslotboxmalloc_object_length(slots, box, level, start, starts);
    *capacity = nestedslotboxmalloc_slot_offset(level, length);
    if (release && length) {
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
        atomic_fetch_sub_explicit(&context->head->live_objects[level - 1][length - 1], 1, memory_order_relaxed);
#endif
        return nestedslotboxmalloc_release_slots(parent, slots, start, starts, length, offset);
    }
    blockmalloc_bit_unlock(slots->starts_and_lock, starts);
    return false;
}

static inline void nestedslotboxmalloc_access_box(nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box, uint64_t offset, bool release, uint64_t *capacity) {
    nestedslotboxmalloc_node *parents[NESTEDSLOTBOXMALLOC_MAXIMUM_LEVEL];
    unsigned root_level = box->level, level = root_level;
    nestedslotboxmalloc_slots *slots = &box->slots;
    while (level > 1) {
        unsigned slot = nestedslotboxmalloc_slot_index(level, offset);
        uint64_t children = atomic_load_explicit(&box->open_children[slot / 64], memory_order_seq_cst);
        if (!(children & nestedslotboxmalloc_bit(slot))) break;
        parents[--level] = box;
        if (level == 1) {
            slots = nestedslotboxmalloc_select_slots(context, box, slot);
            break;
        }
        box = &context->nodes[box->children[slot]];
        slots = &box->slots;
    }
    bool tracked = level == 1 || context->head->placement >= NESTEDSLOTBOXMALLOC_SIBLING_BEST_FIT;
    bool empty = nestedslotboxmalloc_access_slots(context, box, slots, level, offset, release, capacity,
                                                  tracked && level < root_level ? parents[level] : NULL);
    while (empty && level < root_level) {
        box = parents[level++];
        unsigned slot = nestedslotboxmalloc_slot_index(level, offset);
        nestedslotboxmalloc_close_child(context, box, slot, offset);
        empty = nestedslotboxmalloc_detach_child(context, box, slot);
    }
}

static inline uint64_t nestedslotboxmalloc_access_object(nestedslotboxmalloc_head *head, uint64_t offset, bool release) {
    if (!nestedslotboxmalloc_initialized(head) || (offset & 7) || offset >= head->body_size) return 0;
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    context.access = nestedslotboxmalloc_enter(head);
    nestedslotboxmalloc_protect(context.access, offset);
    uint64_t capacity = 0;
    nestedslotboxmalloc_access_box(&context, context.nodes, offset, release, &capacity);
    if (release && capacity) {
        uint64_t *starts = context.access->search_offsets;
        if (head->placement == NESTEDSLOTBOXMALLOC_SPREAD) starts[0] = offset;
        else if (head->placement == NESTEDSLOTBOXMALLOC_BIN_PACKING)
            for (unsigned group = 0; group < NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX; ++group)
                if (starts[group] > offset) starts[group] = offset;
        nestedslotboxmalloc_record_change(context.access);
    }
    nestedslotboxmalloc_leave(context.access);
    return capacity;
}

void nestedslotboxmalloc_free(void *head_memory, uint64_t object_offset) {
    nestedslotboxmalloc_access_object(head_memory, object_offset, true);
}

uint64_t nestedslotboxmalloc_allocated_size(void *head_memory, uint64_t object_offset) {
    return nestedslotboxmalloc_access_object(head_memory, object_offset, false);
}

void *nestedslotboxmalloc_data_pointer(void *body, uint64_t object_offset) {
    return (uint8_t *)body + object_offset;
}

#endif

#endif

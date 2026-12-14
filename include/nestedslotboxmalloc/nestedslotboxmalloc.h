#ifndef NESTEDSLOTBOXMALLOC_H
#define NESTEDSLOTBOXMALLOC_H

#include <stdint.h>
#include <stddef.h>

#define NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE         64
#define NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX    6
#define NESTEDSLOTBOXMALLOC_SLOT_INDEX_MASK    0x3F
#define NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS  63
#define NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE UINT64_MAX

typedef enum {
    NESTEDSLOTBOXMALLOC_SEPARATE,
    NESTEDSLOTBOXMALLOC_CONTIGUOUS
} nestedslotboxmalloc_layout;

int nestedslotboxmalloc_initialize(void *memory, size_t memory_size, size_t body_size,
                                   nestedslotboxmalloc_layout layout);
void nestedslotboxmalloc_destroy(void *head_memory);
uint64_t nestedslotboxmalloc_allocate(void *head_memory, size_t size);
void nestedslotboxmalloc_free(void *head_memory, uint64_t object_offset);
uint64_t nestedslotboxmalloc_allocated_size(void *head_memory, uint64_t object_offset);
void *nestedslotboxmalloc_data_pointer(void *body, uint64_t object_offset);
size_t nestedslotboxmalloc_metadata_size(size_t node_pool_size);

#ifdef NESTEDSLOTBOXMALLOC_IMPLEMENTATION

#include <blockmalloc/blockmalloc.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NESTEDSLOTBOXMALLOC_SIGNATURE "nestedslotbox:bits"

typedef struct {
    uint8_t level;
    uint8_t multiple;
} nestedslotboxmalloc_usage;

static inline uint64_t nestedslotboxmalloc_slot_offset(uint8_t level, uint8_t slot) {
    return (uint64_t)slot << ((level - 1) * NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX + 3);
}

static inline nestedslotboxmalloc_usage nestedslotboxmalloc_round_request(uint64_t slot_count) {
    nestedslotboxmalloc_usage usage = {0, 0};
    if (slot_count == 0) return usage;
    if (slot_count <= NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS) { usage.level = 1; usage.multiple = (uint8_t)slot_count; return usage; }
    uint64_t minimum_slot_width = slot_count / NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS + (slot_count % NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS != 0);
    uint32_t exponent = (uint32_t)((64 - __builtin_clzll(minimum_slot_width - 1) + NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX - 1) / NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX);
    uint32_t shift = exponent * NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX;
    usage.level = (uint8_t)(exponent + 1);
    usage.multiple = (uint8_t)((slot_count >> shift) + ((slot_count & ((1ULL << shift) - 1)) != 0));
    return usage;
}

enum {
    NESTEDSLOTBOXMALLOC_INLINE_LEAVES = 16,
    NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE = 24,
    NESTEDSLOTBOXMALLOC_ACCESS_COUNT = 32,
    NESTEDSLOTBOXMALLOC_HINT_LEVELS = 3
};

typedef struct {
    _Atomic uint64_t free_mask;
    _Atomic uint64_t starts_and_lock;
} nestedslotboxmalloc_slots;

typedef union {
    struct {
        nestedslotboxmalloc_slots slots;
        _Atomic uint64_t child_mask;
        uint8_t level;
        union {
            int32_t children[NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE];
            struct {
                int32_t leaf_pages[2];
                nestedslotboxmalloc_slots inline_leaves[NESTEDSLOTBOXMALLOC_INLINE_LEAVES];
            };
        };
    };
    nestedslotboxmalloc_slots leaves[NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE];
} nestedslotboxmalloc_node;

_Static_assert(__atomic_always_lock_free(8, 0), "shared boxes require lock-free 64-bit atomics");
_Static_assert(sizeof(nestedslotboxmalloc_slots) == 16, "leaf masks must occupy sixteen bytes");
_Static_assert(NESTEDSLOTBOXMALLOC_INLINE_LEAVES + 2 * NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE ==
               NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, "leaf groups must cover one box");

typedef struct {
    pthread_mutex_t lock;
    uint64_t offsets[NESTEDSLOTBOXMALLOC_HINT_LEVELS];
} nestedslotboxmalloc_access;

typedef struct {
    uint8_t signature[sizeof(NESTEDSLOTBOXMALLOC_SIGNATURE)];
    pthread_mutex_t pool_lock;
    nestedslotboxmalloc_access access[NESTEDSLOTBOXMALLOC_ACCESS_COUNT];
    _Atomic uint64_t failed;
    uint64_t body_size;
    blocks_meta_t node_pool;
} nestedslotboxmalloc_head;

typedef struct {
    nestedslotboxmalloc_head *head;
    uint8_t *pool;
    nestedslotboxmalloc_node *nodes;
} nestedslotboxmalloc_context;

static inline nestedslotboxmalloc_context nestedslotboxmalloc_tree(nestedslotboxmalloc_head *head) {
    uint8_t *pool = (uint8_t *)(head + 1);
    return (nestedslotboxmalloc_context){head, pool,
        (nestedslotboxmalloc_node *)(pool + block_payload_offset(&head->node_pool, 0))};
}

static inline void nestedslotboxmalloc_processor_pause(void) {
#ifdef __x86_64__
    __asm__ __volatile__("pause" ::: "memory");
#elif defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#endif
}

static int nestedslotboxmalloc_initialize_locks(nestedslotboxmalloc_head *head) {
    pthread_mutexattr_t attributes;
    if (pthread_mutexattr_init(&attributes)) return -1;
    int error = pthread_mutexattr_setpshared(&attributes, PTHREAD_PROCESS_SHARED);
#ifdef __linux__
    if (!error) error = pthread_mutexattr_setrobust(&attributes, PTHREAD_MUTEX_ROBUST);
#endif
    unsigned count = 0;
    while (!error && count < NESTEDSLOTBOXMALLOC_ACCESS_COUNT) {
        error = pthread_mutex_init(&head->access[count].lock, &attributes);
        if (!error) ++count;
    }
    if (!error) error = pthread_mutex_init(&head->pool_lock, &attributes);
    pthread_mutexattr_destroy(&attributes);
    if (error) {
        while (count) pthread_mutex_destroy(&head->access[--count].lock);
    }
    return error;
}

static _Noreturn void nestedslotboxmalloc_lock_failure(int error) {
    fprintf(stderr, "nestedslotboxmalloc: cannot trust shared Head (%s). Stop users and rebuild from a consistent source.\n",
            strerror(error));
    abort();
}

static inline void nestedslotboxmalloc_check_lock(nestedslotboxmalloc_head *head, pthread_mutex_t *lock, int error) {
    if (error) {
        atomic_store(&head->failed, 1);
#ifdef __linux__
        if (error == EOWNERDEAD) pthread_mutex_unlock(lock);
#else
        (void)lock;
#endif
        nestedslotboxmalloc_lock_failure(error);
    }
    if (atomic_load_explicit(&head->failed, memory_order_relaxed)) nestedslotboxmalloc_lock_failure(EIO);
}

static inline void nestedslotboxmalloc_lock(nestedslotboxmalloc_head *head, pthread_mutex_t *lock) {
    nestedslotboxmalloc_check_lock(head, lock, pthread_mutex_lock(lock));
}

static inline void nestedslotboxmalloc_unlock(pthread_mutex_t *lock) {
    int error = pthread_mutex_unlock(lock);
    if (error) nestedslotboxmalloc_lock_failure(error);
}

static inline nestedslotboxmalloc_access *nestedslotboxmalloc_enter(nestedslotboxmalloc_head *head) {
#ifdef __linux__
    extern int sched_getcpu(void);
    unsigned group = (unsigned)sched_getcpu() % NESTEDSLOTBOXMALLOC_ACCESS_COUNT;
#else
    uintptr_t thread = (uintptr_t)pthread_self();
    unsigned group = ((unsigned)getpid() + (thread >> 12) + (thread >> 23)) % NESTEDSLOTBOXMALLOC_ACCESS_COUNT;
#endif
    for (unsigned attempt = 0; attempt < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++attempt) {
        nestedslotboxmalloc_access *access = &head->access[group];
        int error = pthread_mutex_trylock(&access->lock);
        if (error != EBUSY) {
            nestedslotboxmalloc_check_lock(head, &access->lock, error);
            return access;
        }
        group = (group + 1) % NESTEDSLOTBOXMALLOC_ACCESS_COUNT;
    }
    nestedslotboxmalloc_lock(head, &head->access[group].lock);
    return &head->access[group];
}

static void nestedslotboxmalloc_check_owners(nestedslotboxmalloc_head *head) {
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index) {
        pthread_mutex_t *lock = &head->access[index].lock;
        int error = pthread_mutex_trylock(lock);
        if (error == EBUSY) continue;
        nestedslotboxmalloc_check_lock(head, lock, error);
        nestedslotboxmalloc_unlock(lock);
    }
}

static inline uint64_t nestedslotboxmalloc_lock_slots(nestedslotboxmalloc_head *head,
        nestedslotboxmalloc_slots *slots) {
    for (unsigned attempt = 1;; ++attempt) {
        uint64_t starts = atomic_load_explicit(&slots->starts_and_lock, memory_order_relaxed);
        if (!(starts & 1) && atomic_compare_exchange_weak_explicit(&slots->starts_and_lock,
                &starts, starts | 1, memory_order_acquire, memory_order_relaxed))
            return starts;
        if (attempt % 4096 == 0) nestedslotboxmalloc_check_owners(head);
        nestedslotboxmalloc_processor_pause();
    }
}

static inline void nestedslotboxmalloc_unlock_slots(nestedslotboxmalloc_slots *slots, uint64_t starts) {
    atomic_store_explicit(&slots->starts_and_lock, starts & ~UINT64_C(1), memory_order_release);
}

static inline int nestedslotboxmalloc_find_free_run(uint64_t free_mask, int required_length) {
    uint64_t candidates = free_mask;
    int length = 1;
    while (length * 2 <= required_length) { candidates &= (candidates >> length); length *= 2; }
    if (length < required_length) candidates &= (candidates >> (required_length - length));
    return candidates ? (63 - __builtin_clzll(candidates)) : -1;
}

static inline uint64_t nestedslotboxmalloc_first_allocation(nestedslotboxmalloc_slots *slots,
        nestedslotboxmalloc_usage usage) {
    unsigned start = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE - usage.multiple;
    atomic_init(&slots->free_mask, UINT64_MAX >> usage.multiple);
    atomic_init(&slots->starts_and_lock, UINT64_C(1) << start);
    return nestedslotboxmalloc_slot_offset(usage.level, start);
}

static inline void nestedslotboxmalloc_initialize_node(nestedslotboxmalloc_node *box, uint8_t level) {
    atomic_init(&box->slots.free_mask, UINT64_MAX);
    atomic_init(&box->slots.starts_and_lock, 0);
    atomic_init(&box->child_mask, 0);
    box->level = level;
    if (level == 2) box->leaf_pages[0] = box->leaf_pages[1] = -1;
}

static inline nestedslotboxmalloc_slots *nestedslotboxmalloc_select_slots(
        const nestedslotboxmalloc_context *context, nestedslotboxmalloc_node *box, unsigned leaf) {
    if (leaf < NESTEDSLOTBOXMALLOC_INLINE_LEAVES) return &box->inline_leaves[leaf];
    unsigned index = leaf - NESTEDSLOTBOXMALLOC_INLINE_LEAVES;
    int32_t page = box->leaf_pages[index / NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE];
    return &context->nodes[page].leaves[index % NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE];
}

static inline uint64_t nestedslotboxmalloc_page_mask(unsigned page) {
    return ((UINT64_C(1) << NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE) - 1)
           << (NESTEDSLOTBOXMALLOC_INLINE_LEAVES + page * NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE);
}

static inline int nestedslotboxmalloc_allocate_slots(nestedslotboxmalloc_head *head,
        nestedslotboxmalloc_slots *slots, unsigned length) {
    uint64_t available = atomic_load_explicit(&slots->free_mask, memory_order_relaxed);
    int start = nestedslotboxmalloc_find_free_run(available, length);
    if (start < 0) return -1;
    uint64_t starts = nestedslotboxmalloc_lock_slots(head, slots);
    uint64_t current = atomic_load_explicit(&slots->free_mask, memory_order_relaxed);
    if (available != current) start = nestedslotboxmalloc_find_free_run(current, length);
    if (start >= 0) {
        uint64_t mask = ((UINT64_C(1) << length) - 1) << start;
        atomic_store_explicit(&slots->free_mask, current & ~mask, memory_order_relaxed);
        starts |= UINT64_C(1) << start;
    }
    nestedslotboxmalloc_unlock_slots(slots, starts);
    return start;
}

static inline int32_t nestedslotboxmalloc_allocate_record(const nestedslotboxmalloc_context *context) {
    nestedslotboxmalloc_head *head = context->head;
    nestedslotboxmalloc_lock(head, &head->pool_lock);
    int32_t index = (int32_t)blocks_alloc(&head->node_pool, context->pool);
    nestedslotboxmalloc_unlock(&head->pool_lock);
    return index;
}

static inline int nestedslotboxmalloc_reserve_leaf(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box, uint64_t candidates) {
    while (candidates) {
        unsigned slot = __builtin_ctzll(candidates);
        if (slot < NESTEDSLOTBOXMALLOC_INLINE_LEAVES) return slot;
        unsigned page = (slot - NESTEDSLOTBOXMALLOC_INLINE_LEAVES) / NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE;
        if (box->leaf_pages[page] < 0)
            box->leaf_pages[page] = nestedslotboxmalloc_allocate_record(context);
        if (box->leaf_pages[page] >= 0) return slot;
        candidates &= ~nestedslotboxmalloc_page_mask(page);
    }
    return -1;
}

static uint64_t nestedslotboxmalloc_build_path(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box, nestedslotboxmalloc_usage usage) {
    uint64_t starts = nestedslotboxmalloc_lock_slots(context->head, &box->slots);
    uint64_t available = atomic_load_explicit(&box->slots.free_mask, memory_order_relaxed);
    uint64_t offset = NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    int slot = -1;
    if (box->level == 2) {
        slot = nestedslotboxmalloc_reserve_leaf(context, box, available);
        if (slot >= 0) {
            nestedslotboxmalloc_slots *leaf = nestedslotboxmalloc_select_slots(context, box, slot);
            offset = nestedslotboxmalloc_first_allocation(leaf, usage);
        }
    } else if (available) {
        int32_t index = nestedslotboxmalloc_allocate_record(context);
        if (index >= 0) {
            nestedslotboxmalloc_node *child = &context->nodes[index];
            nestedslotboxmalloc_initialize_node(child, box->level - 1);
            offset = child->level == usage.level ?
                nestedslotboxmalloc_first_allocation(&child->slots, usage) :
                nestedslotboxmalloc_build_path(context, child, usage);
            if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) {
                nestedslotboxmalloc_lock(context->head, &context->head->pool_lock);
                blocks_free(&context->head->node_pool, context->pool, index);
                nestedslotboxmalloc_unlock(&context->head->pool_lock);
            } else {
                slot = __builtin_ctzll(available);
                box->children[slot] = index;
            }
        }
    }
    if (slot >= 0) {
        uint64_t bit = UINT64_C(1) << slot;
        atomic_store_explicit(&box->slots.free_mask, available & ~bit, memory_order_relaxed);
        atomic_fetch_or_explicit(&box->child_mask, bit, memory_order_release);
        offset += nestedslotboxmalloc_slot_offset(box->level, slot);
    }
    nestedslotboxmalloc_unlock_slots(&box->slots, starts);
    return offset;
}

static inline unsigned nestedslotboxmalloc_slot_index(unsigned level, uint64_t offset) {
    return (offset >> ((level - 1) * NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX + 3)) &
           NESTEDSLOTBOXMALLOC_SLOT_INDEX_MASK;
}

static uint64_t nestedslotboxmalloc_find_allocation(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box, nestedslotboxmalloc_usage usage, uint64_t hint) {
    if (box->level == usage.level) {
        int start = nestedslotboxmalloc_allocate_slots(context->head, &box->slots, usage.multiple);
        return start < 0 ? NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE : nestedslotboxmalloc_slot_offset(usage.level, start);
    }
    uint64_t remaining = atomic_load_explicit(&box->child_mask, memory_order_acquire);
    unsigned preferred = nestedslotboxmalloc_slot_index(box->level, hint);
    while (remaining) {
        uint64_t higher = remaining & (UINT64_MAX << preferred);
        unsigned slot = __builtin_ctzll(higher ? higher : remaining);
        remaining &= ~(UINT64_C(1) << slot);
        uint64_t offset;
        if (box->level == 2) {
            int start = nestedslotboxmalloc_allocate_slots(context->head,
                nestedslotboxmalloc_select_slots(context, box, slot), usage.multiple);
            if (start < 0) continue;
            offset = nestedslotboxmalloc_slot_offset(1, start);
        } else {
            offset = nestedslotboxmalloc_find_allocation(context, &context->nodes[box->children[slot]],
                                                        usage, slot == preferred ? hint : 0);
            if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) continue;
        }
        return nestedslotboxmalloc_slot_offset(box->level, slot) + offset;
    }
    if (!atomic_load_explicit(&box->slots.free_mask, memory_order_relaxed))
        return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    return nestedslotboxmalloc_build_path(context, box, usage);
}

static void nestedslotboxmalloc_reclaim_empty_nodes(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box) {
    uint64_t children = atomic_load_explicit(&box->child_mask, memory_order_relaxed);
    for (uint64_t remaining = children; remaining; remaining &= remaining - 1) {
        unsigned slot = __builtin_ctzll(remaining);
        if (box->level == 2) {
            nestedslotboxmalloc_slots *leaf = nestedslotboxmalloc_select_slots(context, box, slot);
            if (leaf->free_mask != UINT64_MAX) continue;
        } else {
            int32_t index = box->children[slot];
            nestedslotboxmalloc_node *child = &context->nodes[index];
            nestedslotboxmalloc_reclaim_empty_nodes(context, child);
            if (child->slots.free_mask != UINT64_MAX) continue;
            blocks_free(&context->head->node_pool, context->pool, index);
        }
        children &= ~(UINT64_C(1) << slot);
        box->slots.free_mask |= UINT64_C(1) << slot;
    }
    box->child_mask = children;
    if (box->level == 2) {
        for (unsigned page = 0; page < 2; ++page) {
            if (box->leaf_pages[page] < 0 || (children & nestedslotboxmalloc_page_mask(page))) continue;
            blocks_free(&context->head->node_pool, context->pool, box->leaf_pages[page]);
            box->leaf_pages[page] = -1;
        }
    }
}

static uint64_t nestedslotboxmalloc_retry_after_reclamation(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_usage usage) {
    nestedslotboxmalloc_head *head = context->head;
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
        nestedslotboxmalloc_lock(head, &head->access[index].lock);
    nestedslotboxmalloc_reclaim_empty_nodes(context, context->nodes);
    uint64_t offset = nestedslotboxmalloc_find_allocation(context, context->nodes, usage, 0);
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
        nestedslotboxmalloc_unlock(&head->access[index].lock);
    return offset;
}

size_t nestedslotboxmalloc_metadata_size(size_t node_pool_size) {
    if (node_pool_size > SIZE_MAX - sizeof(nestedslotboxmalloc_head)) return 0;
    return sizeof(nestedslotboxmalloc_head) + node_pool_size;
}

int nestedslotboxmalloc_initialize(void *memory, size_t memory_size, size_t body_size,
                                   nestedslotboxmalloc_layout layout) {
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
    if (blocks_init(&node_pool, pool_size, sizeof(nestedslotboxmalloc_node)) != 0 ||
        !node_pool.capacity || node_pool.capacity > (uint64_t)INT32_MAX + 1) return -1;

    memset(head, 0, sizeof(*head));
    head->body_size = body_size;
    head->node_pool = node_pool;
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    if (blocks_alloc(&head->node_pool, context.pool) != 0) return -1;
    nestedslotboxmalloc_initialize_node(context.nodes, exponent / NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX);
    atomic_init(&head->failed, 0);
    if (nestedslotboxmalloc_initialize_locks(head)) return -1;
    memcpy(head->signature, NESTEDSLOTBOXMALLOC_SIGNATURE, sizeof(head->signature));
    return 0;
}

void nestedslotboxmalloc_destroy(void *head_memory) {
    nestedslotboxmalloc_head *head = head_memory;
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index) {
        int error = pthread_mutex_destroy(&head->access[index].lock);
        if (error) nestedslotboxmalloc_lock_failure(error);
    }
    int error = pthread_mutex_destroy(&head->pool_lock);
    if (error) nestedslotboxmalloc_lock_failure(error);
    memset(head->signature, 0, sizeof(head->signature));
}

static inline bool nestedslotboxmalloc_initialized(const nestedslotboxmalloc_head *head) {
    return head && memcmp(head->signature, NESTEDSLOTBOXMALLOC_SIGNATURE, sizeof(head->signature)) == 0;
}

uint64_t nestedslotboxmalloc_allocate(void *head_memory, size_t size) {
    nestedslotboxmalloc_head *head = head_memory;
    if (!nestedslotboxmalloc_initialized(head) || !size || size > head->body_size - head->body_size / NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE)
        return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    nestedslotboxmalloc_usage usage = nestedslotboxmalloc_round_request((size + 7) / 8);
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    nestedslotboxmalloc_access *access = nestedslotboxmalloc_enter(head);
    uint64_t hint = usage.level <= NESTEDSLOTBOXMALLOC_HINT_LEVELS ?
        access->offsets[usage.level - 1] : 0;
    uint64_t offset = nestedslotboxmalloc_find_allocation(&context, context.nodes, usage, hint);
    if (usage.level <= NESTEDSLOTBOXMALLOC_HINT_LEVELS && offset != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE)
        access->offsets[usage.level - 1] = offset;
    nestedslotboxmalloc_unlock(&access->lock);
    if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE)
        offset = nestedslotboxmalloc_retry_after_reclamation(&context, usage);
    return offset;
}

static uint64_t nestedslotboxmalloc_access_object(nestedslotboxmalloc_head *head, uint64_t offset, bool release) {
    if (!nestedslotboxmalloc_initialized(head) || (offset & 7) || offset >= head->body_size) return 0;
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    nestedslotboxmalloc_access *access = nestedslotboxmalloc_enter(head);
    nestedslotboxmalloc_node *box = context.nodes;
    unsigned level = box->level;
    uint64_t children = atomic_load_explicit(&box->child_mask, memory_order_acquire);
    nestedslotboxmalloc_slots *slots = &box->slots;
    unsigned start = nestedslotboxmalloc_slot_index(level, offset);
    while (children & (UINT64_C(1) << start)) {
        if (--level == 1) {
            slots = nestedslotboxmalloc_select_slots(&context, box, start);
            start = nestedslotboxmalloc_slot_index(level, offset);
            break;
        }
        box = &context.nodes[box->children[start]];
        slots = &box->slots;
        children = atomic_load_explicit(&box->child_mask, memory_order_acquire);
        start = nestedslotboxmalloc_slot_index(level, offset);
    }
    uint64_t starts = nestedslotboxmalloc_lock_slots(head, slots);
    uint64_t available = atomic_load_explicit(&slots->free_mask, memory_order_relaxed);
    children = level == 1 ? 0 : atomic_load_explicit(&box->child_mask, memory_order_relaxed);
    starts |= ~(available | children) & 1;
    uint64_t first = UINT64_C(1) << start;
    uint64_t capacity = 0;
    if ((starts & first) && !(offset & (nestedslotboxmalloc_slot_offset(level, 1) - 1))) {
        uint64_t following = (available | starts | children) & -(first << 1);
        uint64_t mask = (following & -following) - first;
        capacity = nestedslotboxmalloc_slot_offset(level, __builtin_popcountll(mask));
        if (release) {
            starts &= ~first;
            atomic_store_explicit(&slots->free_mask, available | mask, memory_order_relaxed);
            if (level <= NESTEDSLOTBOXMALLOC_HINT_LEVELS)
                access->offsets[level - 1] = offset;
        }
    }
    nestedslotboxmalloc_unlock_slots(slots, starts);
    nestedslotboxmalloc_unlock(&access->lock);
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

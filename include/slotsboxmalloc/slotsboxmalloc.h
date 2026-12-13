#ifndef SLOTSBOXMALLOC_H
#define SLOTSBOXMALLOC_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>

#define SLOTSBOXMALLOC_SLOTS_PER_NODE         64
#define SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX    6
#define SLOTSBOXMALLOC_SLOT_INDEX_MASK    0x3F
#define SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS  63
#define SLOTSBOXMALLOC_SIGNATURE     "slotsboxmalloc"
#define SLOTSBOXMALLOC_ALLOCATION_FAILURE UINT64_MAX

#ifndef SLOTSBOXMALLOC_MINIMUM_SHARD_BYTES
#define SLOTSBOXMALLOC_MINIMUM_SHARD_BYTES (8ULL * 64 * 64 * 64)
#endif
#define SLOTSBOXMALLOC_MAXIMUM_SHARDS 64

typedef struct {
    uint8_t level;
    uint8_t multiple;
} slotsboxmalloc_usage;

static inline uint16_t slotsboxmalloc_encode_capacity(uint8_t level, uint8_t multiple) {
    return (uint16_t)(((uint16_t)level << SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX) | multiple);
}
static inline uint16_t slotsboxmalloc_encode_usage(slotsboxmalloc_usage usage) {
    return slotsboxmalloc_encode_capacity(usage.level, usage.multiple);
}

static inline uint64_t slotsboxmalloc_slot_offset(uint8_t level, uint8_t slot) {
    return (uint64_t)slot << ((level - 1) * SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX + 3);
}

static inline slotsboxmalloc_usage slotsboxmalloc_round_request(uint64_t slot_count) {
    slotsboxmalloc_usage usage = {0, 0};
    if (slot_count == 0) return usage;
    if (slot_count <= SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS) { usage.level = 1; usage.multiple = (uint8_t)slot_count; return usage; }
    uint64_t minimum_slot_width = slot_count / SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS + (slot_count % SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS != 0);
    uint32_t exponent = (uint32_t)((64 - __builtin_clzll(minimum_slot_width - 1) + SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX - 1) / SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX);
    uint32_t shift = exponent * SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX;
    usage.level = (uint8_t)(exponent + 1);
    usage.multiple = (uint8_t)((slot_count >> shift) + ((slot_count & ((1ULL << shift) - 1)) != 0));
    return usage;
}

typedef struct {
    atomic_int lock;
    uint32_t   cached_node_plus_one[3];
    uint64_t   cached_base[3];
    uint8_t    padding[24];
} slotsboxmalloc_shard_lock;
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "atomic_int must be lock-free");
_Static_assert(sizeof(slotsboxmalloc_shard_lock) == 64, "slotsboxmalloc_shard_lock must be 64 bytes");

static inline void slotsboxmalloc_processor_pause(void) {
#ifdef __x86_64__
    __asm__ __volatile__("pause" ::: "memory");
#elif defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#endif
}

static inline void slotsboxmalloc_lock(slotsboxmalloc_shard_lock *lock) {
    for (;;) {
        if (atomic_load_explicit(&lock->lock, memory_order_relaxed) == 0) {
            int expected = 0;
            if (atomic_compare_exchange_weak_explicit(&lock->lock, &expected, 1,
                    memory_order_acquire, memory_order_relaxed))
                return;
        }
        slotsboxmalloc_processor_pause();
    }
}
static inline bool slotsboxmalloc_try_lock(slotsboxmalloc_shard_lock *lock) {
    if (atomic_load_explicit(&lock->lock, memory_order_relaxed) != 0) return false;
    int expected = 0;
    return atomic_compare_exchange_weak_explicit(&lock->lock, &expected, 1,
               memory_order_acquire, memory_order_relaxed);
}
static inline void slotsboxmalloc_unlock(slotsboxmalloc_shard_lock *lock) {
    atomic_store_explicit(&lock->lock, 0, memory_order_release);
}

#define SLOTSBOXMALLOC_FREE_SLOT 0
#define SLOTSBOXMALLOC_CHILD_NODE  1
#define SLOTSBOXMALLOC_OBJECT_START(length)   ((uint8_t)(0x40 | ((length) - 1)))
#define SLOTSBOXMALLOC_IS_OBJECT_START(s)  ((unsigned)((s) - 0x40) < SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS)
#define SLOTSBOXMALLOC_OBJECT_LENGTH(s) ((int)((s) & 0x3F) + 1)

typedef struct {
    uint64_t free_mask;
    uint64_t child_mask;
    int32_t  parent;
    int32_t  node_index;
    uint16_t maximum_child_capacity;
    uint8_t  level;
    uint8_t  longest_run;
    uint8_t  preferred_child;
    uint8_t  parent_slot;
    uint8_t  maximum_child_count;
    uint8_t  padding;
    uint8_t  states[SLOTSBOXMALLOC_SLOTS_PER_NODE];
    uint16_t child_capacity[SLOTSBOXMALLOC_SLOTS_PER_NODE];
    int32_t  children[SLOTSBOXMALLOC_SLOTS_PER_NODE];
} slotsboxmalloc_node;

typedef struct {
    uint8_t  magic[16];
    uint64_t data_size;
    uint64_t node_pool_size;
    uint32_t next_shard;
    uint8_t  shard_count;
    uint8_t  shard_mask;
    uint8_t  shard_shift;
} slotsboxmalloc_metadata;

int      slotsboxmalloc_initialize(void *metadata_memory, size_t metadata_size, size_t data_size);
uint64_t slotsboxmalloc_allocate(void *metadata_memory, size_t size);
void     slotsboxmalloc_free(void *metadata_memory, uint64_t object_offset);
uint64_t slotsboxmalloc_allocated_size(void *metadata_memory, uint64_t object_offset);
void    *slotsboxmalloc_data_pointer(void *metadata_memory, void *data_base, uint64_t object_offset);
size_t   slotsboxmalloc_metadata_size(size_t data_size, size_t node_pool_size);

#ifdef SLOTSBOXMALLOC_IMPLEMENTATION

#include <blockmalloc/blockmalloc.h>

static inline blocks_meta_t *slotsboxmalloc_pool_metadata(slotsboxmalloc_metadata *metadata, uint8_t shard) {
    return (blocks_meta_t *)((uint8_t *)(metadata + 1)) + shard;
}
static inline size_t slotsboxmalloc_lock_offset(uint8_t shards) {
    size_t offset = sizeof(slotsboxmalloc_metadata) + (size_t)shards * sizeof(blocks_meta_t);
    return shards > 1 ? (offset + 63) & ~(size_t)63 : offset;
}
static inline size_t slotsboxmalloc_header_size(uint8_t shards) {
    return slotsboxmalloc_lock_offset(shards) + (size_t)shards * sizeof(slotsboxmalloc_shard_lock);
}
static inline slotsboxmalloc_shard_lock *slotsboxmalloc_pool_lock(slotsboxmalloc_metadata *metadata, uint8_t shard) {
    return (slotsboxmalloc_shard_lock *)((uint8_t *)metadata + slotsboxmalloc_lock_offset(metadata->shard_count)) + shard;
}
static inline uint8_t *slotsboxmalloc_pool_memory(slotsboxmalloc_metadata *metadata, uint8_t shard) {
    return (uint8_t *)metadata + slotsboxmalloc_header_size(metadata->shard_count)
           + shard * metadata->node_pool_size;
}

typedef struct {
    blocks_meta_t *pool_metadata;
    slotsboxmalloc_shard_lock *lock;
    uint8_t *pool;
    slotsboxmalloc_node *nodes;
    int32_t last_node_index;
} slotsboxmalloc_context;

static inline slotsboxmalloc_context slotsboxmalloc_shard_context(slotsboxmalloc_metadata *metadata, uint8_t shard, slotsboxmalloc_shard_lock *lock) {
    slotsboxmalloc_context context;
    context.pool_metadata = slotsboxmalloc_pool_metadata(metadata, shard);
    context.lock = lock;
    context.pool = slotsboxmalloc_pool_memory(metadata, shard);
    context.nodes = (slotsboxmalloc_node *)(context.pool + block_payload_offset(context.pool_metadata, 0));
    context.last_node_index = -1;
    return context;
}
static inline uint8_t slotsboxmalloc_longest_free_run(uint64_t free_mask) {
    if (!free_mask) return 0;
    uint64_t upper_boundary = free_mask + (free_mask & (~free_mask + 1ULL));
    if (__builtin_expect((upper_boundary & (upper_boundary - 1ULL)) == 0, 1)) {
        int run_length = 64 - __builtin_clzll(free_mask) - __builtin_ctzll(free_mask);
        return (uint8_t)(run_length > SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS ? SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS : run_length);
    }
    uint64_t pairs  = free_mask   & (free_mask   >> 1);
    uint64_t fours  = pairs  & (pairs  >> 2);
    uint64_t eights  = fours  & (fours  >> 4);
    uint64_t sixteens = eights  & (eights  >> 8);
    uint64_t thirty_twos = sixteens & (sixteens >> 16);
    uint8_t best = 1;
    uint64_t candidates = free_mask, extended;
    if (thirty_twos) { candidates = thirty_twos; best += 32; }
    extended = (candidates >> 16) & sixteens; if (extended) { candidates = extended; best += 16; }
    extended = (candidates >> 8)  & eights;  if (extended) { candidates = extended; best += 8;  }
    extended = (candidates >> 4)  & fours;  if (extended) { candidates = extended; best += 4;  }
    extended = (candidates >> 2)  & pairs;  if (extended) { candidates = extended; best += 2;  }
    extended = (candidates >> 1)  & free_mask;   if (extended) { best += 1; }
    return best > SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS ? SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS : best;
}

static inline int slotsboxmalloc_find_free_run(uint64_t free_mask, int required_length) {
    uint64_t candidates = free_mask;
    int length = 1;
    while (length * 2 <= required_length) { candidates &= (candidates >> length); length *= 2; }
    if (length < required_length) candidates &= (candidates >> (required_length - length));
    return candidates ? (63 - __builtin_clzll(candidates)) : -1;
}

static inline uint16_t slotsboxmalloc_subtree_capacity(const slotsboxmalloc_node *box) {
    uint16_t own = box->longest_run ? slotsboxmalloc_encode_capacity(box->level, box->longest_run) : 0;
    return own > box->maximum_child_capacity ? own : box->maximum_child_capacity;
}

static inline void slotsboxmalloc_rescan_child_capacity(slotsboxmalloc_node *parent) {
    uint16_t maximum = 0;
    uint8_t count = 0;
    uint64_t remaining_children = parent->child_mask;
    while (remaining_children) {
        int i = __builtin_ctzll(remaining_children);
        remaining_children &= remaining_children - 1;
        uint16_t v = parent->child_capacity[i];
        if (v > maximum) { maximum = v; count = 1; }
        else if (v == maximum) count++;
    }
    parent->maximum_child_capacity = maximum;
    parent->maximum_child_count = count;
}

static inline void slotsboxmalloc_propagate_capacity(const slotsboxmalloc_context *context, slotsboxmalloc_node *box) {
    uint16_t capacity = slotsboxmalloc_subtree_capacity(box);
    while (box->parent >= 0) {
        slotsboxmalloc_node *parent = &context->nodes[box->parent];
        uint16_t old = parent->child_capacity[box->parent_slot];
        if (old == capacity) return;
        uint16_t previous_parent_capacity = slotsboxmalloc_subtree_capacity(parent);
        parent->child_capacity[box->parent_slot] = capacity;
        if (capacity > parent->maximum_child_capacity) {
            parent->maximum_child_capacity = capacity;
            parent->maximum_child_count = 1;
        } else if (capacity == parent->maximum_child_capacity) {
            parent->maximum_child_count++;
        } else if (old == parent->maximum_child_capacity && --parent->maximum_child_count == 0) {
            slotsboxmalloc_rescan_child_capacity(parent);
        }
        capacity = slotsboxmalloc_subtree_capacity(parent);
        if (capacity == previous_parent_capacity) return;
        box = parent;
    }
}

static inline void slotsboxmalloc_update_free_capacity(const slotsboxmalloc_context *context, slotsboxmalloc_node *box) {
    uint8_t old = box->longest_run;
    uint8_t longest_run = slotsboxmalloc_longest_free_run(box->free_mask);
    if (longest_run != old) {
        box->longest_run = longest_run;
        slotsboxmalloc_propagate_capacity(context, box);
    }
}

static inline void slotsboxmalloc_initialize_node(slotsboxmalloc_node *box, uint8_t level,
                                   int32_t parent, uint8_t parent_slot,
                                   int32_t node_index) {
    box->free_mask = ~0ULL;
    box->child_mask = 0;
    box->parent = parent;
    box->node_index = node_index;
    box->maximum_child_capacity = 0;
    box->level = level;
    box->longest_run = SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS;
    box->preferred_child = 0;
    box->parent_slot = parent_slot;
    box->maximum_child_count = 0;
    memset(box->states, 0, sizeof(box->states));
}

static bool slotsboxmalloc_reclaim_empty_nodes(const slotsboxmalloc_context *context, slotsboxmalloc_node *box) {
    bool any = false;
    uint64_t remaining_children = box->child_mask;
    while (remaining_children) {
        int i = __builtin_ctzll(remaining_children);
        remaining_children &= remaining_children - 1;
        slotsboxmalloc_node *child = &context->nodes[box->children[i]];
        if (child->child_mask) slotsboxmalloc_reclaim_empty_nodes(context, child);
        if (child->free_mask == ~0ULL && child->child_mask == 0) {
            int32_t child_index = child->node_index;
            uint8_t level = child->level;
            if (level >= 1 && level <= 3 && context->lock->cached_node_plus_one[level - 1] == (uint32_t)child_index + 1)
                context->lock->cached_node_plus_one[level - 1] = 0;
            blocks_free(context->pool_metadata, context->pool, (uint64_t)child_index);
            box->child_mask &= ~(1ULL << i);
            box->free_mask |= (1ULL << i);
            box->states[i] = SLOTSBOXMALLOC_FREE_SLOT;
            box->child_capacity[i] = 0;
            any = true;
        }
    }
    if (any) {
        slotsboxmalloc_rescan_child_capacity(box);
        box->preferred_child = box->child_mask ? (uint8_t)__builtin_ctzll(box->child_mask) : 0;
        box->longest_run = slotsboxmalloc_longest_free_run(box->free_mask);
        slotsboxmalloc_propagate_capacity(context, box);
    }
    return any;
}

static inline int slotsboxmalloc_allocate_object_slots(slotsboxmalloc_context *context, slotsboxmalloc_node *box, uint8_t length) {
    uint64_t free_mask = box->free_mask;
    if (!free_mask) return -1;
    uint64_t upper_boundary = free_mask + (free_mask & (~free_mask + 1ULL));
    if (__builtin_expect((upper_boundary & (upper_boundary - 1ULL)) == 0, 1)) {
        int end = 64 - __builtin_clzll(free_mask);
        int run_length = end - __builtin_ctzll(free_mask);
        if (run_length < (int)length) return -1;
        int start = end - (int)length;
        box->free_mask = free_mask & ~(((1ULL << length) - 1ULL) << start);
        box->states[start] = SLOTSBOXMALLOC_OBJECT_START(length);
        context->last_node_index = box->node_index;
        int remaining = run_length - (int)length;
        uint8_t longest_run = (uint8_t)(remaining > SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS ? SLOTSBOXMALLOC_MAXIMUM_OBJECT_SLOTS : remaining);
        if (longest_run != box->longest_run) {
            box->longest_run = longest_run;
            slotsboxmalloc_propagate_capacity(context, box);
        }
        return start;
    }
    int start = slotsboxmalloc_find_free_run(free_mask, length);
    if (start < 0) return -1;
    box->free_mask = free_mask & ~(((1ULL << length) - 1ULL) << start);
    box->states[start] = SLOTSBOXMALLOC_OBJECT_START(length);
    context->last_node_index = box->node_index;
    slotsboxmalloc_update_free_capacity(context, box);
    return start;
}

static inline void slotsboxmalloc_free_object_slots(const slotsboxmalloc_context *context, slotsboxmalloc_node *box, uint8_t start) {
    int length = SLOTSBOXMALLOC_OBJECT_LENGTH(box->states[start]);
    if (start + length > SLOTSBOXMALLOC_SLOTS_PER_NODE) return;
    box->states[start] = SLOTSBOXMALLOC_FREE_SLOT;
    box->free_mask |= (((1ULL << length) - 1ULL) << start);
    slotsboxmalloc_update_free_capacity(context, box);
}

static uint64_t slotsboxmalloc_find_allocation(slotsboxmalloc_context *context, slotsboxmalloc_node *box,
                               slotsboxmalloc_usage usage, uint16_t required_capacity) {
    if (usage.level == box->level) {
        int slot = slotsboxmalloc_allocate_object_slots(context, box, usage.multiple);
        if (slot < 0 && box->child_mask && slotsboxmalloc_reclaim_empty_nodes(context, box))
            slot = slotsboxmalloc_allocate_object_slots(context, box, usage.multiple);
        if (slot < 0) return SLOTSBOXMALLOC_ALLOCATION_FAILURE;
        return slotsboxmalloc_slot_offset(box->level, (uint8_t)slot);
    }
    if (usage.level > box->level) return SLOTSBOXMALLOC_ALLOCATION_FAILURE;

    if (box->maximum_child_capacity >= required_capacity) {
        int start = box->preferred_child;
        for (int part = 0; part < 2; part++) {
            uint64_t remaining_children = (part == 0)
                ? (box->child_mask & (~0ULL << start))
                : (box->child_mask & ((start == 0) ? 0ULL : ((1ULL << start) - 1)));
            while (remaining_children) {
                int i = __builtin_ctzll(remaining_children);
                remaining_children &= remaining_children - 1;
                if (box->child_capacity[i] < required_capacity) continue;
                uint64_t child_offset = slotsboxmalloc_find_allocation(context, &context->nodes[box->children[i]],
                                              usage, required_capacity);
                if (child_offset != SLOTSBOXMALLOC_ALLOCATION_FAILURE) {
                    if (box->preferred_child != (uint8_t)i) box->preferred_child = (uint8_t)i;
                    return slotsboxmalloc_slot_offset(box->level, (uint8_t)i) + child_offset;
                }
            }
        }
    }

    if (!box->free_mask || context->pool_metadata->capacity - context->pool_metadata->used_blocks <
        (uint64_t)(box->level - usage.level))
        return SLOTSBOXMALLOC_ALLOCATION_FAILURE;

    int64_t child_index = blocks_alloc(context->pool_metadata, context->pool);
    if (child_index < 0) return SLOTSBOXMALLOC_ALLOCATION_FAILURE;
    int slot = __builtin_ctzll(box->free_mask);
    box->free_mask &= ~(1ULL << slot);
    box->states[slot] = SLOTSBOXMALLOC_CHILD_NODE;
    box->children[slot] = (int32_t)child_index;
    slotsboxmalloc_node *child = &context->nodes[child_index];
    slotsboxmalloc_initialize_node(child, (uint8_t)(box->level - 1), box->node_index,
                   (uint8_t)slot, (int32_t)child_index);
    uint16_t child_capacity = slotsboxmalloc_subtree_capacity(child);
    box->child_capacity[slot] = child_capacity;
    box->child_mask |= (1ULL << slot);
    if (child_capacity > box->maximum_child_capacity) {
        box->maximum_child_capacity = child_capacity;
        box->maximum_child_count = 1;
    } else if (child_capacity == box->maximum_child_capacity) {
        box->maximum_child_count++;
    }
    slotsboxmalloc_update_free_capacity(context, box);

    uint64_t child_offset = slotsboxmalloc_find_allocation(context, child, usage, required_capacity);
    if (child_offset == SLOTSBOXMALLOC_ALLOCATION_FAILURE) {
        blocks_free(context->pool_metadata, context->pool, (uint64_t)child_index);
        box->child_mask &= ~(1ULL << slot);
        box->free_mask |= (1ULL << slot);
        box->states[slot] = SLOTSBOXMALLOC_FREE_SLOT;
        box->child_capacity[slot] = 0;
        slotsboxmalloc_rescan_child_capacity(box);
        box->longest_run = slotsboxmalloc_longest_free_run(box->free_mask);
        slotsboxmalloc_propagate_capacity(context, box);
        return SLOTSBOXMALLOC_ALLOCATION_FAILURE;
    }
    if (box->preferred_child != (uint8_t)slot) box->preferred_child = (uint8_t)slot;
    return slotsboxmalloc_slot_offset(box->level, (uint8_t)slot) + child_offset;
}

static inline slotsboxmalloc_node *slotsboxmalloc_find_object_node(const slotsboxmalloc_context *context, slotsboxmalloc_node *root,
                                           uint64_t object_offset, uint8_t *result_slot) {
    if (root->level == 0 || root->level > 10) return NULL;
    uint64_t unit = object_offset >> 3;
    slotsboxmalloc_node *node = root;
    int level = node->level;
    while (level >= 1) {
        uint32_t shift = (uint32_t)(level - 1) * SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX;
        uint8_t slot = (uint8_t)((unit >> shift) & SLOTSBOXMALLOC_SLOT_INDEX_MASK);
        if ((node->child_mask >> slot) & 1ULL) {
            node = &context->nodes[node->children[slot]];
            level--;
            continue;
        }
        uint8_t state = node->states[slot];
        if (SLOTSBOXMALLOC_IS_OBJECT_START(state) && (unit & ((1ULL << shift) - 1)) == 0
            && slot + SLOTSBOXMALLOC_OBJECT_LENGTH(state) <= SLOTSBOXMALLOC_SLOTS_PER_NODE) {
            *result_slot = slot;
            return node;
        }
        return NULL;
    }
    return NULL;
}

static inline uint8_t slotsboxmalloc_shards_for_data(size_t data_size) {
    return (data_size / SLOTSBOXMALLOC_MAXIMUM_SHARDS >= SLOTSBOXMALLOC_MINIMUM_SHARD_BYTES)
               ? (uint8_t)SLOTSBOXMALLOC_MAXIMUM_SHARDS : (uint8_t)1;
}

static inline bool slotsboxmalloc_valid_metadata(const slotsboxmalloc_metadata *metadata) {
    if (memcmp(metadata->magic, SLOTSBOXMALLOC_SIGNATURE, sizeof(SLOTSBOXMALLOC_SIGNATURE)) != 0) return false;
    if (metadata->shard_count != 1 && metadata->shard_count != SLOTSBOXMALLOC_MAXIMUM_SHARDS) return false;
    if (metadata->shard_mask != metadata->shard_count - 1) return false;
    if (metadata->shard_shift < 9 || metadata->shard_shift >= 64) return false;
    if (metadata->data_size == 0
        || (metadata->data_size >> metadata->shard_shift) != metadata->shard_count) return false;
    return metadata->node_pool_size >= sizeof(slotsboxmalloc_node) && (metadata->node_pool_size & 7) == 0;
}

#ifndef SLOTSBOXMALLOC_DISABLE_THREAD_LOCAL_STORAGE
typedef struct { const void *metadata; int16_t home; uint16_t miss; } slotsboxmalloc_thread_state;
static _Thread_local slotsboxmalloc_thread_state slotsboxmalloc_thread_local_state = {NULL, -1, 0};
#endif

static inline int slotsboxmalloc_next_home(slotsboxmalloc_metadata *metadata) {
    return (int)((__atomic_fetch_add(&metadata->next_shard, 1u, __ATOMIC_RELAXED) * 9u)
                 & metadata->shard_mask);
}

static inline int slotsboxmalloc_home_shard(slotsboxmalloc_metadata *metadata) {
    if (metadata->shard_count == 1) return 0;
#ifdef SLOTSBOXMALLOC_DISABLE_THREAD_LOCAL_STORAGE
    return slotsboxmalloc_next_home(metadata);
#else
    if (slotsboxmalloc_thread_local_state.metadata != (const void *)metadata || slotsboxmalloc_thread_local_state.home < 0
        || slotsboxmalloc_thread_local_state.home > metadata->shard_mask) {
        slotsboxmalloc_thread_local_state.metadata = (const void *)metadata;
        slotsboxmalloc_thread_local_state.home = (int16_t)slotsboxmalloc_next_home(metadata);
        slotsboxmalloc_thread_local_state.miss = 0;
    }
    return slotsboxmalloc_thread_local_state.home;
#endif
}

#define SLOTSBOXMALLOC_MINIMUM_NODES_PER_SHARD 32

int slotsboxmalloc_initialize(void *metadata_memory, size_t metadata_size, size_t data_size) {
    if (!metadata_memory || ((uintptr_t)metadata_memory & 7) != 0) return -1;
    if (metadata_size < slotsboxmalloc_header_size(1) || (data_size & 7) != 0) return -1;
    slotsboxmalloc_metadata *metadata = metadata_memory;
    if (memcmp(metadata->magic, (uint8_t[16]){0}, sizeof(metadata->magic)) != 0) return -1;

    uint64_t slots = data_size >> 3;
    if (slots < SLOTSBOXMALLOC_SLOTS_PER_NODE || (slots & (slots - 1)) != 0) return -1;
    if (__builtin_ctzll(slots) % SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX != 0) return -1;

    _Static_assert(sizeof(slotsboxmalloc_node) % 8 == 0, "node array must preserve alignment");
    uint8_t shards = slotsboxmalloc_shards_for_data(data_size);
    blocks_meta_t node_pool;
    for (;;) {
        const size_t header_size = slotsboxmalloc_header_size(shards);
        if (metadata_size >= header_size) {
            const size_t pool_size = ((metadata_size - header_size) / shards) & ~(size_t)7;
            if (blocks_init(&node_pool, pool_size, sizeof(slotsboxmalloc_node)) != 0) return -1;
            if (shards == 1 || node_pool.capacity >= SLOTSBOXMALLOC_MINIMUM_NODES_PER_SHARD) break;
        }
        shards = 1;
    }
    if (!node_pool.capacity || node_pool.capacity > (uint64_t)INT32_MAX + 1) return -1;

    memset(metadata, 0, slotsboxmalloc_header_size(shards));
    metadata->data_size = data_size;
    metadata->shard_count = shards;
    metadata->shard_mask = (uint8_t)(shards - 1);
    metadata->shard_shift = (uint8_t)__builtin_ctzll(data_size / shards);
    metadata->node_pool_size = node_pool.total_size;
    const uint8_t root_level = (uint8_t)(__builtin_ctzll(data_size / shards / 8) / SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX);
    for (uint8_t shard = 0; shard < shards; ++shard) {
        *slotsboxmalloc_pool_metadata(metadata, shard) = node_pool;
        slotsboxmalloc_context context = slotsboxmalloc_shard_context(metadata, shard, slotsboxmalloc_pool_lock(metadata, shard));
        if (blocks_alloc(context.pool_metadata, context.pool) != 0) return -1;
        slotsboxmalloc_initialize_node(context.nodes, root_level, -1, 255, 0);
    }

#ifndef SLOTSBOXMALLOC_DISABLE_THREAD_LOCAL_STORAGE
    if (slotsboxmalloc_thread_local_state.metadata == metadata)
        slotsboxmalloc_thread_local_state = (slotsboxmalloc_thread_state){NULL, -1, 0};
#endif
    memcpy(metadata->magic, SLOTSBOXMALLOC_SIGNATURE, sizeof(SLOTSBOXMALLOC_SIGNATURE));
    return 0;
}

static bool slotsboxmalloc_try_cached_node(slotsboxmalloc_context *context, slotsboxmalloc_node *root, slotsboxmalloc_usage usage,
                         uint16_t required_capacity, uint64_t *result_offset) {
    if (usage.level <= 3) {
        uint32_t cached_index = context->lock->cached_node_plus_one[usage.level - 1];
        if (cached_index != 0) {
            slotsboxmalloc_node *cached_node = &context->nodes[cached_index - 1];
            if (cached_node->level == usage.level && cached_node->longest_run >= usage.multiple) {
                int slot = slotsboxmalloc_allocate_object_slots(context, cached_node, usage.multiple);
                if (slot >= 0) {
                    *result_offset = context->lock->cached_base[usage.level - 1]
                               + slotsboxmalloc_slot_offset(usage.level, (uint8_t)slot);
                    return true;
                }
            }
        }
    }
    slotsboxmalloc_node *box = root;
    uint64_t base = 0;
    while (usage.level < box->level) {
        uint8_t preferred_slot = box->preferred_child;
        if (preferred_slot >= SLOTSBOXMALLOC_SLOTS_PER_NODE) return false;
        if ((box->child_mask & (1ULL << preferred_slot)) == 0) return false;
        if (box->child_capacity[preferred_slot] < required_capacity || box->children[preferred_slot] < 0) return false;
        uint8_t parent_level = box->level;
        slotsboxmalloc_node *child = &context->nodes[box->children[preferred_slot]];
        if ((uint8_t)(child->level + 1) != parent_level) return false;
        base += slotsboxmalloc_slot_offset(parent_level, preferred_slot);
        box = child;
    }
    if (usage.level != box->level) return false;
    int slot = slotsboxmalloc_allocate_object_slots(context, box, usage.multiple);
    if (slot < 0) return false;
    if (usage.level <= 3) {
        context->lock->cached_node_plus_one[usage.level - 1] = (uint32_t)box->node_index + 1;
        context->lock->cached_base[usage.level - 1] = base;
    }
    *result_offset = base + slotsboxmalloc_slot_offset(box->level, (uint8_t)slot);
    return true;
}

uint64_t slotsboxmalloc_allocate(void *metadata_memory, size_t size) {
    if (!metadata_memory || size == 0) return SLOTSBOXMALLOC_ALLOCATION_FAILURE;
    slotsboxmalloc_metadata *metadata = (slotsboxmalloc_metadata *)metadata_memory;
    if (!slotsboxmalloc_valid_metadata(metadata)) return SLOTSBOXMALLOC_ALLOCATION_FAILURE;
    uint64_t shard_bytes = 1ULL << metadata->shard_shift;
    if (size > shard_bytes - (shard_bytes >> SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX)) return SLOTSBOXMALLOC_ALLOCATION_FAILURE;

    slotsboxmalloc_usage usage = slotsboxmalloc_round_request((size >> 3) + ((size & 7) != 0));
    uint16_t required_capacity = slotsboxmalloc_encode_usage(usage);
    int shards = metadata->shard_count;
    int home = slotsboxmalloc_home_shard(metadata);
#ifndef SLOTSBOXMALLOC_DISABLE_THREAD_LOCAL_STORAGE
    bool home_full = false;
#endif

    for (int pass = 0; pass < 2; pass++) {
        for (int distance = 0; distance < shards; distance++) {
            int shard = (home + distance) & metadata->shard_mask;
            slotsboxmalloc_shard_lock *lock = slotsboxmalloc_pool_lock(metadata, (uint8_t)shard);
            if (pass == 0) { if (!slotsboxmalloc_try_lock(lock)) continue; }
            else slotsboxmalloc_lock(lock);

            slotsboxmalloc_context context = slotsboxmalloc_shard_context(metadata, (uint8_t)shard, lock);
            slotsboxmalloc_node *root = context.nodes;
            uint64_t offset = SLOTSBOXMALLOC_ALLOCATION_FAILURE;
            if (!slotsboxmalloc_try_cached_node(&context, root, usage, required_capacity, &offset)) {
                uint64_t available_nodes = context.pool_metadata->capacity - context.pool_metadata->used_blocks;
                if (root->child_mask && (slotsboxmalloc_subtree_capacity(root) < required_capacity ||
                    available_nodes < (uint64_t)(root->level - usage.level)))
                    slotsboxmalloc_reclaim_empty_nodes(&context, root);
                if (slotsboxmalloc_subtree_capacity(root) >= required_capacity)
                    offset = slotsboxmalloc_find_allocation(&context, root, usage, required_capacity);
                if (offset != SLOTSBOXMALLOC_ALLOCATION_FAILURE && usage.level <= 3) {
                    uint32_t node_shift = (uint32_t)usage.level * SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX + 3;
                    lock->cached_node_plus_one[usage.level - 1] = (uint32_t)context.last_node_index + 1;
                    lock->cached_base[usage.level - 1] = offset & ~((1ULL << node_shift) - 1);
                }
            }
            slotsboxmalloc_unlock(lock);

            if (offset != SLOTSBOXMALLOC_ALLOCATION_FAILURE) {
#ifndef SLOTSBOXMALLOC_DISABLE_THREAD_LOCAL_STORAGE
                if (distance == 0) {
                    slotsboxmalloc_thread_local_state.miss = 0;
                } else if (slotsboxmalloc_thread_local_state.metadata == (const void *)metadata
                           && (home_full || ++slotsboxmalloc_thread_local_state.miss >= 4)) {
                    slotsboxmalloc_thread_local_state.home = (int16_t)shard;
                    slotsboxmalloc_thread_local_state.miss = 0;
                }
#endif
                return ((uint64_t)shard << metadata->shard_shift) + offset;
            }
#ifndef SLOTSBOXMALLOC_DISABLE_THREAD_LOCAL_STORAGE
            if (distance == 0) home_full = true;
#endif
        }
    }
    return SLOTSBOXMALLOC_ALLOCATION_FAILURE;
}

static inline bool slotsboxmalloc_valid_offset(const slotsboxmalloc_metadata *metadata, uint64_t object_offset) {
    return slotsboxmalloc_valid_metadata(metadata) && (object_offset & 7) == 0
           && object_offset < metadata->data_size
           && (object_offset >> metadata->shard_shift) < metadata->shard_count;
}

static inline slotsboxmalloc_node *slotsboxmalloc_lookup_locked(slotsboxmalloc_metadata *metadata, uint64_t object_offset,
                                           slotsboxmalloc_context *context, slotsboxmalloc_shard_lock **result_lock,
                                           uint8_t *slot) {
    uint8_t shard = (uint8_t)(object_offset >> metadata->shard_shift);
    slotsboxmalloc_shard_lock *lock = slotsboxmalloc_pool_lock(metadata, shard);
    *result_lock = lock;
    slotsboxmalloc_lock(lock);
    *context = slotsboxmalloc_shard_context(metadata, shard, lock);
    uint64_t local_offset = object_offset & ((1ULL << metadata->shard_shift) - 1);
    for (uint8_t level = 1; level <= 2; level++) {
        uint32_t cached_index = lock->cached_node_plus_one[level - 1];
        if (!cached_index) continue;
        uint32_t shift = (uint32_t)(level - 1) * SLOTSBOXMALLOC_BITS_PER_SLOT_INDEX + 3;
        uint64_t relative_offset = local_offset - lock->cached_base[level - 1];
        if ((relative_offset & ~((uint64_t)SLOTSBOXMALLOC_SLOT_INDEX_MASK << shift)) == 0) {
            uint8_t cached_slot = (uint8_t)(relative_offset >> shift);
            slotsboxmalloc_node *cached_node = &context->nodes[cached_index - 1];
            uint8_t state = cached_node->states[cached_slot];
            if (cached_node->level == level && SLOTSBOXMALLOC_IS_OBJECT_START(state)
                && cached_slot + SLOTSBOXMALLOC_OBJECT_LENGTH(state) <= SLOTSBOXMALLOC_SLOTS_PER_NODE) {
                *slot = cached_slot;
                return cached_node;
            }
        }
    }
    return slotsboxmalloc_find_object_node(context, context->nodes, local_offset, slot);
}

void slotsboxmalloc_free(void *metadata_memory, uint64_t object_offset) {
    if (!metadata_memory) return;
    slotsboxmalloc_metadata *metadata = (slotsboxmalloc_metadata *)metadata_memory;
    if (!slotsboxmalloc_valid_offset(metadata, object_offset)) return;
    slotsboxmalloc_context context;
    slotsboxmalloc_shard_lock *lock;
    uint8_t slot = 0;
    slotsboxmalloc_node *node = slotsboxmalloc_lookup_locked(metadata, object_offset, &context, &lock, &slot);
    if (node) slotsboxmalloc_free_object_slots(&context, node, slot);
    slotsboxmalloc_unlock(lock);
}

uint64_t slotsboxmalloc_allocated_size(void *metadata_memory, uint64_t object_offset) {
    if (!metadata_memory) return 0;
    slotsboxmalloc_metadata *metadata = (slotsboxmalloc_metadata *)metadata_memory;
    if (!slotsboxmalloc_valid_offset(metadata, object_offset)) return 0;
    slotsboxmalloc_context context;
    slotsboxmalloc_shard_lock *lock;
    uint8_t slot = 0;
    slotsboxmalloc_node *node = slotsboxmalloc_lookup_locked(metadata, object_offset, &context, &lock, &slot);
    uint64_t capacity = 0;
    if (node) capacity = slotsboxmalloc_slot_offset(node->level, (uint8_t)SLOTSBOXMALLOC_OBJECT_LENGTH(node->states[slot]));
    slotsboxmalloc_unlock(lock);
    return capacity;
}

void *slotsboxmalloc_data_pointer(void *metadata_memory, void *data_base, uint64_t object_offset) {
    (void)metadata_memory;
    if (!data_base) return NULL;
    return (uint8_t *)data_base + object_offset;
}

size_t slotsboxmalloc_metadata_size(size_t data_size, size_t node_pool_size) {
    uint8_t shards = slotsboxmalloc_shards_for_data(data_size);
    const size_t header_size = slotsboxmalloc_header_size(shards);
    if (node_pool_size > (SIZE_MAX - header_size) / shards) return 0;
    return header_size + (size_t)shards * node_pool_size;
}

#endif

#endif

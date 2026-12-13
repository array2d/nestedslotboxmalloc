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
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NESTEDSLOTBOXMALLOC_SIGNATURE "nestedslotboxmalloc"

typedef struct {
    uint8_t level;
    uint8_t multiple;
} nestedslotboxmalloc_usage;

static inline uint16_t nestedslotboxmalloc_encode_capacity(uint8_t level, uint8_t multiple) {
    return (uint16_t)(((uint16_t)level << NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX) | multiple);
}
static inline uint16_t nestedslotboxmalloc_encode_usage(nestedslotboxmalloc_usage usage) {
    return nestedslotboxmalloc_encode_capacity(usage.level, usage.multiple);
}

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

#define NESTEDSLOTBOXMALLOC_FREE_SLOT 0
#define NESTEDSLOTBOXMALLOC_CHILD_NODE  1
#define NESTEDSLOTBOXMALLOC_OBJECT_START(length)   ((uint8_t)(0x40 | ((length) - 1)))
#define NESTEDSLOTBOXMALLOC_IS_OBJECT_START(s)  ((unsigned)((s) - 0x40) < NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS)
#define NESTEDSLOTBOXMALLOC_OBJECT_LENGTH(s) ((int)((s) & 0x3F) + 1)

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
    uint8_t  states[NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE];
    uint16_t child_capacity[NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE];
    int32_t  children[NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE];
} nestedslotboxmalloc_node;

typedef struct {
    uint8_t signature[sizeof(NESTEDSLOTBOXMALLOC_SIGNATURE)];
    pthread_mutex_t lock;
    uint64_t body_size;
    blocks_meta_t node_pool;
    uint32_t cached_node_plus_one[3];
    uint64_t cached_base[3];
} nestedslotboxmalloc_head;

_Static_assert(sizeof(nestedslotboxmalloc_node) % 8 == 0, "node array must preserve alignment");

typedef struct {
    nestedslotboxmalloc_head *head;
    uint8_t *pool;
    nestedslotboxmalloc_node *nodes;
    int32_t last_node_index;
} nestedslotboxmalloc_context;

static inline nestedslotboxmalloc_context nestedslotboxmalloc_tree(nestedslotboxmalloc_head *head) {
    uint8_t *pool = (uint8_t *)(head + 1);
    return (nestedslotboxmalloc_context){
        .head = head,
        .pool = pool,
        .nodes = (nestedslotboxmalloc_node *)(pool + block_payload_offset(&head->node_pool, 0)),
        .last_node_index = -1
    };
}

static inline void nestedslotboxmalloc_processor_pause(void) {
#ifdef __x86_64__
    __asm__ __volatile__("pause" ::: "memory");
#elif defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#endif
}

static int nestedslotboxmalloc_initialize_lock(pthread_mutex_t *lock) {
    pthread_mutexattr_t attributes;
    if (pthread_mutexattr_init(&attributes)) return -1;
    int error = pthread_mutexattr_setpshared(&attributes, PTHREAD_PROCESS_SHARED);
#ifdef __linux__
    if (!error) error = pthread_mutexattr_setrobust(&attributes, PTHREAD_MUTEX_ROBUST);
#endif
    if (!error) error = pthread_mutex_init(lock, &attributes);
    pthread_mutexattr_destroy(&attributes);
    return error;
}

static _Noreturn void nestedslotboxmalloc_lock_failure(int error) {
    fprintf(stderr, "nestedslotboxmalloc: cannot trust shared Head (%s). Stop users and rebuild from a consistent source.\n",
            strerror(error));
    abort();
}

static inline void nestedslotboxmalloc_lock(nestedslotboxmalloc_head *head) {
    int error = pthread_mutex_trylock(&head->lock);
    if (!error) return;
    for (unsigned delay = 16; error == EBUSY && delay <= 4096; delay *= 2) {
        for (unsigned step = 0; step < delay; ++step) nestedslotboxmalloc_processor_pause();
        error = pthread_mutex_trylock(&head->lock);
    }
    if (error == EBUSY) error = pthread_mutex_lock(&head->lock);
#ifdef __linux__
    if (error == EOWNERDEAD) pthread_mutex_unlock(&head->lock);
#endif
    if (error) nestedslotboxmalloc_lock_failure(error);
}

static inline void nestedslotboxmalloc_unlock(nestedslotboxmalloc_head *head) {
    int error = pthread_mutex_unlock(&head->lock);
    if (error) nestedslotboxmalloc_lock_failure(error);
}

static inline uint8_t nestedslotboxmalloc_longest_free_run(uint64_t free_mask) {
    if (!free_mask) return 0;
    uint64_t upper_boundary = free_mask + (free_mask & (~free_mask + 1ULL));
    if (__builtin_expect((upper_boundary & (upper_boundary - 1ULL)) == 0, 1)) {
        int run_length = 64 - __builtin_clzll(free_mask) - __builtin_ctzll(free_mask);
        return (uint8_t)(run_length > NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS ? NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS : run_length);
    }
    uint64_t pairs  = free_mask   & (free_mask   >> 1);
    uint64_t fours  = pairs  & (pairs  >> 2);
    uint64_t eights  = fours  & (fours  >> 4);
    uint64_t sixteens = eights  & (eights  >> 8);
    uint64_t thirty_twos = sixteens & (sixteens >> 16);
    uint8_t best = 1;
    uint64_t candidates = free_mask, extended;
    if (thirty_twos) { candidates = thirty_twos; best = 32; }
    extended = (candidates >> 16) & sixteens; if (extended) { candidates = extended; best += 16; }
    extended = (candidates >> 8)  & eights;  if (extended) { candidates = extended; best += 8;  }
    extended = (candidates >> 4)  & fours;  if (extended) { candidates = extended; best += 4;  }
    extended = (candidates >> 2)  & pairs;  if (extended) { candidates = extended; best += 2;  }
    extended = (candidates >> 1)  & free_mask;   if (extended) { best += 1; }
    return best > NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS ? NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS : best;
}

static inline int nestedslotboxmalloc_find_free_run(uint64_t free_mask, int required_length) {
    uint64_t candidates = free_mask;
    int length = 1;
    while (length * 2 <= required_length) { candidates &= (candidates >> length); length *= 2; }
    if (length < required_length) candidates &= (candidates >> (required_length - length));
    return candidates ? (63 - __builtin_clzll(candidates)) : -1;
}

static inline uint16_t nestedslotboxmalloc_subtree_capacity(const nestedslotboxmalloc_node *box) {
    uint16_t own = box->longest_run ? nestedslotboxmalloc_encode_capacity(box->level, box->longest_run) : 0;
    return own > box->maximum_child_capacity ? own : box->maximum_child_capacity;
}

static inline void nestedslotboxmalloc_rescan_child_capacity(nestedslotboxmalloc_node *parent) {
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

static inline void nestedslotboxmalloc_propagate_capacity(const nestedslotboxmalloc_context *context, nestedslotboxmalloc_node *box) {
    uint16_t capacity = nestedslotboxmalloc_subtree_capacity(box);
    while (box->parent >= 0) {
        nestedslotboxmalloc_node *parent = &context->nodes[box->parent];
        uint16_t old = parent->child_capacity[box->parent_slot];
        if (old == capacity) return;
        uint16_t previous_parent_capacity = nestedslotboxmalloc_subtree_capacity(parent);
        parent->child_capacity[box->parent_slot] = capacity;
        if (capacity > parent->maximum_child_capacity) {
            parent->maximum_child_capacity = capacity;
            parent->maximum_child_count = 1;
        } else if (capacity == parent->maximum_child_capacity) {
            parent->maximum_child_count++;
        } else if (old == parent->maximum_child_capacity && --parent->maximum_child_count == 0) {
            nestedslotboxmalloc_rescan_child_capacity(parent);
        }
        capacity = nestedslotboxmalloc_subtree_capacity(parent);
        if (capacity == previous_parent_capacity) return;
        box = parent;
    }
}

static inline void nestedslotboxmalloc_update_free_capacity(const nestedslotboxmalloc_context *context, nestedslotboxmalloc_node *box) {
    uint8_t old = box->longest_run;
    uint8_t longest_run = nestedslotboxmalloc_longest_free_run(box->free_mask);
    if (longest_run != old) {
        box->longest_run = longest_run;
        nestedslotboxmalloc_propagate_capacity(context, box);
    }
}

static inline void nestedslotboxmalloc_initialize_node(nestedslotboxmalloc_node *box, uint8_t level,
                                   int32_t parent, uint8_t parent_slot,
                                   int32_t node_index) {
    box->free_mask = ~0ULL;
    box->child_mask = 0;
    box->parent = parent;
    box->node_index = node_index;
    box->maximum_child_capacity = 0;
    box->level = level;
    box->longest_run = NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS;
    box->preferred_child = 0;
    box->parent_slot = parent_slot;
    box->maximum_child_count = 0;
    memset(box->states, 0, sizeof(box->states));
}

static bool nestedslotboxmalloc_reclaim_empty_nodes(const nestedslotboxmalloc_context *context, nestedslotboxmalloc_node *box) {
    bool any = false;
    uint64_t remaining_children = box->child_mask;
    while (remaining_children) {
        int i = __builtin_ctzll(remaining_children);
        remaining_children &= remaining_children - 1;
        nestedslotboxmalloc_node *child = &context->nodes[box->children[i]];
        if (child->child_mask) any |= nestedslotboxmalloc_reclaim_empty_nodes(context, child);
        if (child->free_mask == ~0ULL && child->child_mask == 0) {
            int32_t child_index = child->node_index;
            uint8_t level = child->level;
            if (level <= 3 && context->head->cached_node_plus_one[level - 1] == (uint32_t)child_index + 1)
                context->head->cached_node_plus_one[level - 1] = 0;
            blocks_free(&context->head->node_pool, context->pool, (uint64_t)child_index);
            box->child_mask &= ~(1ULL << i);
            box->free_mask |= (1ULL << i);
            box->states[i] = NESTEDSLOTBOXMALLOC_FREE_SLOT;
            box->child_capacity[i] = 0;
            any = true;
        }
    }
    if (any) {
        nestedslotboxmalloc_rescan_child_capacity(box);
        box->preferred_child = box->child_mask ? (uint8_t)__builtin_ctzll(box->child_mask) : 0;
        box->longest_run = nestedslotboxmalloc_longest_free_run(box->free_mask);
        nestedslotboxmalloc_propagate_capacity(context, box);
    }
    return any;
}

static inline int nestedslotboxmalloc_allocate_object_slots(nestedslotboxmalloc_context *context, nestedslotboxmalloc_node *box, uint8_t length) {
    if (box->longest_run < length) return -1;
    uint64_t free_mask = box->free_mask;
    uint64_t upper_boundary = free_mask + (free_mask & (~free_mask + 1ULL));
    if (__builtin_expect((upper_boundary & (upper_boundary - 1ULL)) == 0, 1)) {
        int end = 64 - __builtin_clzll(free_mask);
        int run_length = end - __builtin_ctzll(free_mask);
        int start = end - (int)length;
        box->free_mask = free_mask & ~(((1ULL << length) - 1ULL) << start);
        box->states[start] = NESTEDSLOTBOXMALLOC_OBJECT_START(length);
        context->last_node_index = box->node_index;
        int remaining = run_length - (int)length;
        uint8_t longest_run = (uint8_t)(remaining > NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS ? NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS : remaining);
        if (longest_run != box->longest_run) {
            box->longest_run = longest_run;
            nestedslotboxmalloc_propagate_capacity(context, box);
        }
        return start;
    }
    int start = nestedslotboxmalloc_find_free_run(free_mask, length);
    if (start < 0) return -1;
    box->free_mask = free_mask & ~(((1ULL << length) - 1ULL) << start);
    box->states[start] = NESTEDSLOTBOXMALLOC_OBJECT_START(length);
    context->last_node_index = box->node_index;
    nestedslotboxmalloc_update_free_capacity(context, box);
    return start;
}

static inline void nestedslotboxmalloc_free_object_slots(const nestedslotboxmalloc_context *context, nestedslotboxmalloc_node *box, uint8_t start) {
    int length = NESTEDSLOTBOXMALLOC_OBJECT_LENGTH(box->states[start]);
    if (start + length > NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE) return;
    box->states[start] = NESTEDSLOTBOXMALLOC_FREE_SLOT;
    box->free_mask |= (((1ULL << length) - 1ULL) << start);
    nestedslotboxmalloc_update_free_capacity(context, box);
}

static uint64_t nestedslotboxmalloc_find_allocation(nestedslotboxmalloc_context *context, nestedslotboxmalloc_node *box,
                               nestedslotboxmalloc_usage usage, uint16_t required_capacity) {
    if (usage.level == box->level) {
        int slot = nestedslotboxmalloc_allocate_object_slots(context, box, usage.multiple);
        if (slot < 0) return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
        return nestedslotboxmalloc_slot_offset(box->level, (uint8_t)slot);
    }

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
                uint64_t child_offset = nestedslotboxmalloc_find_allocation(context, &context->nodes[box->children[i]],
                                              usage, required_capacity);
                if (child_offset != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) {
                    if (box->preferred_child != (uint8_t)i) box->preferred_child = (uint8_t)i;
                    return nestedslotboxmalloc_slot_offset(box->level, (uint8_t)i) + child_offset;
                }
            }
        }
    }

    if (!box->free_mask || context->head->node_pool.capacity - context->head->node_pool.used_blocks <
        (uint64_t)(box->level - usage.level))
        return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;

    int64_t child_index = blocks_alloc(&context->head->node_pool, context->pool);
    if (child_index < 0) return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    int slot = __builtin_ctzll(box->free_mask);
    box->free_mask &= ~(1ULL << slot);
    box->states[slot] = NESTEDSLOTBOXMALLOC_CHILD_NODE;
    box->children[slot] = (int32_t)child_index;
    nestedslotboxmalloc_node *child = &context->nodes[child_index];
    nestedslotboxmalloc_initialize_node(child, (uint8_t)(box->level - 1), box->node_index,
                   (uint8_t)slot, (int32_t)child_index);
    uint16_t child_capacity = nestedslotboxmalloc_subtree_capacity(child);
    box->child_capacity[slot] = child_capacity;
    box->child_mask |= (1ULL << slot);
    if (child_capacity > box->maximum_child_capacity) {
        box->maximum_child_capacity = child_capacity;
        box->maximum_child_count = 1;
    } else if (child_capacity == box->maximum_child_capacity) {
        box->maximum_child_count++;
    }
    nestedslotboxmalloc_update_free_capacity(context, box);

    uint64_t child_offset = nestedslotboxmalloc_find_allocation(context, child, usage, required_capacity);
    if (child_offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) {
        blocks_free(&context->head->node_pool, context->pool, (uint64_t)child_index);
        box->child_mask &= ~(1ULL << slot);
        box->free_mask |= (1ULL << slot);
        box->states[slot] = NESTEDSLOTBOXMALLOC_FREE_SLOT;
        box->child_capacity[slot] = 0;
        nestedslotboxmalloc_rescan_child_capacity(box);
        box->longest_run = nestedslotboxmalloc_longest_free_run(box->free_mask);
        nestedslotboxmalloc_propagate_capacity(context, box);
        return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    }
    if (box->preferred_child != (uint8_t)slot) box->preferred_child = (uint8_t)slot;
    return nestedslotboxmalloc_slot_offset(box->level, (uint8_t)slot) + child_offset;
}

static inline nestedslotboxmalloc_node *nestedslotboxmalloc_find_object_node(const nestedslotboxmalloc_context *context, nestedslotboxmalloc_node *root,
                                           uint64_t object_offset, uint8_t *result_slot) {
    for (unsigned level = 1; level <= 3; ++level) {
        uint32_t cached = context->head->cached_node_plus_one[level - 1];
        if (!cached) continue;
        uint64_t relative = object_offset - context->head->cached_base[level - 1];
        unsigned shift = (level - 1) * NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX + 3;
        if (relative & ~((uint64_t)NESTEDSLOTBOXMALLOC_SLOT_INDEX_MASK << shift)) continue;
        nestedslotboxmalloc_node *box = &context->nodes[cached - 1];
        uint8_t slot = relative >> shift;
        if (NESTEDSLOTBOXMALLOC_IS_OBJECT_START(box->states[slot])) {
            *result_slot = slot;
            return box;
        }
    }
    uint64_t unit = object_offset >> 3;
    nestedslotboxmalloc_node *node = root;
    int level = node->level;
    while (level >= 1) {
        uint32_t shift = (uint32_t)(level - 1) * NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX;
        uint8_t slot = (uint8_t)((unit >> shift) & NESTEDSLOTBOXMALLOC_SLOT_INDEX_MASK);
        if ((node->child_mask >> slot) & 1ULL) {
            node = &context->nodes[node->children[slot]];
            level--;
            continue;
        }
        uint8_t state = node->states[slot];
        if (NESTEDSLOTBOXMALLOC_IS_OBJECT_START(state) && (unit & ((1ULL << shift) - 1)) == 0
            && slot + NESTEDSLOTBOXMALLOC_OBJECT_LENGTH(state) <= NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE) {
            *result_slot = slot;
            return node;
        }
        return NULL;
    }
    return NULL;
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
    nestedslotboxmalloc_initialize_node(context.nodes, exponent / NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX, -1, 0, 0);
    if (nestedslotboxmalloc_initialize_lock(&head->lock)) return -1;
    memcpy(head->signature, NESTEDSLOTBOXMALLOC_SIGNATURE, sizeof(head->signature));
    return 0;
}

void nestedslotboxmalloc_destroy(void *head_memory) {
    nestedslotboxmalloc_head *head = head_memory;
    int error = pthread_mutex_destroy(&head->lock);
    if (error) nestedslotboxmalloc_lock_failure(error);
    memset(head->signature, 0, sizeof(head->signature));
}

static inline bool nestedslotboxmalloc_initialized(const nestedslotboxmalloc_head *head) {
    return head && memcmp(head->signature, NESTEDSLOTBOXMALLOC_SIGNATURE, sizeof(head->signature)) == 0;
}

static inline void nestedslotboxmalloc_remember_box(nestedslotboxmalloc_head *head, unsigned level,
                                                   int32_t node_index, uint64_t offset) {
    if (level > 3) return;
    unsigned shift = level * NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX + 3;
    head->cached_node_plus_one[level - 1] = (uint32_t)node_index + 1;
    head->cached_base[level - 1] = offset & ~((1ULL << shift) - 1);
}

static uint64_t nestedslotboxmalloc_place_object(nestedslotboxmalloc_context *context, nestedslotboxmalloc_usage usage) {
    nestedslotboxmalloc_head *head = context->head;
    if (usage.level <= 3) {
        uint32_t cached_index = head->cached_node_plus_one[usage.level - 1];
        if (cached_index) {
            nestedslotboxmalloc_node *cached_node = &context->nodes[cached_index - 1];
            int slot = nestedslotboxmalloc_allocate_object_slots(context, cached_node, usage.multiple);
            if (slot >= 0)
                return head->cached_base[usage.level - 1] + nestedslotboxmalloc_slot_offset(usage.level, slot);
        }
    }

    nestedslotboxmalloc_node *root = context->nodes;
    uint16_t required_capacity = nestedslotboxmalloc_encode_usage(usage);
    uint64_t offset = NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    if (nestedslotboxmalloc_subtree_capacity(root) >= required_capacity)
        offset = nestedslotboxmalloc_find_allocation(context, root, usage, required_capacity);
    if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE && root->child_mask &&
        nestedslotboxmalloc_reclaim_empty_nodes(context, root))
        offset = nestedslotboxmalloc_find_allocation(context, root, usage, required_capacity);
    if (offset != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE)
        nestedslotboxmalloc_remember_box(head, usage.level, context->last_node_index, offset);
    return offset;
}

uint64_t nestedslotboxmalloc_allocate(void *head_memory, size_t size) {
    nestedslotboxmalloc_head *head = head_memory;
    if (!nestedslotboxmalloc_initialized(head) || !size || size > head->body_size - head->body_size / NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE)
        return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    nestedslotboxmalloc_usage usage = nestedslotboxmalloc_round_request((size + 7) / 8);
    nestedslotboxmalloc_lock(head);
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    uint64_t offset = nestedslotboxmalloc_place_object(&context, usage);
    nestedslotboxmalloc_unlock(head);
    return offset;
}

static inline bool nestedslotboxmalloc_valid_offset(const nestedslotboxmalloc_head *head, uint64_t offset) {
    return nestedslotboxmalloc_initialized(head) && !(offset & 7) && offset < head->body_size;
}

void nestedslotboxmalloc_free(void *head_memory, uint64_t object_offset) {
    nestedslotboxmalloc_head *head = head_memory;
    if (!nestedslotboxmalloc_valid_offset(head, object_offset)) return;
    nestedslotboxmalloc_lock(head);
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    uint8_t slot;
    nestedslotboxmalloc_node *node = nestedslotboxmalloc_find_object_node(&context, context.nodes, object_offset, &slot);
    if (node) {
        nestedslotboxmalloc_free_object_slots(&context, node, slot);
        nestedslotboxmalloc_remember_box(head, node->level, node->node_index, object_offset);
    }
    nestedslotboxmalloc_unlock(head);
}

uint64_t nestedslotboxmalloc_allocated_size(void *head_memory, uint64_t object_offset) {
    nestedslotboxmalloc_head *head = head_memory;
    if (!nestedslotboxmalloc_valid_offset(head, object_offset)) return 0;
    nestedslotboxmalloc_lock(head);
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    uint8_t slot;
    nestedslotboxmalloc_node *node = nestedslotboxmalloc_find_object_node(&context, context.nodes, object_offset, &slot);
    uint64_t capacity = node ? nestedslotboxmalloc_slot_offset(node->level, NESTEDSLOTBOXMALLOC_OBJECT_LENGTH(node->states[slot])) : 0;
    nestedslotboxmalloc_unlock(head);
    return capacity;
}

void *nestedslotboxmalloc_data_pointer(void *body, uint64_t object_offset) {
    return (uint8_t *)body + object_offset;
}

#endif

#endif

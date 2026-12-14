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

#define NESTEDSLOTBOXMALLOC_SIGNATURE "nestedslotbox:leaves"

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

enum {
    NESTEDSLOTBOXMALLOC_INLINE_LEAVES = 16,
    NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE = 24,
    NESTEDSLOTBOXMALLOC_DIRECT_SLOTS = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE
};

typedef struct {
    uint64_t free_mask;
    uint64_t object_starts;
} nestedslotboxmalloc_slots;

typedef union {
    struct {
        nestedslotboxmalloc_slots slots;
        uint64_t child_mask;
        int32_t parent;
        int32_t node_index;
        uint16_t maximum_child_capacity;
        uint8_t level;
        uint8_t longest_run;
        uint8_t preferred_child;
        uint8_t parent_slot;
        uint8_t maximum_child_count;
        uint16_t child_capacity[NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE];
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

_Static_assert(NESTEDSLOTBOXMALLOC_INLINE_LEAVES + 2 * NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE ==
               NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, "leaf groups must cover one box");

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

static inline void nestedslotboxmalloc_publish_capacity(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *parent, uint8_t slot, uint16_t capacity) {
    for (;;) {
        uint16_t old = parent->child_capacity[slot];
        if (old == capacity) return;
        uint16_t previous = nestedslotboxmalloc_subtree_capacity(parent);
        parent->child_capacity[slot] = capacity;
        if (capacity > parent->maximum_child_capacity) {
            parent->maximum_child_capacity = capacity;
            parent->maximum_child_count = 1;
        } else if (capacity == parent->maximum_child_capacity) {
            parent->maximum_child_count++;
        } else if (old == parent->maximum_child_capacity && --parent->maximum_child_count == 0) {
            nestedslotboxmalloc_rescan_child_capacity(parent);
        }
        capacity = nestedslotboxmalloc_subtree_capacity(parent);
        if (capacity == previous || parent->parent < 0) return;
        slot = parent->parent_slot;
        parent = &context->nodes[parent->parent];
    }
}

static inline void nestedslotboxmalloc_propagate_capacity(const nestedslotboxmalloc_context *context,
                                                          nestedslotboxmalloc_node *box) {
    if (box->parent >= 0)
        nestedslotboxmalloc_publish_capacity(context, &context->nodes[box->parent], box->parent_slot,
                                             nestedslotboxmalloc_subtree_capacity(box));
}

static inline void nestedslotboxmalloc_initialize_node(nestedslotboxmalloc_node *box, uint8_t level,
        int32_t parent, uint8_t parent_slot, int32_t node_index) {
    box->slots = (nestedslotboxmalloc_slots){UINT64_MAX, 0};
    box->child_mask = 0;
    box->parent = parent;
    box->node_index = node_index;
    box->maximum_child_capacity = 0;
    box->level = level;
    box->longest_run = NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS;
    box->preferred_child = 0;
    box->parent_slot = parent_slot;
    box->maximum_child_count = 0;
    if (level == 2) box->leaf_pages[0] = box->leaf_pages[1] = -1;
}

static inline nestedslotboxmalloc_slots *nestedslotboxmalloc_select_slots(
        const nestedslotboxmalloc_context *context, nestedslotboxmalloc_node *box, unsigned leaf) {
    if (leaf == NESTEDSLOTBOXMALLOC_DIRECT_SLOTS) return &box->slots;
    if (leaf < NESTEDSLOTBOXMALLOC_INLINE_LEAVES) return &box->inline_leaves[leaf];
    unsigned index = leaf - NESTEDSLOTBOXMALLOC_INLINE_LEAVES;
    int32_t page = box->leaf_pages[index / NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE];
    return &context->nodes[page].leaves[index % NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE];
}

static inline uint64_t nestedslotboxmalloc_page_mask(unsigned page) {
    return ((UINT64_C(1) << NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE) - 1)
           << (NESTEDSLOTBOXMALLOC_INLINE_LEAVES + page * NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE);
}

static inline void nestedslotboxmalloc_forget_box(nestedslotboxmalloc_head *head, unsigned level, int32_t index) {
    if (level <= 3 && head->cached_node_plus_one[level - 1] == (uint32_t)index + 1)
        head->cached_node_plus_one[level - 1] = 0;
}

static bool nestedslotboxmalloc_reclaim_empty_nodes(const nestedslotboxmalloc_context *context,
                                                   nestedslotboxmalloc_node *box) {
    uint64_t remaining = box->child_mask;
    bool reclaimed = false;
    while (remaining) {
        unsigned slot = __builtin_ctzll(remaining);
        remaining &= remaining - 1;
        if (box->level == 2) {
            if (nestedslotboxmalloc_select_slots(context, box, slot)->object_starts) continue;
            nestedslotboxmalloc_forget_box(context->head, 1, box->node_index);
        } else {
            int32_t index = box->children[slot];
            nestedslotboxmalloc_node *child = &context->nodes[index];
            if (child->child_mask) reclaimed |= nestedslotboxmalloc_reclaim_empty_nodes(context, child);
            if (child->slots.free_mask != UINT64_MAX) continue;
            nestedslotboxmalloc_forget_box(context->head, child->level, index);
            blocks_free(&context->head->node_pool, context->pool, index);
        }
        box->child_mask &= ~(UINT64_C(1) << slot);
        box->slots.free_mask |= UINT64_C(1) << slot;
        reclaimed = true;
    }
    if (!reclaimed) return false;
    if (box->level == 2) {
        for (unsigned page = 0; page < 2; ++page) {
            if (box->leaf_pages[page] < 0 || (box->child_mask & nestedslotboxmalloc_page_mask(page))) continue;
            blocks_free(&context->head->node_pool, context->pool, box->leaf_pages[page]);
            box->leaf_pages[page] = -1;
        }
    }
    nestedslotboxmalloc_rescan_child_capacity(box);
    box->preferred_child = box->child_mask ? (uint8_t)__builtin_ctzll(box->child_mask) : 0;
    box->longest_run = nestedslotboxmalloc_longest_free_run(box->slots.free_mask);
    nestedslotboxmalloc_propagate_capacity(context, box);
    return true;
}

static inline void nestedslotboxmalloc_update_slots(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box, unsigned leaf, uint8_t longest) {
    if (leaf != NESTEDSLOTBOXMALLOC_DIRECT_SLOTS) {
        nestedslotboxmalloc_publish_capacity(context, box, leaf,
                longest ? nestedslotboxmalloc_encode_capacity(1, longest) : 0);
    } else if (longest != box->longest_run) {
        box->longest_run = longest;
        nestedslotboxmalloc_propagate_capacity(context, box);
    }
}

static inline int nestedslotboxmalloc_allocate_slots(nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box, unsigned leaf, uint8_t length) {
    unsigned available = leaf == NESTEDSLOTBOXMALLOC_DIRECT_SLOTS ? box->longest_run :
                         (box->child_capacity[leaf] & NESTEDSLOTBOXMALLOC_SLOT_INDEX_MASK);
    if (available < length) return -1;
    nestedslotboxmalloc_slots *slots = nestedslotboxmalloc_select_slots(context, box, leaf);
    uint64_t free_mask = slots->free_mask;
    uint64_t boundary = free_mask + (free_mask & -free_mask);
    bool contiguous = (boundary & (boundary - 1)) == 0;
    unsigned start = contiguous ? 64 - __builtin_clzll(free_mask) - length :
                                  (unsigned)nestedslotboxmalloc_find_free_run(free_mask, length);
    slots->free_mask &= ~(((UINT64_C(1) << length) - 1) << start);
    slots->object_starts |= UINT64_C(1) << start;
    uint8_t longest = contiguous ? available + (free_mask == UINT64_MAX) - length :
                                  nestedslotboxmalloc_longest_free_run(slots->free_mask);
    nestedslotboxmalloc_update_slots(context, box, leaf, longest);
    context->last_node_index = box->node_index;
    return (int)start;
}

static inline void nestedslotboxmalloc_attach_child(const nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box, unsigned slot) {
    box->slots.free_mask &= ~(UINT64_C(1) << slot);
    box->child_mask |= UINT64_C(1) << slot;
    box->preferred_child = slot;
    box->longest_run = nestedslotboxmalloc_longest_free_run(box->slots.free_mask);
    uint16_t capacity = nestedslotboxmalloc_encode_capacity(box->level - 1, NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS);
    box->child_capacity[slot] = capacity;
    box->maximum_child_count = box->maximum_child_capacity == capacity ? box->maximum_child_count + 1 : 1;
    box->maximum_child_capacity = capacity;
    nestedslotboxmalloc_propagate_capacity(context, box);
}

static inline int nestedslotboxmalloc_create_leaf(nestedslotboxmalloc_context *context, nestedslotboxmalloc_node *box) {
    blocks_meta_t *pool = &context->head->node_pool;
    uint64_t candidates = box->slots.free_mask;
    if (pool->used_blocks == pool->capacity) {
        for (unsigned page = 0; page < 2; ++page)
            if (box->leaf_pages[page] < 0) candidates &= ~nestedslotboxmalloc_page_mask(page);
    }
    if (!candidates) return -1;
    unsigned slot = __builtin_ctzll(candidates);
    if (slot >= NESTEDSLOTBOXMALLOC_INLINE_LEAVES) {
        unsigned page = (slot - NESTEDSLOTBOXMALLOC_INLINE_LEAVES) / NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE;
        if (box->leaf_pages[page] < 0) box->leaf_pages[page] = (int32_t)blocks_alloc(pool, context->pool);
    }
    *nestedslotboxmalloc_select_slots(context, box, slot) = (nestedslotboxmalloc_slots){UINT64_MAX, 0};
    nestedslotboxmalloc_attach_child(context, box, slot);
    return (int)slot;
}

static uint64_t nestedslotboxmalloc_find_allocation(nestedslotboxmalloc_context *context,
        nestedslotboxmalloc_node *box, nestedslotboxmalloc_usage usage, uint16_t required_capacity) {
    if (usage.level == box->level) {
        int slot = nestedslotboxmalloc_allocate_slots(context, box, NESTEDSLOTBOXMALLOC_DIRECT_SLOTS, usage.multiple);
        return slot < 0 ? NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE : nestedslotboxmalloc_slot_offset(box->level, slot);
    }

    if (box->maximum_child_capacity >= required_capacity) {
        uint64_t remaining = box->child_mask;
        uint64_t preferred = remaining & (UINT64_MAX << box->preferred_child);
        while (remaining) {
            unsigned slot = __builtin_ctzll(preferred ? preferred : remaining);
            remaining &= ~(UINT64_C(1) << slot);
            preferred &= remaining;
            if (box->child_capacity[slot] < required_capacity) continue;
            uint64_t offset;
            if (box->level == 2) {
                int start = nestedslotboxmalloc_allocate_slots(context, box, slot, usage.multiple);
                offset = nestedslotboxmalloc_slot_offset(1, start);
            } else {
                offset = nestedslotboxmalloc_find_allocation(context, &context->nodes[box->children[slot]],
                                                              usage, required_capacity);
                if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) continue;
            }
            box->preferred_child = slot;
            return nestedslotboxmalloc_slot_offset(box->level, slot) + offset;
        }
    }
    if (!box->slots.free_mask) return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    if (box->level == 2) {
        int leaf = nestedslotboxmalloc_create_leaf(context, box);
        if (leaf < 0) return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
        int start = nestedslotboxmalloc_allocate_slots(context, box, leaf, usage.multiple);
        return nestedslotboxmalloc_slot_offset(2, leaf) + nestedslotboxmalloc_slot_offset(1, start);
    }
    blocks_meta_t *pool = &context->head->node_pool;
    unsigned target = usage.level == 1 ? 2 : usage.level;
    if (pool->capacity - pool->used_blocks < box->level - target)
        return NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE;
    unsigned slot = __builtin_ctzll(box->slots.free_mask);
    int32_t index = (int32_t)blocks_alloc(pool, context->pool);
    box->children[slot] = index;
    nestedslotboxmalloc_node *child = &context->nodes[index];
    nestedslotboxmalloc_initialize_node(child, box->level - 1, box->node_index, slot, index);
    nestedslotboxmalloc_attach_child(context, box, slot);
    return nestedslotboxmalloc_slot_offset(box->level, slot) +
           nestedslotboxmalloc_find_allocation(context, child, usage, required_capacity);
}

static inline unsigned nestedslotboxmalloc_cached_leaf(const nestedslotboxmalloc_node *box,
                                                       unsigned level, uint64_t offset) {
    return box->level == level ? NESTEDSLOTBOXMALLOC_DIRECT_SLOTS :
           (offset / nestedslotboxmalloc_slot_offset(2, 1)) & NESTEDSLOTBOXMALLOC_SLOT_INDEX_MASK;
}

typedef struct {
    nestedslotboxmalloc_node *box;
    nestedslotboxmalloc_slots *slots;
    uint64_t mask;
    unsigned leaf;
    unsigned level;
} nestedslotboxmalloc_object;

static inline bool nestedslotboxmalloc_find_object(const nestedslotboxmalloc_context *context,
        uint64_t offset, nestedslotboxmalloc_object *object) {
    nestedslotboxmalloc_node *box = context->nodes;
    for (unsigned level = 1; level <= 3; ++level) {
        uint32_t cached = context->head->cached_node_plus_one[level - 1];
        uint64_t relative = offset - context->head->cached_base[level - 1];
        if (cached && relative < nestedslotboxmalloc_slot_offset(level + 1, 1)) {
            box = &context->nodes[cached - 1];
            break;
        }
    }
    unsigned leaf = NESTEDSLOTBOXMALLOC_DIRECT_SLOTS;
    unsigned shift = (box->level - 1) * NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX + 3;
    unsigned start;
    for (;;) {
        start = (offset >> shift) & NESTEDSLOTBOXMALLOC_SLOT_INDEX_MASK;
        if (!(box->child_mask & (UINT64_C(1) << start))) break;
        shift -= NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX;
        if (box->level == 2) {
            leaf = start;
            start = (offset >> shift) & NESTEDSLOTBOXMALLOC_SLOT_INDEX_MASK;
            break;
        }
        box = &context->nodes[box->children[start]];
    }
    nestedslotboxmalloc_slots *slots = nestedslotboxmalloc_select_slots(context, box, leaf);
    uint64_t first = UINT64_C(1) << start;
    if (!(slots->object_starts & first) || (offset & ((UINT64_C(1) << shift) - 1))) return false;
    uint64_t boundaries = slots->free_mask | slots->object_starts;
    if (leaf == NESTEDSLOTBOXMALLOC_DIRECT_SLOTS) boundaries |= box->child_mask;
    uint64_t following = boundaries & -(first << 1);
    uint64_t next_boundary = following & -following;
    uint64_t mask = next_boundary - first;
    unsigned level = leaf == NESTEDSLOTBOXMALLOC_DIRECT_SLOTS ? box->level : 1;
    *object = (nestedslotboxmalloc_object){box, slots, mask, leaf, level};
    return true;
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
            uint64_t base = head->cached_base[usage.level - 1];
            unsigned leaf = nestedslotboxmalloc_cached_leaf(cached_node, usage.level, base);
            int slot = nestedslotboxmalloc_allocate_slots(context, cached_node, leaf, usage.multiple);
            if (slot >= 0)
                return base + nestedslotboxmalloc_slot_offset(usage.level, slot);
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
    nestedslotboxmalloc_object object;
    if (nestedslotboxmalloc_find_object(&context, object_offset, &object)) {
        object.slots->object_starts &= ~object.mask;
        object.slots->free_mask |= object.mask;
        nestedslotboxmalloc_update_slots(&context, object.box, object.leaf,
                                         nestedslotboxmalloc_longest_free_run(object.slots->free_mask));
        nestedslotboxmalloc_remember_box(head, object.level, object.box->node_index, object_offset);
    }
    nestedslotboxmalloc_unlock(head);
}

uint64_t nestedslotboxmalloc_allocated_size(void *head_memory, uint64_t object_offset) {
    nestedslotboxmalloc_head *head = head_memory;
    if (!nestedslotboxmalloc_valid_offset(head, object_offset)) return 0;
    nestedslotboxmalloc_lock(head);
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    nestedslotboxmalloc_object object;
    uint64_t capacity = 0;
    if (nestedslotboxmalloc_find_object(&context, object_offset, &object))
        capacity = nestedslotboxmalloc_slot_offset(object.level, __builtin_popcountll(object.mask));
    nestedslotboxmalloc_unlock(head);
    return capacity;
}

void *nestedslotboxmalloc_data_pointer(void *body, uint64_t object_offset) {
    return (uint8_t *)body + object_offset;
}

#endif

#endif

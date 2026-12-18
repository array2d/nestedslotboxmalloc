#define _GNU_SOURCE
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/resource.h>
#endif

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include <stdatomic.h>
#define BLOCKMALLOC_IMPLEMENTATION
#define NESTEDSLOTBOXMALLOC_IMPLEMENTATION
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>

static void set_search_offset(nestedslotboxmalloc_head *head, uint64_t offset) {
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
        for (unsigned group = 0; group < NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX; ++group)
            head->access[index].search_offsets[group] = offset;
}

static void check_grouped_search(void) {
    enum { slots = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, groups = NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX };
    size_t bytes = nestedslotboxmalloc_metadata_size(65536);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, 8 * slots, NESTEDSLOTBOXMALLOC_SEPARATE,
                                      NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    for (unsigned length = 1; length < slots; ++length) {
        unsigned group = nestedslotboxmalloc_search_group(length);
        if (group >= groups || length < (1u << group) || length >= (2u << group)) abort();
        set_search_offset(head, 0);
        uint64_t offset = nestedslotboxmalloc_allocate(head, 8 * length - 7);
        if (offset != 8 * (slots - length)) abort();
        unsigned hits = 0;
        for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
            for (unsigned current = 0; current < groups; ++current) {
                uint64_t position = head->access[index].search_offsets[current];
                if (!position) continue;
                if (current != group || position != offset) abort();
                ++hits;
            }
        if (hits != 1) abort();
        nestedslotboxmalloc_free(head, offset);
    }
    uint64_t middle = nestedslotboxmalloc_allocate(head, slots * 4);
    set_search_offset(head, 8 * (slots - 1));
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
        head->access[index].search_offsets[0] = 8;
    nestedslotboxmalloc_free(head, middle);
    unsigned rewound = 0;
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index) {
        uint64_t *starts = head->access[index].search_offsets;
        if (starts[0] != 8) abort();
        rewound += starts[1] == middle;
        for (unsigned group = 2; group < groups; ++group)
            if (starts[group] != starts[1]) abort();
    }
    if (middle != slots * 4 || rewound != 1) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void check_large_object_leaves(void) {
    enum { count = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, leaf = 8 * count, large = leaf / 2 + 8 };
    size_t bytes = nestedslotboxmalloc_metadata_size(1 << 20);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, count * leaf, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_SPREAD)) abort();
    nestedslotboxmalloc_node *root = nestedslotboxmalloc_tree(head).nodes;
    uint64_t offsets[count];
    for (unsigned index = 0; index < count; ++index) {
        offsets[index] = nestedslotboxmalloc_allocate(head, large);
        if (offsets[index] != (index + 1) * leaf - large) abort();
    }
    if (!nestedslotboxmalloc_all_free(root->large_object_leaves) ||
        nestedslotboxmalloc_allocate(head, large) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    set_search_offset(head, (count - 1) * leaf);
    uint64_t small = nestedslotboxmalloc_allocate(head, leaf - large);
    if (small != (count - 1) * leaf) abort();
    nestedslotboxmalloc_free(head, offsets[count - 1]);
    set_search_offset(head, leaf);
    if (nestedslotboxmalloc_allocate(head, large) != offsets[count - 1] ||
        !nestedslotboxmalloc_all_free(root->large_object_leaves)) abort();
    nestedslotboxmalloc_free(head, small);
    for (unsigned index = 0; index < count; ++index) nestedslotboxmalloc_free(head, offsets[index]);
    for (unsigned word = 0; word < NESTEDSLOTBOXMALLOC_WORDS; ++word)
        if (root->large_object_leaves[word]) abort();
    if (head->node_pool.used_blocks != 1) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void check_best_run(void) {
    const unsigned count = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    nestedslotboxmalloc_slots slots;
    uint64_t state = 20261218;
    for (unsigned sample = 0; sample < 512; ++sample) {
        for (unsigned word = 0; word < NESTEDSLOTBOXMALLOC_WORDS; ++word) {
            state = state * UINT64_C(6364136223846793005) + 1;
            uint64_t pattern = sample == 0 ? UINT64_MAX : state;
            if (sample % 2) pattern = ~(UINT64_C(1) << (state % 64));
            atomic_init(&slots.free_mask[word], pattern);
        }
        for (unsigned length = 1; length < count; length += 1 + length / 4) {
            unsigned shortest = count + 1, run = 0;
            int expected = -1;
            for (unsigned slot = 0; slot <= count; ++slot) {
                if (slot < count && (atomic_load(&slots.free_mask[slot / 64]) & nestedslotboxmalloc_bit(slot))) {
                    ++run;
                    continue;
                }
                if (run >= length && run <= shortest) {
                    shortest = run;
                    expected = (int)(slot - length);
                }
                run = 0;
            }
            nestedslotboxmalloc_fit result = nestedslotboxmalloc_best_run(&slots, length, NULL);
            if (result.start != expected || result.length != shortest) abort();
            unsigned longest = 0;
            for (unsigned slot = 0; slot < count; ++slot) {
                bool taken = expected >= 0 && slot >= (unsigned)expected && slot < (unsigned)expected + length;
                bool available = atomic_load(&slots.free_mask[slot / 64]) & nestedslotboxmalloc_bit(slot);
                run = available && !taken ? run + 1 : 0;
                if (run > longest) longest = run;
            }
            if (result.longest_remaining != longest) abort();
        }
    }
}

static void check_sibling_choice(nestedslotboxmalloc_placement placement, size_t unit) {
    size_t width = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE * unit;
    size_t bytes = nestedslotboxmalloc_metadata_size(65536);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    size_t body = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE * width;
    if (nestedslotboxmalloc_initialize(head, bytes, body, NESTEDSLOTBOXMALLOC_SEPARATE, placement)) abort();
    if (nestedslotboxmalloc_allocate(head, body - 3 * width) != 3 * width ||
        nestedslotboxmalloc_allocate(head, width - 6 * unit) != 6 * unit ||
        nestedslotboxmalloc_allocate(head, width - 3 * unit) != width + 3 * unit ||
        nestedslotboxmalloc_allocate(head, width - 3 * unit) != 2 * width + 3 * unit) abort();
    bool best = placement >= NESTEDSLOTBOXMALLOC_SIBLING_BEST_FIT;
    uint64_t offset = nestedslotboxmalloc_allocate(head, 2 * unit);
    if (offset != (best ? width + unit : 4 * unit)) abort();
    nestedslotboxmalloc_free(head, offset);
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
        for (unsigned group = 0; group < NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX; ++group)
            if (head->access[index].search_offsets[group]) abort();
    if (nestedslotboxmalloc_allocate(head, 3 * unit) != (best ? width : 3 * unit)) abort();
    if (nestedslotboxmalloc_allocate(head, 6 * unit) != (best ? 0 : NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE)) abort();
    nestedslotboxmalloc_free(head, best ? width : 3 * unit);
    if (best) nestedslotboxmalloc_free(head, 0);
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    context.access = nestedslotboxmalloc_enter(head);
    nestedslotboxmalloc_protect(context.access, 0);
    nestedslotboxmalloc_usage usage = nestedslotboxmalloc_round_request(2 * unit / 8);
    offset = nestedslotboxmalloc_find_allocation(&context, context.nodes, 0, usage, 0, NULL);
    if (offset != (best ? width + unit : 4 * unit) || context.access->protected_offset / width != offset / width) abort();
    nestedslotboxmalloc_leave(context.access);
    nestedslotboxmalloc_destroy(head);
    free(head);
}

#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
static void check_live_placement(unsigned level) {
    const unsigned count = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    size_t unit = nestedslotboxmalloc_slot_offset(level, 1);
    size_t width = unit * count;
    size_t bytes = nestedslotboxmalloc_metadata_size(65536);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, count * width, NESTEDSLOTBOXMALLOC_SEPARATE,
                                      NESTEDSLOTBOXMALLOC_LIVE_WEIGHTED_FIT)) abort();
    uint64_t reservation = nestedslotboxmalloc_allocate(head, (count - 2) * width);
    uint64_t first = nestedslotboxmalloc_allocate(head, 3 * unit - 1);
    uint64_t second = nestedslotboxmalloc_allocate(head, (count - 6) * unit);
    uint64_t third = nestedslotboxmalloc_allocate(head, (count - 4) * unit);
    if (reservation != 2 * width || first != width - 3 * unit || second != 3 * unit || third != width + 4 * unit ||
        nestedslotboxmalloc_live_count(head, level + 1, count - 2) != 1 ||
        nestedslotboxmalloc_live_count(head, level, 3) != 1 ||
        nestedslotboxmalloc_live_count(head, level, 1) != 0 ||
        nestedslotboxmalloc_live_count(head, level + 1, 1) != 0) abort();
    if (nestedslotboxmalloc_allocate(head, 5 * unit) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE ||
        nestedslotboxmalloc_live_count(head, level, 5) != 0) abort();
    uint64_t chosen = nestedslotboxmalloc_allocate(head, unit);
    if (chosen != width + 3 * unit || nestedslotboxmalloc_allocated_size(head, chosen) != unit ||
        nestedslotboxmalloc_live_count(head, level, 1) != 1) abort();
    nestedslotboxmalloc_free(head, chosen);
    nestedslotboxmalloc_free(head, first);
    nestedslotboxmalloc_free(head, second);
    nestedslotboxmalloc_free(head, third);
    nestedslotboxmalloc_free(head, reservation);
    if (nestedslotboxmalloc_live_count(head, level, 3) || nestedslotboxmalloc_live_count(head, level, 1) ||
        nestedslotboxmalloc_live_count(head, level + 1, count - 2)) abort();
    uint64_t loss[NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE + 2];
    for (unsigned size = 1; size < count; ++size)
        atomic_store(&head->live_objects[level - 1][size - 1], size);
    for (unsigned request = 1; request < count; request *= 3) {
        nestedslotboxmalloc_run_loss(head, (nestedslotboxmalloc_usage){level, request}, loss);
        for (unsigned length = request; length <= count; ++length) {
            uint64_t expected = 0;
            for (unsigned size = 1; size < count; ++size)
                expected += size * (length / size - (length - request) / size - request / size);
            if (loss[length] != expected) abort();
        }
    }
    nestedslotboxmalloc_destroy(head);
    free(head);
}
#endif

static void check_child_run_bound(void) {
    const size_t count = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    const size_t unit = count * 8, width = count * unit;
    size_t bytes = nestedslotboxmalloc_metadata_size(65536);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, count * width, NESTEDSLOTBOXMALLOC_SEPARATE,
                                      NESTEDSLOTBOXMALLOC_SIBLING_BEST_FIT)) abort();
    nestedslotboxmalloc_node *root = nestedslotboxmalloc_tree(head).nodes;
    if (nestedslotboxmalloc_allocate(head, (count - 1) * width) != width ||
        nestedslotboxmalloc_allocate(head, width - 4 * unit) != 4 * unit ||
        root->child_run_bound[0] != nestedslotboxmalloc_prefix_groups(4)) abort();
    if (nestedslotboxmalloc_allocate(head, 8) != unit - 8 ||
        nestedslotboxmalloc_allocate(head, 3 * unit) != unit ||
        nestedslotboxmalloc_allocate(head, unit - 8) != 0) abort();
    nestedslotboxmalloc_free(head, 0);
    nestedslotboxmalloc_free(head, unit - 8);
    if (nestedslotboxmalloc_allocate(head, unit) != 0 || root->child_run_bound[0]) abort();
    nestedslotboxmalloc_free(head, 0);
    nestedslotboxmalloc_free(head, unit);
    if (nestedslotboxmalloc_allocate(head, 4 * unit) != 0) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void check_placement(nestedslotboxmalloc_placement placement, size_t unit) {
    const size_t slots = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    const size_t width = slots * unit, gap = width / 8;
    size_t bytes = nestedslotboxmalloc_metadata_size(65536);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, slots * width, NESTEDSLOTBOXMALLOC_SEPARATE, placement)) abort();
    uint64_t tail = nestedslotboxmalloc_allocate(head, (slots - 2) * width);
    uint64_t first = nestedslotboxmalloc_allocate(head, width - gap);
    uint64_t second = nestedslotboxmalloc_allocate(head, width - gap);
    if (tail != 2 * width || first != gap || second != width + gap) abort();
    set_search_offset(head, 0);
    uint64_t first_small = nestedslotboxmalloc_allocate(head, gap / 2);
    bool spread = placement == NESTEDSLOTBOXMALLOC_SPREAD;
    unsigned group = spread ? 0 : nestedslotboxmalloc_search_group(gap / (2 * unit));
    uint64_t next = 0;
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
        next |= head->access[index].search_offsets[group];
    if (first_small != gap / 2 || next != (spread ? width : first_small)) abort();
    set_search_offset(head, next);
    uint64_t second_small = nestedslotboxmalloc_allocate(head, gap / 2);
    if (second_small != (spread ? width + gap / 2 : 0)) abort();
    uint64_t remaining = nestedslotboxmalloc_allocate(head, gap);
    if (remaining != (spread ? NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE : width)) abort();
    if (!spread) nestedslotboxmalloc_free(head, remaining);
    nestedslotboxmalloc_free(head, second_small);
    nestedslotboxmalloc_free(head, first_small);
    if (!spread) {
        set_search_offset(head, width);
        for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
            head->access[index].search_offsets[group] = 0;
        uint64_t short_run = nestedslotboxmalloc_allocate(head, gap / 2);
        uint64_t long_run = nestedslotboxmalloc_allocate(head, gap);
        if (short_run != gap / 2 || long_run != width) abort();
        nestedslotboxmalloc_free(head, short_run);
        nestedslotboxmalloc_free(head, long_run);
    }
    nestedslotboxmalloc_free(head, second);
    nestedslotboxmalloc_free(head, first);
    nestedslotboxmalloc_free(head, tail);
    if (head->node_pool.used_blocks != 1) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void check_remote_hole_reuse(nestedslotboxmalloc_placement placement) {
    const unsigned count = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    size_t body_size = 8 * count * count;
    size_t head_size = nestedslotboxmalloc_metadata_size(65536);
    void *head = mmap(NULL, head_size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (head == MAP_FAILED || nestedslotboxmalloc_initialize(head, head_size, body_size, NESTEDSLOTBOXMALLOC_SEPARATE, placement))
        abort();
    uint64_t occupied = nestedslotboxmalloc_allocate(head, body_size - 8 * count);
    uint64_t offsets[NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE];
    if (occupied == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    for (unsigned index = 0; index < count; ++index) {
        offsets[index] = nestedslotboxmalloc_allocate(head, 8);
        if (offsets[index] == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    }
    if (nestedslotboxmalloc_allocate(head, 8) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
    if (nestedslotboxmalloc_live_count(head, 1, 1) != count) abort();
#endif
    uint64_t hole = offsets[count / 2];
    for (unsigned step = 0; step < 2; ++step) {
        pid_t participant = fork();
        if (participant < 0) abort();
        if (!participant) {
            if (step == 0) nestedslotboxmalloc_free(head, hole);
            else if (nestedslotboxmalloc_allocate(head, 8) != hole) abort();
            _exit(0);
        }
        int status;
        if (waitpid(participant, &status, 0) != participant || status) abort();
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
        if (nestedslotboxmalloc_live_count(head, 1, 1) != count - 1 + step) abort();
#endif
    }
    for (unsigned index = 0; index < count; ++index) {
        if (nestedslotboxmalloc_allocated_size(head, offsets[index]) != 8) abort();
        nestedslotboxmalloc_free(head, offsets[index]);
    }
    nestedslotboxmalloc_free(head, occupied);
    nestedslotboxmalloc_destroy(head);
    munmap(head, head_size);
}

static void check_leaf_search(void) {
    enum { slots = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, leaf = 8 * slots };
    size_t bytes = nestedslotboxmalloc_metadata_size(16 * 1024);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, slots * leaf, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    if (nestedslotboxmalloc_allocate(head, (slots - 1) * leaf) != leaf) abort();
    for (unsigned end = leaf; end; end -= 8)
        if (nestedslotboxmalloc_allocate(head, 8) != end - 8) abort();
    unsigned middle = leaf / 2;
    nestedslotboxmalloc_free(head, middle - 8);
    nestedslotboxmalloc_free(head, middle + 8);
    if (nestedslotboxmalloc_allocate(head, 16) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    nestedslotboxmalloc_free(head, middle);
    if (nestedslotboxmalloc_allocate(head, 24) != middle - 8) abort();
    nestedslotboxmalloc_free(head, middle - 8);
    for (unsigned offset = 0; offset < leaf; offset += 8)
        if (offset < middle - 8 || offset > middle + 8) nestedslotboxmalloc_free(head, offset);
    if (nestedslotboxmalloc_allocate(head, leaf - 8) != 8) abort();
    nestedslotboxmalloc_free(head, 8);
    nestedslotboxmalloc_free(head, leaf);
    if (head->node_pool.used_blocks != 1) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void check_slot_count(void) {
    enum { slots = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, leaf = 8 * slots };
    size_t bytes = nestedslotboxmalloc_metadata_size(512 * 1024);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, leaf, NESTEDSLOTBOXMALLOC_SEPARATE,
                                      NESTEDSLOTBOXMALLOC_PLACEMENT_COUNT) != -1) abort();
    if (nestedslotboxmalloc_initialize(head, bytes, leaf * 2, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) != -1) abort();
    if (nestedslotboxmalloc_initialize(head, bytes, leaf, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    head->signature[sizeof(head->signature) - 2] ^= 1;
    if (nestedslotboxmalloc_allocate(head, 8) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    head->signature[sizeof(head->signature) - 2] ^= 1;
    if (head->slots_per_node != slots ||
        nestedslotboxmalloc_allocate(head, leaf - 7) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    for (unsigned end = 1; end <= slots; ++end) {
        if (end < slots && nestedslotboxmalloc_allocate(head, (slots - end) * 8) != end * 8) abort();
        for (unsigned length = 1; length <= end && length < slots; ++length) {
            uint64_t offset = nestedslotboxmalloc_allocate(head, length * 8 - 7);
            if (offset != (end - length) * 8 || nestedslotboxmalloc_allocated_size(head, offset) != length * 8)
                abort();
            if (length > 1 && nestedslotboxmalloc_allocated_size(head, offset + 8)) abort();
            nestedslotboxmalloc_free(head, offset);
            if (nestedslotboxmalloc_allocated_size(head, offset)) abort();
        }
        if (end < slots) {
            if (nestedslotboxmalloc_allocated_size(head, end * 8) != (slots - end) * 8) abort();
            nestedslotboxmalloc_free(head, end * 8);
        }
    }
    nestedslotboxmalloc_destroy(head);

    if (nestedslotboxmalloc_initialize(head, bytes, slots * leaf, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    for (unsigned slot = 0; slot < slots; ++slot)
        if (nestedslotboxmalloc_allocate(head, leaf - 8) != slot * leaf + 8) abort();
    if (nestedslotboxmalloc_allocate(head, leaf) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    for (unsigned index = 0; index < slots; ++index) {
        uint64_t offset = ((index * 37) % slots) * leaf + 8;
        if (nestedslotboxmalloc_allocated_size(head, offset) != leaf - 8) abort();
        nestedslotboxmalloc_free(head, offset);
    }
    if (head->node_pool.used_blocks != 1) abort();
    if (nestedslotboxmalloc_allocate(head, (slots - 1) * leaf) != leaf ||
        nestedslotboxmalloc_allocate(head, 8) != leaf - 8 ||
        nestedslotboxmalloc_allocated_size(head, leaf) != (slots - 1) * leaf) abort();
    nestedslotboxmalloc_free(head, leaf);
    nestedslotboxmalloc_free(head, leaf - 8);
    if (head->node_pool.used_blocks != 1 || !nestedslotboxmalloc_all_free(nestedslotboxmalloc_tree(head).nodes->slots.free_mask))
        abort();
    nestedslotboxmalloc_destroy(head);

    size_t maximum_body = 8;
    while (maximum_body <= SIZE_MAX / slots) maximum_body *= slots;
    if (nestedslotboxmalloc_initialize(head, bytes, maximum_body, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    for (size_t width = 8; width < maximum_body; width *= slots) {
        uint64_t offset = nestedslotboxmalloc_allocate(head, width);
        if (offset != (slots - 1) * width || nestedslotboxmalloc_allocated_size(head, offset) != width) abort();
        nestedslotboxmalloc_free(head, offset);
        if (head->node_pool.used_blocks != 1 || nestedslotboxmalloc_allocated_size(head, offset)) abort();
    }
    nestedslotboxmalloc_destroy(head);
    free(head);
}

#define META_SIZE (16 * 1024 * 1024)
#define DATA_SIZE (8ULL << (24 / NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX * NESTEDSLOTBOXMALLOC_BITS_PER_SLOT_INDEX))
#define UNITS (DATA_SIZE / 8)
#define LIVE 1024

static const size_t SZS[] = {1, 5, 8, 9, 16, 64, 100, 512, 1000, 4096, 8192, 16384, 65536, 200000, 1000000};
#define NSZS (sizeof(SZS) / sizeof(SZS[0]))

static uint8_t *g_meta, *g_data;
static _Atomic uint8_t *g_claim;
static _Atomic long g_err, g_phaseb_fail, g_alloc_ok;

static uint64_t rng(uint64_t *s) {
    uint64_t x = *s; x ^= x >> 12; x ^= x << 25; x ^= x >> 27; *s = x;
    return x * 2685821657736338717ULL;
}

static uint64_t expect_cap(size_t sz) {
    uint64_t n = (sz + 7) / 8;
    uint64_t base = 1;
    while ((NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE - 1) * base < n) base *= NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    return ((n + base - 1) / base) * base * 8;
}

typedef struct { uint64_t off, cap, tag; } ent_t;

static void verify_and_free(ent_t *e, uint8_t owner) {
    if (nestedslotboxmalloc_allocated_size(g_meta, e->off) != e->cap) g_err++;
    uint64_t u0 = e->off / 8, un = e->cap / 8;
    for (uint64_t u = u0; u < u0 + un; u++)
        if (atomic_load_explicit(&g_claim[u], memory_order_relaxed) != owner) { g_err++; return; }
    uint64_t v0, v1;
    memcpy(&v0, g_data + e->off, 8);
    memcpy(&v1, g_data + e->off + e->cap - 8, 8);
    if (v0 != e->tag || v1 != e->tag) g_err++;
    for (uint64_t u = u0; u < u0 + un; u++)
        atomic_store_explicit(&g_claim[u], 0, memory_order_relaxed);
    nestedslotboxmalloc_free(g_meta, e->off);
}

typedef struct { int tid, iters; } targ_t;

static void *churn_worker(void *a) {
    targ_t *t = (targ_t *)a;
    uint8_t owner = (uint8_t)(t->tid + 1);
    uint64_t rs = 0x1234567ULL + (uint64_t)t->tid * 0x9e3779b9ULL;
    ent_t *live = calloc(LIVE, sizeof(ent_t));
    if (!live) { g_err++; return NULL; }
    long ok = 0;
    int nl = 0;
    for (int i = 0; i < t->iters; i++) {
        if (nl > 0 && (nl == LIVE || (rng(&rs) & 1))) {
            int idx = (int)(rng(&rs) % (uint64_t)nl);
            verify_and_free(&live[idx], owner);
            live[idx] = live[--nl];
            continue;
        }
        size_t req = SZS[rng(&rs) % NSZS];
        uint64_t off = nestedslotboxmalloc_allocate(g_meta, req);
        if (off == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) continue;
        ok++;
        uint64_t cap = nestedslotboxmalloc_allocated_size(g_meta, off);
        uint64_t exp = expect_cap(req);
        if (cap != exp || off + cap > DATA_SIZE || (off & 7)) {
            printf("BAD cap req=%zu off=%lu cap=%lu exp=%lu\n",
                   req, (unsigned long)off, (unsigned long)cap, (unsigned long)exp);
            g_err++; nestedslotboxmalloc_free(g_meta, off); continue;
        }
        uint64_t u0 = off / 8, un = cap / 8;
        for (uint64_t u = u0; u < u0 + un; u++) {
            uint8_t exp = 0;
            if (!atomic_compare_exchange_strong_explicit(&g_claim[u], &exp, owner,
                    memory_order_relaxed, memory_order_relaxed)) {
                printf("OVERLAP unit=%lu off=%lu held=%d\n", (unsigned long)u, (unsigned long)off, exp);
                g_err++;
            }
        }
        uint64_t tag = rng(&rs);
        memcpy(g_data + off, &tag, 8);
        memcpy(g_data + off + cap - 8, &tag, 8);
        live[nl++] = (ent_t){off, cap, tag};
    }
    for (int i = 0; i < nl; i++) verify_and_free(&live[i], owner);
    free(live);
    g_alloc_ok += ok;
    return NULL;
}

static void *allocfree_worker(void *a) {
    targ_t *t = (targ_t *)a;
    static const size_t szs[] = {8, 64, 512, 4096};
    long fail = 0;
    for (int i = 0; i < t->iters; i++) {
        uint64_t off = nestedslotboxmalloc_allocate(g_meta, szs[i & 3]);
        if (off == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) { fail++; continue; }
        nestedslotboxmalloc_free(g_meta, off);
    }
    g_phaseb_fail += fail;
    return NULL;
}

static void spawn_threads(void *(*fn)(void *), int nthr, int iters) {
    pthread_t *tids = malloc((size_t)nthr * sizeof(pthread_t));
    targ_t *args = malloc((size_t)nthr * sizeof(targ_t));
    if (!tids || !args) { g_err++; free(tids); free(args); return; }
    int created = 0;
    for (int i = 0; i < nthr; i++) {
        args[i] = (targ_t){i, iters};
        if (pthread_create(&tids[i], NULL, fn, &args[i]) != 0) { g_err++; break; }
        created++;
    }
    for (int i = 0; i < created; i++)
        if (pthread_join(tids[i], NULL) != 0) g_err++;
    free(tids); free(args);
}

static void preflight(void) {
    for (size_t i = 0; i < NSZS; i++) {
        uint64_t off = nestedslotboxmalloc_allocate(g_meta, SZS[i]);
        if (off == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) { printf("preflight alloc %zu failed\n", SZS[i]); g_err++; continue; }
        if (nestedslotboxmalloc_allocated_size(g_meta, off) != expect_cap(SZS[i])) g_err++;
        nestedslotboxmalloc_free(g_meta, off);
    }
}

static void run_phase(const char *name, void *(*fn)(void *), int nthr, int iters,
                      nestedslotboxmalloc_placement placement) {
    memset(g_meta, 0, META_SIZE);
    if (nestedslotboxmalloc_initialize(g_meta, META_SIZE, DATA_SIZE, NESTEDSLOTBOXMALLOC_SEPARATE, placement) != 0) { printf("%s: init fail\n", name); g_err++; return; }
    if (fn == churn_worker) preflight();
    for (uint64_t u = 0; u < UNITS; u++)
        atomic_store_explicit(&g_claim[u], 0, memory_order_relaxed);
    g_alloc_ok = 0;
    spawn_threads(fn, nthr, iters);
    if (fn == churn_worker && g_alloc_ok == 0) {
        printf("%s: no successful allocations\n", name);
        g_err++;
    }
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
    for (unsigned level = 1; level <= NESTEDSLOTBOXMALLOC_MAXIMUM_LEVEL; ++level)
        for (unsigned slots = 1; slots <= NESTEDSLOTBOXMALLOC_MAXIMUM_OBJECT_SLOTS; ++slots)
            if (nestedslotboxmalloc_live_count(g_meta, level, slots)) abort();
#endif
    long leaked = 0;
    for (uint64_t u = 0; u < UNITS; u++)
        if (atomic_load_explicit(&g_claim[u], memory_order_relaxed)) leaked++;
    if (leaked) { printf("%s: leaked_units=%ld\n", name, leaked); g_err++; }
    nestedslotboxmalloc_destroy(g_meta);
    printf("%s done (errors so far=%ld)\n", name, (long)g_err);
}

#if NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE == 64

static void phase_edges(void) {
    memset(g_meta, 0, META_SIZE);
    if (nestedslotboxmalloc_initialize(g_meta, META_SIZE, DATA_SIZE, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) != 0) { printf("edges: init fail\n"); g_err++; return; }
    const size_t bad[] = {0, SIZE_MAX, SIZE_MAX - 3, DATA_SIZE / 64 * 63 + 1};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        if (nestedslotboxmalloc_allocate(g_meta, bad[i]) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) { printf("edges: alloc %zu must fail\n", bad[i]); g_err++; }
    uint64_t off = nestedslotboxmalloc_allocate(g_meta, DATA_SIZE / 64 * 63);
    if (off == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE || nestedslotboxmalloc_allocated_size(g_meta, off) != DATA_SIZE / 64 * 63) g_err++;
    if (off != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) nestedslotboxmalloc_free(g_meta, off);
    off = nestedslotboxmalloc_allocate(g_meta, 512);
    if (off == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) { g_err++; return; }
    if (nestedslotboxmalloc_allocated_size(g_meta, off + 8) != 0) g_err++;
    nestedslotboxmalloc_free(g_meta, off + 8);
    if (nestedslotboxmalloc_allocated_size(g_meta, off) != 512) g_err++;
    nestedslotboxmalloc_free(g_meta, off);
    off = nestedslotboxmalloc_allocate(g_meta, 8);
    if (off == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) { g_err++; return; }
    nestedslotboxmalloc_free(g_meta, off + 3);
    if (nestedslotboxmalloc_allocated_size(g_meta, off) != 8) g_err++;
    nestedslotboxmalloc_free(g_meta, off);
    if (nestedslotboxmalloc_allocated_size(g_meta, off) != 0) g_err++;
    nestedslotboxmalloc_free(g_meta, off);
    if (nestedslotboxmalloc_initialize(g_meta, META_SIZE, DATA_SIZE, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) == 0) g_err++;
    g_meta[0] ^= 1;
    if (nestedslotboxmalloc_initialize(g_meta, META_SIZE, DATA_SIZE, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) == 0) g_err++;
    if (nestedslotboxmalloc_allocate(g_meta, 8) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) g_err++;
    if (nestedslotboxmalloc_allocated_size(g_meta, off) != 0) g_err++;
    nestedslotboxmalloc_free(g_meta, off);
    g_meta[0] ^= 1;
    nestedslotboxmalloc_destroy(g_meta);
    uint8_t *tiny = calloc(1, 8);
    if (!tiny || nestedslotboxmalloc_initialize(tiny, 8, DATA_SIZE, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) == 0) g_err++;
    free(tiny);
    printf("D edges done (errors so far=%ld)\n", (long)g_err);
}

static void phase_small_arenas(void) {
    static const size_t datas[] = {512, 32768, 2097152};
    for (size_t d = 0; d < sizeof(datas) / sizeof(datas[0]); d++) {
        size_t ms = nestedslotboxmalloc_metadata_size(256 * 1024);
        uint8_t *m = calloc(1, ms);
        if (!m) { g_err++; continue; }
        if (nestedslotboxmalloc_initialize(m, ms, datas[d], NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) != 0) { printf("small %zu: init fail\n", datas[d]); g_err++; free(m); continue; }
        size_t maxsz = datas[d] / 64 * 63;
        uint64_t o1 = nestedslotboxmalloc_allocate(m, 504), o2 = (datas[d] > 512) ? nestedslotboxmalloc_allocate(m, 504) : 0;
        if (o1 == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE || o2 == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) g_err++;
        if (o1 != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) nestedslotboxmalloc_free(m, o1);
        if (datas[d] > 512 && o2 != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) nestedslotboxmalloc_free(m, o2);
        uint64_t off = nestedslotboxmalloc_allocate(m, maxsz);
        if (off == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE || nestedslotboxmalloc_allocated_size(m, off) != expect_cap(maxsz)) g_err++;
        if (off != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) nestedslotboxmalloc_free(m, off);
        nestedslotboxmalloc_destroy(m);
        free(m);
    }
    uint8_t *m = calloc(1, 1 << 20);
    if (!m) { g_err++; return; }
    if (nestedslotboxmalloc_initialize(m, 1 << 20, 1000, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) == 0) g_err++;
    memset(m, 0, 1 << 20);
    if (nestedslotboxmalloc_initialize(m, 1 << 20, 8, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) == 0) g_err++;
    free(m);
    if (nestedslotboxmalloc_metadata_size(SIZE_MAX) != 0) g_err++;
    printf("E small arenas done (errors so far=%ld)\n", (long)g_err);
}

static void check_contiguous_layout(void) {
    const size_t body_size = 32768;
    const size_t head_size = nestedslotboxmalloc_metadata_size(4096);
    const size_t region_size = head_size + body_size;
    uint8_t *region = calloc(1, region_size + 16);
    if (!region) abort();
    uint8_t *head = region + 8;
    memset(region, 0x39, 8);
    memset(head + head_size, 0xa5, body_size + 8);
    const nestedslotboxmalloc_layout layout = NESTEDSLOTBOXMALLOC_CONTIGUOUS;
    if (nestedslotboxmalloc_initialize(head, region_size, body_size, (nestedslotboxmalloc_layout)2, NESTEDSLOTBOXMALLOC_BIN_PACKING) != -1 ||
        nestedslotboxmalloc_initialize(head, body_size - 8, body_size, layout, NESTEDSLOTBOXMALLOC_BIN_PACKING) != -1 ||
        nestedslotboxmalloc_initialize(head, body_size, body_size, layout, NESTEDSLOTBOXMALLOC_BIN_PACKING) != -1 ||
        nestedslotboxmalloc_initialize(head, region_size - 1, body_size, layout, NESTEDSLOTBOXMALLOC_BIN_PACKING) != -1 ||
        nestedslotboxmalloc_initialize(head + 1, region_size, body_size, layout, NESTEDSLOTBOXMALLOC_BIN_PACKING) != -1 ||
        nestedslotboxmalloc_initialize(head, region_size, body_size - 8, layout, NESTEDSLOTBOXMALLOC_BIN_PACKING) != -1 ||
        nestedslotboxmalloc_initialize(head, region_size, SIZE_MAX, layout, NESTEDSLOTBOXMALLOC_BIN_PACKING) != -1) g_err++;

    if (nestedslotboxmalloc_initialize(head, region_size, body_size, layout, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    uint8_t *body = head + head_size;
    if (((nestedslotboxmalloc_head *)head)->node_pool.total_size != 4096 ||
        nestedslotboxmalloc_initialize(head, region_size, body_size, layout, NESTEDSLOTBOXMALLOC_BIN_PACKING) != -1) g_err++;
    uint64_t small = nestedslotboxmalloc_allocate(head, 23);
    uint64_t large = nestedslotboxmalloc_allocate(head, 63 * 512);
    if (small != 488 || large != 512) abort();
    nestedslotboxmalloc_free(head, small);
    uint64_t first_slot = nestedslotboxmalloc_allocate(head, 512);
    if (first_slot != 0 || nestedslotboxmalloc_data_pointer(body, large) != head + region_size - 63 * 512)
        g_err++;
    for (size_t index = 0; index < body_size; ++index)
        if (body[index] != 0xa5) g_err++;
    body[0] = 1;
    body[body_size - 1] = 2;
    nestedslotboxmalloc_free(head, first_slot);
    nestedslotboxmalloc_free(head, large);
    nestedslotboxmalloc_destroy(head);
    if (body[0] != 1 || body[body_size - 1] != 2) g_err++;
    for (size_t index = 0; index < 8; ++index)
        if (region[index] != 0x39 || head[region_size + index] != 0xa5) g_err++;
    free(region);
}

static void check_root_slots(void) {
    const size_t slot_size = DATA_SIZE / 64;
    const size_t maximum = 63 * slot_size;
    const size_t head_size = nestedslotboxmalloc_metadata_size(4096);
    nestedslotboxmalloc_head *head = calloc(1, head_size);
    if (nestedslotboxmalloc_initialize(head, head_size, DATA_SIZE, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) {
        g_err++;
        free(head);
        return;
    }
    nestedslotboxmalloc_node *root = nestedslotboxmalloc_tree(head).nodes;
    if (root->level != 4 || head->node_pool.used_blocks != 1) g_err++;
    uint64_t whole_slot = nestedslotboxmalloc_allocate(head, slot_size);
    uint64_t two_slots = nestedslotboxmalloc_allocate(head, slot_size + 1);
    if (whole_slot != 63 * slot_size || two_slots != 61 * slot_size ||
        nestedslotboxmalloc_allocated_size(head, whole_slot) != slot_size ||
        nestedslotboxmalloc_allocated_size(head, two_slots) != 2 * slot_size ||
        root->child_mask[0] || head->node_pool.used_blocks != 1) g_err++;
    nestedslotboxmalloc_free(head, whole_slot);
    nestedslotboxmalloc_free(head, two_slots);

    uint64_t small = nestedslotboxmalloc_allocate(head, 8);
    uint64_t large = nestedslotboxmalloc_allocate(head, maximum);
    if (small != 504 || large != slot_size || root->child_mask[0] != 1 ||
        nestedslotboxmalloc_allocated_size(head, large) != maximum ||
        nestedslotboxmalloc_allocate(head, slot_size) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) g_err++;
    nestedslotboxmalloc_free(head, small);
    uint64_t first_slot = nestedslotboxmalloc_allocate(head, slot_size);
    if (first_slot != 0 || root->child_mask[0] || head->node_pool.used_blocks != 1 ||
        nestedslotboxmalloc_allocated_size(head, first_slot) != slot_size ||
        nestedslotboxmalloc_allocated_size(head, large) != maximum ||
        nestedslotboxmalloc_allocate(head, 8) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) g_err++;
    nestedslotboxmalloc_free(head, first_slot);
    nestedslotboxmalloc_free(head, large);
    if (root->slots.free_mask[0] != UINT64_MAX || nestedslotboxmalloc_allocate(head, maximum + 1) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE)
        g_err++;
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void check_request_boundaries(void) {
    const size_t bytes = nestedslotboxmalloc_metadata_size(4096);
    void *metadata = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(metadata, bytes, 32768, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) {
        g_err++;
        free(metadata);
        return;
    }
    for (size_t requested = 1; requested <= 63 * 512; ++requested) {
        uint64_t offset = nestedslotboxmalloc_allocate(metadata, requested);
        if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE ||
            nestedslotboxmalloc_allocated_size(metadata, offset) != expect_cap(requested)) {
            fprintf(stderr, "unexpected capacity for %zu bytes\n", requested);
            g_err++;
            break;
        }
        nestedslotboxmalloc_free(metadata, offset);
    }
    if (nestedslotboxmalloc_allocate(metadata, 63 * 512 + 1) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE)
        g_err++;
    nestedslotboxmalloc_destroy(metadata);
    free(metadata);
}

static void check_node_pools(void) {
    const struct {
        size_t pool_size;
        uint8_t header_width;
    } cases[] = {{4096, 2}, {8 * 1024 * 1024, 4}};
    for (size_t test = 0; test < sizeof(cases) / sizeof(*cases); ++test) {
        size_t bytes = nestedslotboxmalloc_metadata_size(cases[test].pool_size);
        nestedslotboxmalloc_head *head = calloc(1, bytes);
        if (nestedslotboxmalloc_initialize(head, bytes, DATA_SIZE, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) {
            g_err++;
            free(head);
            continue;
        }
        nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
        blocks_meta_t *pool = &head->node_pool;
        if (pool->lock_mode != BLOCKMALLOC_CALLER_LOCK || pool->sizeof_block_head != cases[test].header_width ||
            pool->block_size != sizeof(nestedslotboxmalloc_node) || pool->used_blocks != 1 ||
            (uintptr_t)context.nodes % _Alignof(nestedslotboxmalloc_node) ||
            (uint8_t *)(context.nodes + pool->capacity) != (uint8_t *)head + bytes ||
            context.nodes[0].level != 4 || context.nodes[0].child_mask[0])
            g_err++;
        nestedslotboxmalloc_destroy(head);
        free(head);
    }
}

static void check_leaf_pages(void) {
    const size_t bytes = nestedslotboxmalloc_metadata_size(3 * (sizeof(nestedslotboxmalloc_node) + 8));
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    head->slots_per_node = NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    memcpy(head->signature, sizeof(nestedslotboxmalloc_record_index) == 4 ? "nestedslotbox:pack4" : "nestedslotbox:pack8",
           sizeof(head->signature));
    if (nestedslotboxmalloc_initialize(head, bytes, 32768, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) != -1 ||
        nestedslotboxmalloc_allocate(head, 8) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    memset(head->signature, 0, sizeof(head->signature));
    if (nestedslotboxmalloc_initialize(head, bytes, 32768, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    for (unsigned leaf = 0; leaf < 64; ++leaf) {
        uint64_t offset = nestedslotboxmalloc_allocate(head, 504);
        unsigned pages = leaf < NESTEDSLOTBOXMALLOC_INLINE_LEAVES ? 0 :
            1 + (leaf - NESTEDSLOTBOXMALLOC_INLINE_LEAVES) / NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE;
        if (offset != 512 * leaf + 8 || head->node_pool.used_blocks != 1u + pages) abort();
    }
    for (unsigned leaf = 0; leaf < 64; ++leaf) {
        uint64_t offset = nestedslotboxmalloc_allocate(head, 8);
        if (offset % 512 || nestedslotboxmalloc_allocated_size(head, offset) != 8) abort();
    }
    if (nestedslotboxmalloc_allocate(head, 8) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    for (unsigned leaf = 0; leaf < 64; ++leaf) {
        uint64_t offset = 512 * leaf;
        nestedslotboxmalloc_free(head, offset + 16);
        if (nestedslotboxmalloc_allocated_size(head, offset + 16) ||
            nestedslotboxmalloc_allocated_size(head, offset + 8) != 504 ||
            nestedslotboxmalloc_allocated_size(head, offset) != 8) abort();
        nestedslotboxmalloc_free(head, offset);
        nestedslotboxmalloc_free(head, offset + 8);
    }
    if (head->node_pool.used_blocks != 1 || nestedslotboxmalloc_tree(head).nodes->child_mask[0]) abort();
    uint64_t large = nestedslotboxmalloc_allocate(head, 63 * 512);
    if (large != 512 || head->node_pool.used_blocks != 1 || nestedslotboxmalloc_allocate(head, 504) != 8) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void check_shared_pool_reuse(void) {
    const unsigned first = NESTEDSLOTBOXMALLOC_INLINE_LEAVES;
    const unsigned end = first + NESTEDSLOTBOXMALLOC_LEAVES_PER_PAGE;
    const unsigned limit = end < 64 ? end : 64;
    const size_t bytes = nestedslotboxmalloc_metadata_size(3 * (sizeof(nestedslotboxmalloc_node) + 8));
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, 2097152, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    for (unsigned leaf = 0; leaf < limit; ++leaf)
        if (nestedslotboxmalloc_allocate(head, 504) != 512 * leaf + 8) abort();
    if (nestedslotboxmalloc_allocate(head, 504) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    nestedslotboxmalloc_node *nodes = nestedslotboxmalloc_tree(head).nodes;
    nestedslotboxmalloc_record_index page = nodes[nodes[0].children[0]].leaf_pages[0];
    for (unsigned leaf = first + 1; leaf < limit; ++leaf) nestedslotboxmalloc_free(head, 512 * leaf + 8);
    if (nestedslotboxmalloc_allocate(head, 63 * 512) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    if (nestedslotboxmalloc_allocated_size(head, first * 512 + 8) != 504) abort();
    nestedslotboxmalloc_free(head, first * 512 + 8);
    uint64_t large = nestedslotboxmalloc_allocate(head, 63 * 512);
    if (large != 32768 + 512 || nodes[0].children[1] != page || head->node_pool.used_blocks != 3) abort();
    if (nestedslotboxmalloc_allocate(head, 504) != 32768 + 8 ||
        nestedslotboxmalloc_allocated_size(head, large) != 63 * 512) abort();
    nestedslotboxmalloc_free(head, large);
    nestedslotboxmalloc_free(head, 32768 + 8);
    if (nestedslotboxmalloc_allocate(head, 63 * 32768) != 32768 || head->node_pool.used_blocks != 2) abort();
    if (nestedslotboxmalloc_allocate(head, 504) != first * 512 + 8 ||
        nodes[nodes[0].children[0]].leaf_pages[0] != page) abort();
    for (unsigned leaf = 0; leaf < first; ++leaf)
        if (nestedslotboxmalloc_allocated_size(head, 512 * leaf + 8) != 504) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void check_slot_boundaries(size_t width) {
    size_t bytes = nestedslotboxmalloc_metadata_size(4096);
    void *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, 64 * width, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    for (unsigned length = 1; length <= 63; ++length) {
        for (unsigned start = 0; start + length <= 64; ++start) {
            unsigned suffix = 64 - start - length;
            if (suffix && nestedslotboxmalloc_allocate(head, suffix * width) != (start + length) * width) abort();
            uint64_t offset = nestedslotboxmalloc_allocate(head, length * width);
            if (offset != start * width || nestedslotboxmalloc_allocated_size(head, offset) != length * width) abort();
            for (unsigned interior = 1; interior < length; ++interior)
                if (nestedslotboxmalloc_allocated_size(head, offset + interior * width)) abort();
            nestedslotboxmalloc_free(head, offset);
            if (suffix) {
                uint64_t neighbor = (start + length) * width;
                if (nestedslotboxmalloc_allocated_size(head, neighbor) != suffix * width) abort();
                nestedslotboxmalloc_free(head, neighbor);
            }
        }
    }
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void check_fragmented_slots(void) {
    for (unsigned length = 1; length <= 62; ++length) {
        uint64_t run = (UINT64_C(1) << length) - 1;
        for (unsigned start = 0; start + length <= 62; ++start) {
            uint64_t mask = (run << start) | (UINT64_C(1) << 63);
            if (nestedslotboxmalloc_find_free_run(mask, length) != (length == 1 ? 63 : (int)start) ||
                nestedslotboxmalloc_find_free_run(mask, length + 1) != -1) abort();
        }
    }
}

static void check_independent_boxes(void) {
    size_t bytes = nestedslotboxmalloc_metadata_size(4096);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, 32768, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    nestedslotboxmalloc_node *root = nestedslotboxmalloc_tree(head).nodes;
    uint64_t first = nestedslotboxmalloc_allocate(head, 504);
    if (first != 8) abort();
    uint64_t parent_starts = blockmalloc_bit_lock(root->slots.starts_and_lock, nestedslotboxmalloc_check_owners, head);
    uint64_t child = nestedslotboxmalloc_allocate(head, 8);
    if (child != 0 || nestedslotboxmalloc_allocated_size(head, child) != 8) abort();
    nestedslotboxmalloc_free(head, child);
    if (root->slots.starts_and_lock[0] != (parent_starts | 1) || root->child_mask[0] != 1) abort();
    blockmalloc_bit_unlock(root->slots.starts_and_lock, parent_starts);

    uint64_t second = nestedslotboxmalloc_allocate(head, 504);
    if (second != 520) abort();
    uint64_t leaf_starts = blockmalloc_bit_lock(root->inline_leaves[0].starts_and_lock, nestedslotboxmalloc_check_owners, head);
    uint64_t parent = nestedslotboxmalloc_allocate(head, 600);
    if (parent != 31744 || nestedslotboxmalloc_allocated_size(head, second) != 504) abort();
    nestedslotboxmalloc_free(head, second);
    nestedslotboxmalloc_free(head, parent);
    if (root->inline_leaves[0].starts_and_lock[0] != (leaf_starts | 1)) abort();
    blockmalloc_bit_unlock(root->inline_leaves[0].starts_and_lock, leaf_starts);
    nestedslotboxmalloc_free(head, first);
    if (nestedslotboxmalloc_allocated_size(head, 0) || root->child_mask[0] != 0 || root->slots.free_mask[0] != UINT64_MAX) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

typedef struct {
    void *head;
    size_t width;
    _Atomic uint64_t occupied;
} recycling_test;

static void *replace_box(void *argument) {
    recycling_test *test = argument;
    for (unsigned step = 0; step < 1024; ++step) {
        size_t request = step % 2 ? test->width : 63 * (test->width / 64);
        uint64_t offset = nestedslotboxmalloc_allocate(test->head, request);
        if (offset >= 4 * test->width) abort();
        uint64_t bit = UINT64_C(1) << (offset / test->width);
        if (atomic_fetch_or(&test->occupied, bit) & bit) abort();
        if (nestedslotboxmalloc_allocated_size(test->head, offset) != request) abort();
        atomic_fetch_and(&test->occupied, ~bit);
        nestedslotboxmalloc_free(test->head, offset);
    }
    return NULL;
}

static void check_concurrent_recycling(size_t width, nestedslotboxmalloc_placement placement) {
    size_t bytes = nestedslotboxmalloc_metadata_size(5 * (sizeof(nestedslotboxmalloc_node) + 8));
    recycling_test test = {calloc(1, bytes), width, 0};
    if (nestedslotboxmalloc_initialize(test.head, bytes, width * 64, NESTEDSLOTBOXMALLOC_SEPARATE, placement)) abort();
    uint64_t anchor = nestedslotboxmalloc_allocate(test.head, 60 * width);
    if (anchor != 4 * width) abort();
    pthread_t workers[4];
    for (unsigned index = 0; index < 4; ++index)
        if (pthread_create(&workers[index], NULL, replace_box, &test)) abort();
    for (unsigned index = 0; index < 4; ++index)
        if (pthread_join(workers[index], NULL)) abort();
    if (test.occupied || nestedslotboxmalloc_allocated_size(test.head, anchor) != 60 * width) abort();
    nestedslotboxmalloc_free(test.head, anchor);
    if (nestedslotboxmalloc_allocate(test.head, 63 * width) != width) abort();
    nestedslotboxmalloc_destroy(test.head);
    free(test.head);
}

enum { replacement_workers = 16, replacement_objects = 4096, replacement_size = 32768 };

typedef struct {
    void *head;
    uint64_t offsets[replacement_objects / replacement_workers];
} replacement_batch;

static void *replace_interleaved(void *argument) {
    replacement_batch *batch = argument;
    for (unsigned pass = 0; pass < 8; ++pass) {
        for (unsigned index = 0; index < replacement_objects / replacement_workers; ++index) {
            nestedslotboxmalloc_free(batch->head, batch->offsets[index]);
            uint64_t offset = nestedslotboxmalloc_allocate(batch->head, replacement_size);
            if (offset >= DATA_SIZE || offset % replacement_size) abort();
            batch->offsets[index] = offset;
        }
    }
    return NULL;
}

static void check_full_arena_replacement(nestedslotboxmalloc_placement placement) {
    size_t bytes = nestedslotboxmalloc_metadata_size(65536);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, DATA_SIZE, NESTEDSLOTBOXMALLOC_SEPARATE, placement)) abort();
    replacement_batch batches[replacement_workers];
    pthread_t workers[replacement_workers];
    for (unsigned index = 0; index < replacement_objects; ++index) {
        uint64_t offset = nestedslotboxmalloc_allocate(head, replacement_size);
        if (offset >= DATA_SIZE) abort();
        batches[index % replacement_workers].offsets[index / replacement_workers] = offset;
    }
    for (unsigned worker = 0; worker < replacement_workers; ++worker) {
        batches[worker].head = head;
        if (pthread_create(&workers[worker], NULL, replace_interleaved, &batches[worker])) abort();
    }
    for (unsigned worker = 0; worker < replacement_workers; ++worker)
        if (pthread_join(workers[worker], NULL)) abort();
    if (nestedslotboxmalloc_allocate(head, 8) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) abort();
    bool seen[replacement_objects] = {false};
    for (unsigned index = 0; index < replacement_objects; ++index) {
        uint64_t offset = batches[index % replacement_workers].offsets[index / replacement_workers];
        if (seen[offset / replacement_size] || nestedslotboxmalloc_allocated_size(head, offset) != replacement_size)
            abort();
        seen[offset / replacement_size] = true;
        nestedslotboxmalloc_free(head, offset);
    }
    if (head->node_pool.used_blocks != 1) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void *allocate_when_available(void *head) {
    if (nestedslotboxmalloc_allocate(head, 8) != 512) abort();
    return NULL;
}

static void check_busy_boxes(nestedslotboxmalloc_placement placement) {
    size_t bytes = nestedslotboxmalloc_metadata_size(4096);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, 32768, NESTEDSLOTBOXMALLOC_SEPARATE, placement)) abort();
    nestedslotboxmalloc_node *root = nestedslotboxmalloc_tree(head).nodes;
    for (unsigned leaf = 0; leaf < 2; ++leaf)
        if (nestedslotboxmalloc_allocate(head, 504) != leaf * 512 + 8) abort();
    if (nestedslotboxmalloc_allocate(head, 62 * 512) != 1024) abort();
    uint64_t first = blockmalloc_bit_lock(root->inline_leaves[0].starts_and_lock, nestedslotboxmalloc_check_owners, head);
    set_search_offset(head, 0);
    if (nestedslotboxmalloc_allocate(head, 8) != 512) abort();
    nestedslotboxmalloc_free(head, 512);
    uint64_t second = blockmalloc_bit_lock(root->inline_leaves[1].starts_and_lock, nestedslotboxmalloc_check_owners, head);
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    context.access = nestedslotboxmalloc_enter(head);
    nestedslotboxmalloc_protect(context.access, 0);
    if (nestedslotboxmalloc_find_allocation(&context, root, 0, (nestedslotboxmalloc_usage){1, 1}, 0, NULL)
            != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE || !context.contended) abort();
    nestedslotboxmalloc_leave(context.access);
    pthread_t worker;
    if (pthread_create(&worker, NULL, allocate_when_available, head)) abort();
    for (;;) {
        unsigned index = 0;
        while (index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT && head->access[index].protected_offset == UINT64_MAX)
            ++index;
        if (index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT) break;
        blockmalloc_processor_pause();
    }
    blockmalloc_bit_unlock(root->inline_leaves[1].starts_and_lock, second);
    if (pthread_join(worker, NULL)) abort();
    blockmalloc_bit_unlock(root->inline_leaves[0].starts_and_lock, first);
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void check_construction_rollback(void) {
    size_t bytes = nestedslotboxmalloc_metadata_size(2 * (sizeof(nestedslotboxmalloc_node) + 8));
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, DATA_SIZE, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    nestedslotboxmalloc_node *root = nestedslotboxmalloc_tree(head).nodes;
    if (nestedslotboxmalloc_allocate(head, 23) != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE ||
        head->node_pool.used_blocks != 1 || root->child_mask[0] || root->open_children[0] ||
        root->slots.free_mask[0] != UINT64_MAX) abort();
    uint64_t offset = nestedslotboxmalloc_allocate(head, 32768);
    if (offset != 63 * 32768 || head->node_pool.used_blocks != 2) abort();
    nestedslotboxmalloc_free(head, offset);
    if (head->node_pool.used_blocks != 1 || root->child_mask[0] || root->open_children[0]) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void check_busy_parent(void) {
    size_t bytes = nestedslotboxmalloc_metadata_size(4096);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, 2097152, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    nestedslotboxmalloc_node *root = nestedslotboxmalloc_tree(head).nodes;
    if (nestedslotboxmalloc_allocate(head, 504) != 8) abort();
    nestedslotboxmalloc_node *parent = &root[root->children[0]];
    uint64_t starts = blockmalloc_bit_lock(parent->slots.starts_and_lock, nestedslotboxmalloc_check_owners, head);
    if (nestedslotboxmalloc_allocate(head, 504) != 32768 + 8) abort();
    blockmalloc_bit_unlock(parent->slots.starts_and_lock, starts);
    nestedslotboxmalloc_free(head, 8);
    if (root->child_mask[0] != 2 || head->node_pool.used_blocks != 2) abort();
    nestedslotboxmalloc_free(head, 32768 + 8);
    if (root->child_mask[0] || head->node_pool.used_blocks != 1) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

static void *release_last_object(void *head) {
    nestedslotboxmalloc_free(head, 504);
    return NULL;
}

static void check_reclamation_waits_for_readers(unsigned protected_index, nestedslotboxmalloc_placement placement) {
    size_t bytes = nestedslotboxmalloc_metadata_size(4096);
    nestedslotboxmalloc_head *head = calloc(1, bytes);
    if (nestedslotboxmalloc_initialize(head, bytes, 2097152, NESTEDSLOTBOXMALLOC_SEPARATE, placement)) abort();
    nestedslotboxmalloc_node *root = nestedslotboxmalloc_tree(head).nodes;
    if (nestedslotboxmalloc_allocate(head, 8) != 504 || __builtin_popcount(head->registered_accesses) != 1) abort();
    if (nestedslotboxmalloc_allocate(head, 63 * 32768) != 32768 ||
        nestedslotboxmalloc_allocate(head, 63 * 512) != 512) abort();
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
        nestedslotboxmalloc_enter(head);
    if (head->registered_accesses != UINT32_MAX) abort();
    for (unsigned index = 0; index < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++index)
        if (index != protected_index) nestedslotboxmalloc_leave(&head->access[index]);
    nestedslotboxmalloc_access *reader = &head->access[protected_index];
    nestedslotboxmalloc_protect(reader, 0);
    if (root->open_children[0] != 1) abort();
    nestedslotboxmalloc_node *parent = &root[root->children[0]];
    pthread_t worker;
    if (pthread_create(&worker, NULL, release_last_object, head)) abort();
    while (parent->open_children[0]) blockmalloc_processor_pause();
    if (parent->child_mask[0] != 1 || head->node_pool.used_blocks != 2 ||
        parent->inline_leaves[0].free_mask[0] != UINT64_MAX) abort();
    nestedslotboxmalloc_context context = nestedslotboxmalloc_tree(head);
    context.access = reader;
    if (nestedslotboxmalloc_find_allocation(&context, root, 0, (nestedslotboxmalloc_usage){2, 1}, 0, NULL)
            != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE || !context.contended) abort();
    context.contended = false;
    if (nestedslotboxmalloc_claim_shared_run(&context, &parent->inline_leaves[0], 1, &parent->child_run_bound[0], NULL) != -1 ||
        !context.contended || parent->inline_leaves[0].free_mask[0] != UINT64_MAX) abort();
    nestedslotboxmalloc_free(head, 512);
    nestedslotboxmalloc_free(head, 32768);
    uint64_t other = nestedslotboxmalloc_allocate(head, 8);
    if (other != 512 + 504 || nestedslotboxmalloc_allocated_size(head, other) != 8) abort();
    nestedslotboxmalloc_leave(reader);
    if (pthread_join(worker, NULL) || parent->child_mask[0] != 2 || parent->open_children[0] != 2) abort();
    nestedslotboxmalloc_free(head, other);
    if (root->child_mask[0] || root->open_children[0] || head->node_pool.used_blocks != 1) abort();
    nestedslotboxmalloc_destroy(head);
    free(head);
}

#ifdef __linux__
static void check_owner_death(bool pool) {
    size_t size = nestedslotboxmalloc_metadata_size(4096);
    nestedslotboxmalloc_head *head = mmap(NULL, size, PROT_READ | PROT_WRITE,
                                         MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (head == MAP_FAILED || nestedslotboxmalloc_initialize(head, size, 2097152, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) abort();
    blockmalloc_mutex *abandoned = pool ? &head->pool_lock : &head->access[0].lock;
    pid_t owner = fork();
    if (owner < 0) abort();
    if (!owner) {
        blockmalloc_mutex_lock(abandoned, &head->failed);
        if (!pool)
            blockmalloc_bit_lock(nestedslotboxmalloc_tree(head).nodes->slots.starts_and_lock, nestedslotboxmalloc_check_owners, head);
        _exit(0);
    }
    int status;
    if (waitpid(owner, &status, 0) != owner || !WIFEXITED(status) || WEXITSTATUS(status)) abort();
    pid_t reader = fork();
    if (reader < 0) abort();
    if (!reader) {
        setrlimit(RLIMIT_CORE, &(struct rlimit){0, 0});
        alarm(5);
        nestedslotboxmalloc_allocate(head, 8);
        _exit(1);
    }
    if (waitpid(reader, &status, 0) != reader || !WIFSIGNALED(status) || WTERMSIG(status) != SIGABRT ||
        !atomic_load(&head->failed) || pthread_mutex_trylock(abandoned) != ENOTRECOVERABLE) g_err++;
    munmap(head, size);
}
#endif

#endif

int main(int argc, char **argv) {
#ifdef NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM
    check_live_placement(1);
    check_live_placement(2);
#endif
    check_best_run();
    check_child_run_bound();
    check_grouped_search();
    check_large_object_leaves();
    check_slot_count();
    check_leaf_search();
    if (argc > 3) { printf("usage: %s [threads 1..254] [iters>=1]\n", argv[0]); return 2; }
    int nthr = argc > 1 ? atoi(argv[1]) : 4;
    int iters = argc > 2 ? atoi(argv[2]) : 50000;
    if (nthr < 1 || nthr > 254 || iters < 1) {
        printf("usage: %s [threads 1..254] [iters>=1]\n", argv[0]);
        return 2;
    }
    g_meta = malloc(META_SIZE); g_data = malloc(DATA_SIZE);
    g_claim = calloc(UNITS, sizeof(_Atomic uint8_t));
    if (!g_meta || !g_data || !g_claim) { printf("out of memory\n"); return 2; }
    for (nestedslotboxmalloc_placement placement = 0; placement < NESTEDSLOTBOXMALLOC_PLACEMENT_COUNT; ++placement) {
        printf("Placement %u\\n", (unsigned)placement);
        for (size_t unit = 8; unit <= 8 * NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE; unit *= NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE) {
            if (placement >= NESTEDSLOTBOXMALLOC_FIRST_FIT)
                check_sibling_choice(placement, unit);
            else check_placement(placement, unit);
        }
        check_remote_hole_reuse(placement);
        run_phase("A churn ST", churn_worker, 1, iters, placement);
        run_phase("B allocfree MT (no false OOM)", allocfree_worker, nthr, iters, placement);
        run_phase("C churn MT", churn_worker, nthr, iters, placement);
    }
    if (g_phaseb_fail) { printf("B: %ld allocations falsely failed under contention\n", (long)g_phaseb_fail); g_err++; }
#if NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE == 64
    check_request_boundaries();
    check_node_pools();
    check_slot_boundaries(8);
    check_slot_boundaries(512);
    check_slot_boundaries(32768);
    check_leaf_pages();
    check_shared_pool_reuse();
    check_fragmented_slots();
    check_independent_boxes();
    for (nestedslotboxmalloc_placement placement = 0; placement < NESTEDSLOTBOXMALLOC_PLACEMENT_COUNT; ++placement) {
        check_concurrent_recycling(512, placement);
        check_concurrent_recycling(32768, placement);
        check_full_arena_replacement(placement);
        check_busy_boxes(placement);
        for (unsigned reader = 0; reader < NESTEDSLOTBOXMALLOC_ACCESS_COUNT; ++reader)
            check_reclamation_waits_for_readers(reader, placement);
    }
    check_busy_parent();
    check_construction_rollback();
    phase_edges();
    phase_small_arenas();
    check_root_slots();
    check_contiguous_layout();
#ifdef __linux__
    check_owner_death(false);
    check_owner_death(true);
#endif
#endif
    printf("18_model_check: %s\n", g_err == 0 ? "PASS" : "FAIL");
    free(g_meta); free(g_data); free(g_claim);
    return g_err == 0 ? 0 : 1;
}

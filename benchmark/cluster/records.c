#define _POSIX_C_SOURCE 200809L
#define BLOCKMALLOC_IMPLEMENTATION
#define NESTEDSLOTBOXMALLOC_IMPLEMENTATION
unsigned long candidate_probes, prefix_exclusions, bitmap_searches, child_creations;
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
unsigned long record_usage(void *memory) {return ((nestedslotboxmalloc_head *)memory)->node_pool.used_blocks;}
unsigned long record_peak(void *memory) {return ((nestedslotboxmalloc_head *)memory)->node_pool.malloc_blocks;}
size_t logical_span(size_t bytes) {
    size_t span = 8;
    while (span < bytes) span *= NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    return span;
}

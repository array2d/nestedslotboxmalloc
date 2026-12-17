#define _POSIX_C_SOURCE 200809L
#define BLOCKMALLOC_IMPLEMENTATION
#define NESTEDSLOTBOXMALLOC_IMPLEMENTATION
unsigned long candidate_probes, prefix_exclusions, bitmap_searches, child_creations;
unsigned active_reader;
unsigned long closures, scanned_readers, reader_waits, closure_nanoseconds;
unsigned long observation_nanoseconds(void);
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
int initialize_region(void *head, size_t bytes, size_t span) {
#ifdef PAIRED_BASELINE
    return nestedslotboxmalloc_initialize(head, bytes, span, NESTEDSLOTBOXMALLOC_SEPARATE);
#else
    return nestedslotboxmalloc_initialize(head, bytes, span, NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING);
#endif
}
void register_readers(void *memory,unsigned count) {
    nestedslotboxmalloc_head *head=memory;
    atomic_store(&head->registered_accesses,UINT32_MAX>>(32-count));
}
unsigned registered_readers(void *memory) {
    nestedslotboxmalloc_head *head=memory;
    return __builtin_popcount(atomic_load(&head->registered_accesses));
}
unsigned long record_usage(void *memory) {return ((nestedslotboxmalloc_head *)memory)->node_pool.used_blocks;}
unsigned long record_capacity(void *memory) {return ((nestedslotboxmalloc_head *)memory)->node_pool.capacity;}
unsigned long record_peak(void *memory) {return ((nestedslotboxmalloc_head *)memory)->node_pool.malloc_blocks;}
size_t logical_span(size_t bytes) {
    size_t span = 8;
    while (span < bytes) span *= NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE;
    return span;
}

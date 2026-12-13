#define _POSIX_C_SOURCE 200809L

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include <stdatomic.h>
#define BLOCKMALLOC_IMPLEMENTATION
#define SLOTSBOXMALLOC_IMPLEMENTATION
#include <slotsboxmalloc/slotsboxmalloc.h>

#define META_SIZE (16 * 1024 * 1024)
#define DATA_SIZE (8ULL * 64 * 64 * 64 * 64)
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
    if (n <= 63) return n * 8;
    uint64_t base = 1;
    while (63 * base < n) base *= 64;
    return ((n + base - 1) / base) * base * 8;
}

typedef struct { uint64_t off, cap, tag; } ent_t;

static void verify_and_free(ent_t *e, uint8_t owner) {
    if (slotsboxmalloc_allocated_size(g_meta, e->off) != e->cap) g_err++;
    uint64_t u0 = e->off / 8, un = e->cap / 8;
    for (uint64_t u = u0; u < u0 + un; u++)
        if (atomic_load_explicit(&g_claim[u], memory_order_relaxed) != owner) { g_err++; return; }
    uint64_t v0, v1;
    memcpy(&v0, g_data + e->off, 8);
    memcpy(&v1, g_data + e->off + e->cap - 8, 8);
    if (v0 != e->tag || v1 != e->tag) g_err++;
    for (uint64_t u = u0; u < u0 + un; u++)
        atomic_store_explicit(&g_claim[u], 0, memory_order_relaxed);
    slotsboxmalloc_free(g_meta, e->off);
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
        uint64_t off = slotsboxmalloc_allocate(g_meta, req);
        if (off == SLOTSBOXMALLOC_ALLOCATION_FAILURE) continue;
        ok++;
        uint64_t cap = slotsboxmalloc_allocated_size(g_meta, off);
        uint64_t exp = expect_cap(req);
        if (cap != exp || off + cap > DATA_SIZE || (off & 7)) {
            printf("BAD cap req=%zu off=%lu cap=%lu exp=%lu\n",
                   req, (unsigned long)off, (unsigned long)cap, (unsigned long)exp);
            g_err++; slotsboxmalloc_free(g_meta, off); continue;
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
        uint64_t off = slotsboxmalloc_allocate(g_meta, szs[i & 3]);
        if (off == SLOTSBOXMALLOC_ALLOCATION_FAILURE) { fail++; continue; }
        slotsboxmalloc_free(g_meta, off);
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
        uint64_t off = slotsboxmalloc_allocate(g_meta, SZS[i]);
        if (off == SLOTSBOXMALLOC_ALLOCATION_FAILURE) { printf("preflight alloc %zu failed\n", SZS[i]); g_err++; continue; }
        if (slotsboxmalloc_allocated_size(g_meta, off) != expect_cap(SZS[i])) g_err++;
        slotsboxmalloc_free(g_meta, off);
    }
}

static void run_phase(const char *name, void *(*fn)(void *), int nthr, int iters) {
    memset(g_meta, 0, META_SIZE);
    if (slotsboxmalloc_initialize(g_meta, META_SIZE, DATA_SIZE) != 0) { printf("%s: init fail\n", name); g_err++; return; }
    if (fn == churn_worker) preflight();
    for (uint64_t u = 0; u < UNITS; u++)
        atomic_store_explicit(&g_claim[u], 0, memory_order_relaxed);
    g_alloc_ok = 0;
    spawn_threads(fn, nthr, iters);
    if (fn == churn_worker && g_alloc_ok == 0) {
        printf("%s: no successful allocations\n", name);
        g_err++;
    }
    long leaked = 0;
    for (uint64_t u = 0; u < UNITS; u++)
        if (atomic_load_explicit(&g_claim[u], memory_order_relaxed)) leaked++;
    if (leaked) { printf("%s: leaked_units=%ld\n", name, leaked); g_err++; }
    printf("%s done (errors so far=%ld)\n", name, (long)g_err);
}

static void phase_edges(void) {
    memset(g_meta, 0, META_SIZE);
    if (slotsboxmalloc_initialize(g_meta, META_SIZE, DATA_SIZE) != 0) { printf("edges: init fail\n"); g_err++; return; }
    const size_t bad[] = {0, SIZE_MAX, SIZE_MAX - 3, 2064385};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        if (slotsboxmalloc_allocate(g_meta, bad[i]) != SLOTSBOXMALLOC_ALLOCATION_FAILURE) { printf("edges: alloc %zu must fail\n", bad[i]); g_err++; }
    uint64_t off = slotsboxmalloc_allocate(g_meta, 2064384);
    if (off == SLOTSBOXMALLOC_ALLOCATION_FAILURE || slotsboxmalloc_allocated_size(g_meta, off) != 2064384) g_err++;
    if (off != SLOTSBOXMALLOC_ALLOCATION_FAILURE) slotsboxmalloc_free(g_meta, off);
    off = slotsboxmalloc_allocate(g_meta, 512);
    if (off == SLOTSBOXMALLOC_ALLOCATION_FAILURE) { g_err++; return; }
    if (slotsboxmalloc_allocated_size(g_meta, off + 8) != 0) g_err++;
    slotsboxmalloc_free(g_meta, off + 8);
    if (slotsboxmalloc_allocated_size(g_meta, off) != 512) g_err++;
    slotsboxmalloc_free(g_meta, off);
    off = slotsboxmalloc_allocate(g_meta, 8);
    if (off == SLOTSBOXMALLOC_ALLOCATION_FAILURE) { g_err++; return; }
    slotsboxmalloc_free(g_meta, off + 3);
    if (slotsboxmalloc_allocated_size(g_meta, off) != 8) g_err++;
    slotsboxmalloc_free(g_meta, off);
    if (slotsboxmalloc_allocated_size(g_meta, off) != 0) g_err++;
    slotsboxmalloc_free(g_meta, off);
    if (slotsboxmalloc_initialize(g_meta, META_SIZE, DATA_SIZE) == 0) g_err++;
    g_meta[0] ^= 1;
    if (slotsboxmalloc_initialize(g_meta, META_SIZE, DATA_SIZE) == 0) g_err++;
    if (slotsboxmalloc_allocate(g_meta, 8) != SLOTSBOXMALLOC_ALLOCATION_FAILURE) g_err++;
    if (slotsboxmalloc_allocated_size(g_meta, off) != 0) g_err++;
    slotsboxmalloc_free(g_meta, off);
    uint8_t *tiny = calloc(1, 8);
    if (!tiny || slotsboxmalloc_initialize(tiny, 8, DATA_SIZE) == 0) g_err++;
    free(tiny);
    printf("D edges done (errors so far=%ld)\n", (long)g_err);
}

static void phase_small_arenas(void) {
    static const size_t datas[] = {512, 32768, 2097152};
    for (size_t d = 0; d < sizeof(datas) / sizeof(datas[0]); d++) {
        size_t ms = slotsboxmalloc_metadata_size(datas[d], 256 * 1024);
        uint8_t *m = calloc(1, ms);
        if (!m) { g_err++; continue; }
        if (slotsboxmalloc_initialize(m, ms, datas[d]) != 0) { printf("small %zu: init fail\n", datas[d]); g_err++; free(m); continue; }
        size_t maxsz = datas[d] / 64 * 63;
        uint64_t o1 = slotsboxmalloc_allocate(m, 504), o2 = (datas[d] > 512) ? slotsboxmalloc_allocate(m, 504) : 0;
        if (o1 == SLOTSBOXMALLOC_ALLOCATION_FAILURE || o2 == SLOTSBOXMALLOC_ALLOCATION_FAILURE) g_err++;
        if (o1 != SLOTSBOXMALLOC_ALLOCATION_FAILURE) slotsboxmalloc_free(m, o1);
        if (datas[d] > 512 && o2 != SLOTSBOXMALLOC_ALLOCATION_FAILURE) slotsboxmalloc_free(m, o2);
        uint64_t off = slotsboxmalloc_allocate(m, maxsz);
        if (off == SLOTSBOXMALLOC_ALLOCATION_FAILURE || slotsboxmalloc_allocated_size(m, off) != expect_cap(maxsz)) g_err++;
        if (off != SLOTSBOXMALLOC_ALLOCATION_FAILURE) slotsboxmalloc_free(m, off);
        free(m);
    }
    uint8_t *m = calloc(1, 1 << 20);
    if (!m) { g_err++; return; }
    if (slotsboxmalloc_initialize(m, 1 << 20, 1000) == 0) g_err++;
    memset(m, 0, 1 << 20);
    if (slotsboxmalloc_initialize(m, 1 << 20, 8) == 0) g_err++;
    free(m);
    if (slotsboxmalloc_metadata_size(2097152, SIZE_MAX) != 0 ||
        slotsboxmalloc_metadata_size(DATA_SIZE, SIZE_MAX / SLOTSBOXMALLOC_MAXIMUM_SHARDS + 1) != 0) {
        fprintf(stderr, "metadata size must reject overflow for both shard counts\n");
        g_err++;
    }
    printf("E small arenas done (errors so far=%ld)\n", (long)g_err);
}

static void phase_single_shard_mt(int nthr, int iters) {
    size_t ms = slotsboxmalloc_metadata_size(2097152, 256 * 1024);
    uint8_t *saved = g_meta;
    g_meta = calloc(1, ms);
    if (!g_meta || slotsboxmalloc_initialize(g_meta, ms, 2097152) != 0) {
        printf("single-shard: init fail\n");
        g_err++;
        free(g_meta);
        g_meta = saved;
        return;
    }
    g_phaseb_fail = 0;
    spawn_threads(allocfree_worker, nthr, iters);
    if (g_phaseb_fail) { printf("single-shard: %ld false failures\n", (long)g_phaseb_fail); g_err++; }
    free(g_meta);
    g_meta = saved;
    printf("F single-shard MT done (errors so far=%ld)\n", (long)g_err);
}

static void check_request_boundaries(void) {
    const size_t bytes = slotsboxmalloc_metadata_size(32768, 4096);
    void *metadata = calloc(1, bytes);
    if (slotsboxmalloc_initialize(metadata, bytes, 32768)) {
        g_err++;
        free(metadata);
        return;
    }
    for (size_t requested = 1; requested <= 63 * 512; ++requested) {
        uint64_t offset = slotsboxmalloc_allocate(metadata, requested);
        if (offset == SLOTSBOXMALLOC_ALLOCATION_FAILURE ||
            slotsboxmalloc_allocated_size(metadata, offset) != expect_cap(requested)) {
            fprintf(stderr, "unexpected capacity for %zu bytes\n", requested);
            g_err++;
            break;
        }
        slotsboxmalloc_free(metadata, offset);
    }
    if (slotsboxmalloc_allocate(metadata, 63 * 512 + 1) != SLOTSBOXMALLOC_ALLOCATION_FAILURE)
        g_err++;
    free(metadata);
}

static void check_node_pools(void) {
    const struct {
        size_t data_size, metadata_size;
        uint8_t shards, header_width;
    } cases[] = {
        {DATA_SIZE, 2048, 1, 2},
        {DATA_SIZE, slotsboxmalloc_metadata_size(DATA_SIZE, 32768), 64, 2},
        {DATA_SIZE, slotsboxmalloc_metadata_size(DATA_SIZE, 256 * 1024), 64, 2},
        {32768, slotsboxmalloc_metadata_size(32768, 4 * 1024 * 1024), 1, 4}
    };
    for (size_t test = 0; test < sizeof(cases) / sizeof(*cases); ++test) {
        const size_t bytes = cases[test].metadata_size;
        slotsboxmalloc_metadata *metadata = calloc(1, bytes);
        if (slotsboxmalloc_initialize(metadata, bytes, cases[test].data_size) != 0) {
            g_err++;
            free(metadata);
            continue;
        }
        if (metadata->shard_count != cases[test].shards) g_err++;
        for (uint8_t shard = 0; shard < metadata->shard_count; ++shard) {
            slotsboxmalloc_shard_lock *lock = slotsboxmalloc_pool_lock(metadata, shard);
            slotsboxmalloc_context context = slotsboxmalloc_shard_context(metadata, shard, lock);
            blocks_meta_t *pool = context.pool_metadata;
            if (pool->sizeof_block_head != cases[test].header_width ||
                pool->block_size != sizeof(slotsboxmalloc_node) || pool->used_blocks != 1 ||
                (uintptr_t)context.nodes % _Alignof(slotsboxmalloc_node) ||
                (uint8_t *)(context.nodes + pool->capacity) != context.pool + pool->total_size ||
                context.nodes[0].node_index != 0 || context.nodes[0].parent != -1)
                g_err++;
        }
        free(metadata);
    }
}

static void check_node_exhaustion(void) {
    const size_t bytes = slotsboxmalloc_metadata_size(2097152, 968);
    slotsboxmalloc_metadata *metadata = calloc(1, bytes);
    if (slotsboxmalloc_initialize(metadata, bytes, 2097152)) {
        g_err++;
        free(metadata);
        return;
    }
    uint64_t offset = slotsboxmalloc_allocate(metadata, 512);
    if (offset == SLOTSBOXMALLOC_ALLOCATION_FAILURE) g_err++;
    slotsboxmalloc_free(metadata, offset);
    if (slotsboxmalloc_allocate(metadata, 8) != SLOTSBOXMALLOC_ALLOCATION_FAILURE) g_err++;
    uint64_t reused = slotsboxmalloc_allocate(metadata, 512);
    if (reused != offset) g_err++;
    slotsboxmalloc_free(metadata, reused);
    for (int allocation = 0; allocation < 2; ++allocation)
        if (slotsboxmalloc_allocate(metadata, 1048576) == SLOTSBOXMALLOC_ALLOCATION_FAILURE) g_err++;
    free(metadata);
}

static void check_capacity_propagation(void) {
    const size_t bytes = slotsboxmalloc_metadata_size(2097152, 256 * 1024);
    slotsboxmalloc_metadata *metadata = calloc(1, bytes);
    if (slotsboxmalloc_initialize(metadata, bytes, 2097152)) {
        g_err++;
        free(metadata);
        return;
    }
    slotsboxmalloc_context context = slotsboxmalloc_shard_context(metadata, 0, slotsboxmalloc_pool_lock(metadata, 0));
    for (int allocation = 0; allocation < 65; ++allocation)
        if (slotsboxmalloc_allocate(metadata, 8) == SLOTSBOXMALLOC_ALLOCATION_FAILURE) g_err++;
    const slotsboxmalloc_node *root = context.nodes;
    if (root->child_mask != 1 || root->child_capacity[0] != slotsboxmalloc_encode_capacity(2, 62))
        g_err++;
    free(metadata);
}

int main(int argc, char **argv) {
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
    run_phase("A churn ST", churn_worker, 1, iters);
    run_phase("B allocfree MT (no false OOM)", allocfree_worker, nthr, iters);
    if (g_phaseb_fail) { printf("B: %ld allocations falsely failed under contention\n", (long)g_phaseb_fail); g_err++; }
    run_phase("C churn MT", churn_worker, nthr, iters);
    check_request_boundaries();
    check_node_pools();
    check_node_exhaustion();
    check_capacity_propagation();
    phase_edges();
    phase_small_arenas();
    phase_single_shard_mt(nthr, iters);
    printf("18_model_check: %s\n", g_err == 0 ? "PASS" : "FAIL");
    free(g_meta); free(g_data); free(g_claim);
    return g_err == 0 ? 0 : 1;
}

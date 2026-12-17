#define _GNU_SOURCE
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

enum { processes = 4, objects = 256, body_size = 128 * 1024 * 1024 };

static void *map_region(FILE *file, size_t size) {
    void *mapping = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fileno(file), 0);
    if (mapping == MAP_FAILED) abort();
    return mapping;
}

static int check_handoff(nestedslotboxmalloc_layout layout, nestedslotboxmalloc_placement placement) {
    bool contiguous = layout == NESTEDSLOTBOXMALLOC_CONTIGUOUS;
    size_t head_size = nestedslotboxmalloc_metadata_size(1024 * 1024);
    size_t mapping_size = contiguous ? head_size + body_size : head_size;
    FILE *head_file = tmpfile();
    if (!head_file || ftruncate(fileno(head_file), mapping_size)) return EXIT_FAILURE;
    void *head = map_region(head_file, mapping_size);
    if (nestedslotboxmalloc_initialize(head, mapping_size, body_size, layout, placement)) return EXIT_FAILURE;
    FILE *body_file = NULL;
    uint8_t *body;
    if (contiguous) {
        body = (uint8_t *)head + head_size;
    } else {
        body_file = tmpfile();
        if (!body_file || ftruncate(fileno(body_file), body_size)) return EXIT_FAILURE;
        body = map_region(body_file, body_size);
    }
    uint64_t (*offsets)[objects] = mmap(NULL, processes * sizeof(*offsets),
        PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (offsets == MAP_FAILED) return EXIT_FAILURE;

    for (int process = 0; process < processes; ++process) {
        for (int index = 0; index < objects; ++index) {
            uint64_t offset = nestedslotboxmalloc_allocate(head, 23);
            if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) return EXIT_FAILURE;
            offsets[process][index] = offset;
            memset(body + offset, process + 1, 23);
        }
    }

    for (int process = 0; process < processes; ++process) {
        pid_t child = fork();
        if (child < 0) return EXIT_FAILURE;
        if (child) continue;
        void *local_head = map_region(head_file, mapping_size);
        uint8_t *local_body = contiguous ? (uint8_t *)local_head + head_size
                                         : map_region(body_file, body_size);
        if (local_head == head || local_body == body) _exit(1);
        munmap(head, mapping_size);
        if (!contiguous) munmap(body, body_size);
        for (int index = 0; index < objects; ++index) {
            uint64_t offset = offsets[process][index];
            if (nestedslotboxmalloc_allocated_size(local_head, offset) != 24 ||
                local_body[offset] != process + 1 || local_body[offset + 22] != process + 1)
                _exit(1);
            nestedslotboxmalloc_free(local_head, offset);
            offset = nestedslotboxmalloc_allocate(local_head, 600);
            if (offset == NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) _exit(1);
            memset(local_body + offset, index, 600);
            offsets[process][index] = offset;
        }
        _exit(0);
    }

    for (int process = 0; process < processes; ++process) {
        int status;
        if (wait(&status) < 0 || !WIFEXITED(status) || WEXITSTATUS(status)) return EXIT_FAILURE;
    }
    for (int process = 0; process < processes; ++process) {
        for (int index = 0; index < objects; ++index) {
            uint64_t offset = offsets[process][index];
            if (nestedslotboxmalloc_allocated_size(head, offset) != 1024 ||
                body[offset] != index || body[offset + 599] != index) return EXIT_FAILURE;
            nestedslotboxmalloc_free(head, offset);
        }
    }
    nestedslotboxmalloc_destroy(head);
    munmap(offsets, processes * sizeof(*offsets));
    munmap(head, mapping_size);
    if (!contiguous) munmap(body, body_size);
    fclose(head_file);
    if (body_file) fclose(body_file);
    return EXIT_SUCCESS;
}

int main(void) {
    if (check_handoff(NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING) ||
        check_handoff(NESTEDSLOTBOXMALLOC_CONTIGUOUS, NESTEDSLOTBOXMALLOC_BIN_PACKING) ||
        check_handoff(NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_SPREAD) ||
        check_handoff(NESTEDSLOTBOXMALLOC_CONTIGUOUS, NESTEDSLOTBOXMALLOC_SPREAD)) return EXIT_FAILURE;
    puts("Cross-process handoff passed with separate and contiguous mappings");
    return EXIT_SUCCESS;
}

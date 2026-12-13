#define _GNU_SOURCE
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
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

int main(void) {
    size_t head_size = nestedslotboxmalloc_metadata_size(1024 * 1024);
    FILE *head_file = tmpfile();
    FILE *body_file = tmpfile();
    if (!head_file || !body_file || ftruncate(fileno(head_file), head_size) ||
        ftruncate(fileno(body_file), body_size)) return EXIT_FAILURE;
    void *head = map_region(head_file, head_size);
    uint8_t *body = map_region(body_file, body_size);
    uint64_t (*offsets)[objects] = mmap(NULL, processes * sizeof(*offsets),
        PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (offsets == MAP_FAILED || nestedslotboxmalloc_initialize(head, head_size, body_size))
        return EXIT_FAILURE;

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
        void *local_head = map_region(head_file, head_size);
        uint8_t *local_body = map_region(body_file, body_size);
        if (local_head == head || local_body == body) _exit(1);
        munmap(head, head_size);
        munmap(body, body_size);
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
    munmap(head, head_size);
    munmap(body, body_size);
    fclose(head_file);
    fclose(body_file);
    puts("Cross-process handoff at different mapping addresses passed");
    return EXIT_SUCCESS;
}

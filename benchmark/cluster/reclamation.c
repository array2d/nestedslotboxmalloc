#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned schedule, actor;
static int channel;
static void send_value(int socket, uint64_t value) {
    assert(write(socket, &value, sizeof(value)) == sizeof(value));
}
static uint64_t receive_value(int socket) {
    uint64_t value;
    assert(read(socket, &value, sizeof(value)) == sizeof(value));
    return value;
}
static void rendezvous(void) {
    send_value(channel, 1);
    assert(receive_value(channel) == 2);
}

#define BLOCKMALLOC_IMPLEMENTATION
#define NESTEDSLOTBOXMALLOC_IMPLEMENTATION
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>

enum { page_slot = 16, leaf_bytes = 512, parent_bytes = 32768, body_bytes = 64 * parent_bytes };
static nestedslotboxmalloc_head *head;
static nestedslotboxmalloc_context tree;
static nestedslotboxmalloc_node *parent;
static unsigned char *body;
static uint64_t objects[18];

static uint64_t allocate(size_t length, unsigned char value) {
    uint64_t offset = nestedslotboxmalloc_allocate(head, length);
    assert(offset <= body_bytes - length);
    memset(body + offset, value, length);
    return offset;
}
static void release(uint64_t offset, size_t length, unsigned char value) {
    assert(nestedslotboxmalloc_allocated_size(head, offset) >= length);
    for (size_t i = 0; i < length; ++i) assert(body[offset+i] == value);
    nestedslotboxmalloc_free(head, offset);
}

struct participant { pid_t process; int socket; };
static struct participant launch(unsigned role, int allocation) {
    int sockets[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
    pid_t process = fork();
    assert(process >= 0);
    if (!process) {
        alarm(10);
        close(sockets[0]);
        actor = role;
        channel = sockets[1];
        if (allocation) send_value(channel, allocate(128, 99));
        else nestedslotboxmalloc_free(head, objects[page_slot + role - 1]);
        _exit(0);
    }
    close(sockets[1]);
    assert(receive_value(sockets[0]) == 1);
    return (struct participant){process,sockets[0]};
}
static void join(struct participant worker) {
    int status;
    assert(waitpid(worker.process,&status,0)==worker.process && WIFEXITED(status) && !WEXITSTATUS(status));
    close(worker.socket);
}

static void reuse(int retired) {
    uint64_t remainder = allocate(48 * leaf_bytes, 71);
    assert(remainder == page_slot * leaf_bytes);
    uint64_t other = allocate(600, 72);
    assert(other / parent_bytes == 1 && tree.nodes->children[1] == retired);
    assert(tree.nodes[retired].level == 2);
    release(other, 600, 72);
    release(remainder, 48 * leaf_bytes, 71);
}

static void sibling(int retired) {
    struct participant reader = launch(1,1);
    assert(atomic_load(&head->access[1].protected_offset) < page_slot * leaf_bytes);
    nestedslotboxmalloc_free(head,objects[page_slot]);
    assert(parent->leaf_pages[0] == -1 && head->node_pool.free_next_id == retired);
    uint64_t occupied, fresh;
    if (schedule == 0) {
        occupied=allocate(48 * leaf_bytes,71);
        fresh=allocate(600,72);
        assert(tree.nodes->children[1]==retired && parent->leaf_pages[0]==-1);
    } else {
        occupied=nestedslotboxmalloc_allocate_record(&tree);
        assert(occupied==(uint64_t)retired);
        fresh=allocate(256,72);
        assert(fresh/leaf_bytes==page_slot && parent->leaf_pages[0]>=0 && parent->leaf_pages[0]!=retired);
    }
    send_value(reader.socket,2);
    uint64_t replacement=receive_value(reader.socket);
    join(reader);
    if (schedule==0) assert(replacement/parent_bytes==1);
    else assert(replacement/leaf_bytes==page_slot && replacement+128<=fresh);
    release(replacement,128,99);
    release(fresh,schedule==0?600:256,72);
    if (schedule==0) release(occupied,48*leaf_bytes,71);
    else nestedslotboxmalloc_return_record(&tree,retired);
}

static void shared_page(int retired) {
    struct participant left=launch(1,0), right=launch(2,0);
    uint64_t mask=UINT64_C(3)<<page_slot;
    assert(!(atomic_load(parent->open_children)&mask) && (atomic_load(parent->child_mask)&mask)==mask);
    struct participant first=schedule==3?right:left, last=schedule==3?left:right;
    send_value(first.socket,2);
    if (schedule==4) send_value(last.socket,2);
    join(first);
    if (schedule!=4) {
        assert(parent->leaf_pages[0]==retired && head->node_pool.used_blocks==3);
        send_value(last.socket,2);
    }
    join(last);
    assert(parent->leaf_pages[0]==-1 && head->node_pool.used_blocks==2);
    reuse(retired);
}

static nestedslotboxmalloc_access *enter_reader(void) {
    actor=2;
    nestedslotboxmalloc_access *access=nestedslotboxmalloc_enter(head);
    actor=0;
    return access;
}

static void registration(int retired) {
    assert(atomic_load(&head->registered_accesses)==1);
    nestedslotboxmalloc_context reader=tree;
    if (schedule!=5) reader.access=enter_reader();
    if (schedule==7) {
        nestedslotboxmalloc_protect(reader.access,objects[page_slot]);
        assert(atomic_load(parent->open_children)&(UINT64_C(1)<<page_slot));
    }
    struct participant closer=launch(1,0);
    assert(!(atomic_load(parent->open_children)&(UINT64_C(1)<<page_slot)));
    if (schedule==5) reader.access=enter_reader();
    assert(atomic_load(&head->registered_accesses)==7);
    if (schedule!=7) {
        assert(!nestedslotboxmalloc_enter_open_child(&reader,parent,page_slot,0,page_slot*leaf_bytes,1));
        assert(reader.contended);
    } else assert(parent->leaf_pages[0]==retired);
    nestedslotboxmalloc_leave(reader.access);
    send_value(closer.socket,2);
    join(closer);
    assert(parent->leaf_pages[0]==-1);
    reuse(retired);
}

int main(int arguments, char **values) {
    assert(arguments==2);
    schedule=strtoul(values[1],NULL,10);
    assert(schedule<8);
    alarm(15);
    size_t bytes=nestedslotboxmalloc_metadata_size(65536);
    head=mmap(NULL,bytes,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
    body=mmap(NULL,body_bytes,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
    assert(head!=MAP_FAILED && body!=MAP_FAILED);
    assert(!nestedslotboxmalloc_initialize(head,bytes,body_bytes,NESTEDSLOTBOXMALLOC_SEPARATE,NESTEDSLOTBOXMALLOC_BIN_PACKING));
    tree=nestedslotboxmalloc_tree(head);
    unsigned count=schedule>=2 && schedule<=4 ? 18 : 17;
    for (unsigned i=0;i<count;++i) {
        objects[i]=allocate(i==page_slot && schedule<2 ? 256 : 504,(unsigned char)(i+1));
        assert(objects[i]/leaf_bytes==i);
    }
    parent=&tree.nodes[tree.nodes->children[0]];
    int retired=parent->leaf_pages[0];
    assert(retired>0 && head->node_pool.used_blocks==3);
    if (schedule<2) sibling(retired);
    else if (schedule<5) shared_page(retired);
    else registration(retired);
    for (unsigned i=0;i<page_slot;++i) release(objects[i],504,(unsigned char)(i+1));
    assert(head->node_pool.used_blocks==1 && !atomic_load(tree.nodes->child_mask));
    for (unsigned i=0;i<3;++i) assert(atomic_load(&head->access[i].protected_offset)==UINT64_MAX);
    nestedslotboxmalloc_destroy(head);
    assert(!munmap(head,bytes) && !munmap(body,body_bytes));
    printf("%u,%d,16,1\n",schedule,retired);
}

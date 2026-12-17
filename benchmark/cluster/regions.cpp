#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sched.h>
#include <boost/interprocess/managed_external_buffer.hpp>
static unsigned char *control_memory(size_t bytes) {
    void *memory = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) std::abort();
    return static_cast<unsigned char *>(memory);
}

[[maybe_unused]] static unsigned char *shared(size_t bytes) {
    constexpr size_t reservation = size_t{7} << 40;
    static auto *base = static_cast<unsigned char *>(mmap(nullptr, reservation, PROT_NONE,
                                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    static size_t used = 0;
    size_t extent = (bytes + 65535) & ~size_t{65535};
    if (base == MAP_FAILED || extent > reservation - used) std::abort();
    auto *start = base + used;
    used += extent;
    if (mmap(start, bytes, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED | MAP_ANONYMOUS, -1, 0) != start)
        std::abort();
    return start;
}
[[noreturn]] static void mapping_error(const char *operation) {
    std::perror(operation);
    std::exit(70);
}
static unsigned char *shared_pages(size_t bytes) {
    int descriptor=memfd_create("shared-pages",MFD_CLOEXEC|MFD_ALLOW_SEALING);
    if(descriptor<0) mapping_error("memfd_create");
    if(ftruncate(descriptor,bytes)) mapping_error("ftruncate");
    if(fcntl(descriptor,F_ADD_SEALS,F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_SEAL)) mapping_error("F_ADD_SEALS");
    void *memory=mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_SHARED,descriptor,0);
    if(memory==MAP_FAILED) mapping_error("mmap");
    close(descriptor);
    return static_cast<unsigned char *>(memory);
}
extern "C" {
#include <nestedslotboxmalloc/nestedslotboxmalloc.h>
size_t logical_span(size_t);
int initialize_region(void *,size_t,size_t);
extern unsigned active_reader;
unsigned long long leaf_exclusion_mask;
extern unsigned long closures, scanned_readers, reader_waits, closure_nanoseconds;
void register_readers(void *,unsigned);
unsigned registered_readers(void *);
extern unsigned long candidate_probes, prefix_exclusions, bitmap_searches, child_creations;
unsigned long record_usage(void *);
unsigned long record_peak(void *);
}
namespace interprocess = boost::interprocess;
using Algorithm = interprocess::rbtree_best_fit<interprocess::mutex_family,interprocess::offset_ptr<void>,8>;
using Region = interprocess::basic_managed_external_buffer<char,Algorithm,interprocess::iset_index>;
constexpr size_t mebibyte=1ul<<20, page_bytes=4096;
constexpr size_t failure=UINT64_MAX;
static void require(bool condition) { if(!condition) std::abort(); }
static unsigned long now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
extern "C" unsigned long observation_nanoseconds() { return now(); }
static unsigned long partition_misses;
static unsigned long mix(unsigned long value) {
    value+=0x9e3779b97f4a7c15ul;
    value=(value^(value>>30))*0xbf58476d1ce4e5b9ul;
    value=(value^(value>>27))*0x94d049bb133111ebul;
    return value^(value>>31);
}
static void bind_processor(unsigned processor) {
    cpu_set_t mask;
    require(!sched_getaffinity(0,sizeof(mask),&mask));
    unsigned ordinal=0;
    int chosen=0;
    for(;chosen<CPU_SETSIZE;++chosen)
        if(CPU_ISSET(chosen,&mask) && ordinal++==processor) break;
    require(chosen<CPU_SETSIZE);
    CPU_ZERO(&mask);
    CPU_SET(chosen,&mask);
    require(!sched_setaffinity(0,sizeof(mask),&mask));
}
struct SharedSpace {
    unsigned count;
    size_t body_size, width, total;
    unsigned char *body;
    void *head=nullptr;
    Region trees[4096];
    size_t metadata_bytes;
    SharedSpace(unsigned regions,size_t bytes,size_t pool_size):count(regions),body_size(bytes) {
        require(count<=4096 && !(count&(count-1)));
        size_t metadata=nestedslotboxmalloc_metadata_size(pool_size);
        total=body_size+metadata;
        width=count?(total/count)&~size_t(7):body_size;
        body=body_size>128*mebibyte?shared_pages(total):shared(total);
        if(count) {
            for(unsigned index=0;index<count;++index)
                trees[index]=Region(interprocess::create_only,body+index*width,width);
            metadata_bytes=consumed(0);
        } else {
            metadata_bytes=metadata;
            head=body+body_size;
            size_t span=logical_span(body_size);
            require(!initialize_region(head,metadata,span));
            if(span>body_size) require(nestedslotboxmalloc_allocate(head,span-body_size)==body_size);
        }
    }
    size_t allocate(size_t size,size_t sequence,size_t previous) {
        if(!count) return nestedslotboxmalloc_allocate(head,size);
        unsigned start=previous==failure ? mix(sequence)&(count-1) : previous/width;
        for(unsigned distance=0;distance<count;++distance) {
            auto &tree=trees[(start+distance)&(count-1)];
            void *result=tree.allocate(size,std::nothrow);
            if(result) return static_cast<unsigned char *>(result)-body;
            if constexpr (COUNT_PARTITION_MISSES) ++partition_misses;
        }
        return failure;
    }
    void release(size_t offset) {
        if(!count) nestedslotboxmalloc_free(head,offset);
        else trees[offset/width].deallocate(body+offset);
    }
    void report_residency(unsigned epoch) const {
        std::printf("residency,%u,%zu,%zu,%zu,%zu\n",epoch,body_size,total,
            count?0:logical_span(body_size),resident_bytes());
    }
    size_t resident_bytes() const {
        std::vector<unsigned char> residency(1<<18);
        size_t pages=0;
        for(size_t start=0;start<total;start+=residency.size()*page_bytes) {
            size_t bytes=std::min(total-start,residency.size()*page_bytes);
            if(mincore(body+start,bytes,residency.data())) mapping_error("mincore");
            for(size_t index=0;index<(bytes+page_bytes-1)/page_bytes;++index) pages+=residency[index]&1;
        }
        return pages*page_bytes;
    }
    size_t consumed(size_t reserved) {
        if(!count) return reserved+(total-body_size);
        size_t used=total;
        for(unsigned index=0;index<count;++index) used-=trees[index].get_free_memory();
        return used;
    }
    ~SharedSpace() {
        if(!count) {
            if(logical_span(body_size)>body_size) nestedslotboxmalloc_free(head,body_size);
            require(record_usage(head)==1);
            nestedslotboxmalloc_destroy(head);
        }
        for(unsigned index=0;index<count;++index)
            require(trees[index].all_memory_deallocated() && trees[index].check_sanity());
    }
};
enum Sequence { mixed, boundary, varied, fixed, dense };
static unsigned length(unsigned distribution,unsigned index) {
    constexpr unsigned sizes[]={23,64,128,256,600,1024,2312,4096};
    constexpr unsigned limits[]={503,504,505,511,512,513,514,1025};
    switch(distribution) {
        case mixed:return sizes[index%8];
        case boundary:return limits[index%8];
        case varied:return 8+mix(index+1234567)%4089;
        case fixed:return 600;
        case dense:return 504;
        case 5:return 512;
        case 6:return 520;
        case 7:return (128u<<10)<<(index%8);
        default:std::abort();
    }
}
struct Object {
    size_t offset;
    unsigned size,identity;
};
template<bool writing>
static void visit_pages(unsigned char *address,Object object) {
    for(size_t index=0;index<object.size;index+=page_bytes) {
        uint64_t expected=(uint64_t{object.identity}<<32)|index;
        if constexpr(writing) std::memcpy(address+index,&expected,sizeof(expected));
        else {
            uint64_t observed;
            std::memcpy(&observed,address+index,sizeof(observed));
            require(observed==expected);
        }
    }
    if constexpr(writing) address[object.size-1]=object.identity;
    else require(address[object.size-1]==static_cast<unsigned char>(object.identity));
}
static void write_object(SharedSpace &space,Object object) {
    require(!(object.offset&7) && object.offset+object.size<=space.total);
    unsigned char *address=space.body+object.offset;
    if(space.body_size>128*mebibyte) return visit_pages<true>(address,object);
    std::memset(address,object.identity,object.size);
    std::memcpy(address,&object.identity,sizeof(object.identity));
}
static void check_object(SharedSpace &space,Object object) {
    unsigned char *address=space.body+object.offset;
    if(space.body_size>128*mebibyte) return visit_pages<false>(address,object);
    require(!std::memcmp(address,&object.identity,sizeof(object.identity)));
    for(unsigned index=sizeof(object.identity);index<object.size;++index)
        require(address[index]==static_cast<unsigned char>(object.identity));
}
static size_t verify(SharedSpace &space,Object *objects,unsigned size,bool contents) {
    size_t reserved=0;
    std::vector<std::pair<size_t,size_t>> intervals;
    intervals.reserve(size);
    for(unsigned index=0;index<size;++index) {
        Object object=objects[index];
        if(!object.size) continue;
        if(contents) check_object(space,object);
        size_t capacity=space.count?object.size:nestedslotboxmalloc_allocated_size(space.head,object.offset);
        require(capacity>=object.size && object.offset+capacity<=(space.count?space.total:space.body_size));
        reserved+=capacity;
        intervals.emplace_back(object.offset,object.offset+capacity);
    }
    std::sort(intervals.begin(),intervals.end());
    for(size_t index=1;index<intervals.size();++index)
        require(intervals[index-1].second<=intervals[index].first);
    return reserved;
}
static size_t percentile(std::vector<size_t> &samples,size_t permille=990) {
    if(samples.empty()) return 0;
    size_t index=(samples.size()*permille+999)/1000-1;
    std::nth_element(samples.begin(),samples.begin()+index,samples.end());
    return samples[index];
}
constexpr unsigned maximum_objects=500000;
struct alignas(64) Worker {
    size_t start,finish,done;
    unsigned failure_size,failure_index;
    unsigned long probes,exclusions,searches,creations,misses;
    unsigned long closed,scanned,waits,duration;
};
struct Replacement {
    pthread_barrier_t barrier;
    Worker workers[8];
    unsigned previous,count,generation;
    bool finish;
    Object objects[maximum_objects];
    size_t allocations[maximum_objects],releases[maximum_objects];
    void wait() {
        int code=pthread_barrier_wait(&barrier);
        require(code==0 || code==PTHREAD_BARRIER_SERIAL_THREAD);
    }
};
struct Pattern {
    unsigned distribution;
    bool rotate;
    unsigned size(unsigned index,unsigned generation) const {
        unsigned slot=rotate?(index&~7u)+((index+generation)&7u):index;
        return length(distribution,slot);
    }
};
static void replace(SharedSpace &space, Replacement &state, unsigned workers,unsigned role,Pattern pattern,unsigned mode) {
    bool measured=mode==1;
    active_reader=role;
    bind_processor(role);
    auto &worker=state.workers[role];
    for(;;) {
        state.wait();
        if(state.finish) _exit(0);
        unsigned generation=state.generation;
        bool replacing=state.previous==state.count;
        unsigned begin=replacing?0:state.previous;
        worker={};
        candidate_probes=prefix_exclusions=bitmap_searches=child_creations=0;
        partition_misses=closures=scanned_readers=reader_waits=closure_nanoseconds=0;
        worker.start=now();
        unsigned stripe=(role+generation)%workers;
        for(unsigned group=begin+stripe*8;group<state.count && !worker.failure_size;group+=workers*8) {
            for(unsigned index=group;index<group+8;++index) {
                Object &object=state.objects[index];
                auto start=mode==2 && replacing?now():0;
                if(replacing) {
                    require(object.identity==(generation-1)*maximum_objects+index);
                    check_object(space,object);
                    auto before=measured?now():0;
                    space.release(object.offset);
                    if(measured) state.releases[index]=now()-before;
                    object.size=0;
                }
                unsigned size=pattern.size(index,generation);
                size_t identity=generation*maximum_objects+index;
                auto before=measured?now():0;
                size_t offset=space.allocate(size,identity,replacing?object.offset:failure);
                if(measured) state.allocations[index]=now()-before;
                if(offset==failure) {
                    worker.failure_size=size;
                    worker.failure_index=index;
                    break;
                }
                object={offset,size,static_cast<unsigned>(identity)};
                write_object(space,object);
                if(mode==2 && replacing) state.allocations[index]=now()-start;
                ++worker.done;
            }
        }
        worker.finish=now();
        worker.probes=candidate_probes;
        worker.exclusions=prefix_exclusions;
        worker.searches=bitmap_searches;
        worker.creations=child_creations;
        worker.misses=partition_misses;
        worker.closed=closures;
        worker.scanned=scanned_readers;
        worker.waits=reader_waits;
        worker.duration=closure_nanoseconds;
        state.wait();
    }
}
static void parallel(SharedSpace &space,unsigned workers,Pattern pattern,unsigned mode,unsigned goal,unsigned rounds) {
    require(mode<=2);
    bool measured=mode==1;
    require(workers==8 || workers==1);
    auto &state=*new (control_memory(sizeof(Replacement))) Replacement{};
    pthread_barrierattr_t attributes;
    require(!pthread_barrierattr_init(&attributes));
    require(!pthread_barrierattr_setpshared(&attributes,PTHREAD_PROCESS_SHARED));
    require(!pthread_barrier_init(&state.barrier,&attributes,workers+1));
    pthread_barrierattr_destroy(&attributes);
    pid_t processes[8];
    for(unsigned role=0;role<workers;++role) {
        processes[role]=fork();
        require(processes[role]>=0);
        if(!processes[role]) replace(space,state,workers,role,pattern,mode);
    }
    size_t payload=0;
    unsigned total=0;
    bool scaled=pattern.distribution==7;
    std::vector<unsigned> targets;
    if(!scaled) for(unsigned size:{0u,32u,64u,96u}) if(size<goal) targets.push_back(size);
    targets.push_back(goal);
    for(unsigned target:targets) {
        state.previous=state.count;
        do {
            for(unsigned item=0;item<64;++item) payload+=length(pattern.distribution,total++);
        } while((!scaled && total<2048) || payload<target*mebibyte);
        require(total<=maximum_objects);
        state.count=total;
        size_t elapsed=0,completed=0,successful=0;
        unsigned failed=0,failed_index=0;
        unsigned repeats=rounds && target==goal?rounds:(32768+total-1)/total;
        std::vector<size_t> allocations,releases;
        for(unsigned epoch=0;epoch<=repeats;++epoch) {
            if(epoch) {
                state.previous=total;
                ++state.generation;
            }
            state.wait();
            state.wait();
            unsigned long start=UINT64_MAX,end=0,done=0,first_failure=UINT64_MAX;
            unsigned long probes=0,exclusions=0,searches=0,creations=0,misses=0;
            unsigned long closed=0,scanned=0,waits=0,duration=0;
            for(unsigned role=0;role<workers;++role) {
                auto &worker=state.workers[role];
                start=std::min(start,worker.start);
                end=std::max(end,worker.finish);
                done+=worker.done;
                probes+=worker.probes;
                exclusions+=worker.exclusions;
                searches+=worker.searches;
                creations+=worker.creations;
                misses+=worker.misses;
                closed+=worker.closed;
                scanned+=worker.scanned;
                waits+=worker.waits;
                duration+=worker.duration;
                if(worker.failure_size && worker.finish<first_failure) {
                    first_failure=worker.finish;
                    failed=worker.failure_size;
                    failed_index=worker.failure_index;
                }
            }
            if(rounds && target==goal && epoch) {
                if(!failed) require(done==total);
                if(measured && !failed) {
                    allocations.assign(state.allocations,state.allocations+total);
                    releases.assign(state.releases,state.releases+total);
                }
                size_t replacement_99=0,replacement_999=0;
                if(mode==2 && !failed) {
                    std::vector<size_t> replacements(state.allocations,state.allocations+total);
                    replacement_99=percentile(replacements);
                    replacement_999=percentile(replacements,999);
                }
                bool inspect=mode || failed || epoch==rounds;
                size_t reserved=inspect?verify(space,state.objects,total,true):0;
                size_t live=0;
                if(inspect) {
                    for(unsigned index=0;index<total;++index) live+=state.objects[index].size;
                    if(!failed) require(live==payload);
                }
                std::printf("epoch,%u,%u,%zu,%zu,%zu,%zu,%zu,%zu,%lu,%lu,%zu,%zu,%s,%u,%lu,%u,%u,%lu,%lu,%lu,%lu,%zu,%zu,%zu,%lu,%lu,%lu,%lu,%lu,%u\n",
                    target,total,payload,live,reserved,inspect?space.consumed(reserved):0,
                    space.count?0:record_usage(space.head),space.count?0:record_peak(space.head),
                    failed?0ul:done,end-start,failed?0:percentile(allocations),failed?0:percentile(releases),
                    failed?"replace-failed":"complete",failed,failed?done:0ul,epoch,failed_index,probes,exclusions,searches,creations,
                    replacement_99,replacement_999,space.metadata_bytes,misses,closed,scanned,waits,duration,
                    space.count?0:registered_readers(space.head));
                if(scaled) space.report_residency(epoch);
                std::fflush(stdout);
                if(failed) break;
                continue;
            }
            if(failed) {
                successful=done;
                break;
            }
            require(done==(epoch?total:total-state.previous));
            if(!epoch) continue;
            elapsed+=end-start;
            completed+=total;
            if(measured) {
                allocations.insert(allocations.end(),state.allocations,state.allocations+total);
                releases.insert(releases.end(),state.releases,state.releases+total);
            }
        }
        if(rounds && target==goal && state.previous==total) break;
        auto reserved=verify(space,state.objects,total,true);
        size_t live=0;
        for(unsigned index=0;index<total;++index) live+=state.objects[index].size;
        if(!failed) require(live==payload && completed==total*repeats);
        std::printf("replacement,%u,%u,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%s,%u,%zu,0,%u,0,0,0,0,0,0,%zu,0,0,0,0,0,%u\n",
            target,total,payload,live,reserved,space.consumed(reserved),
            space.count?0:record_usage(space.head),space.count?0:record_peak(space.head),
            completed,elapsed,percentile(allocations),percentile(releases),
            failed?(state.previous==total?"replace-failed":"fill-failed"):"complete",failed,successful,failed_index,
            space.metadata_bytes,space.count?0:registered_readers(space.head));
        if(scaled) space.report_residency(0);
        std::fflush(stdout);
        if(failed) break;
    }
    state.finish=true;
    state.wait();
    for(unsigned role=0;role<workers;++role) {
        int status;
        require(waitpid(processes[role],&status,0)==processes[role] && WIFEXITED(status) && !WEXITSTATUS(status));
    }
    require(!pthread_barrier_destroy(&state.barrier));
    for(unsigned index=0;index<total;++index)
        if(state.objects[index].size) space.release(state.objects[index].offset);
}
int main(int count,char **arguments) {
    require(count==8 || count==9 || count==10);
    if(count==10 && std::stoul(arguments[2])!=7) {
        unsigned long long enabled=std::stoull(arguments[--count]);
        require(enabled<=1);
        leaf_exclusion_mask=0ull-enabled;
    }
    bool scaled=count==10;
    require(scaled==(std::stoul(arguments[2])==7));
    if(scaled) require(sysconf(_SC_PAGESIZE)==page_bytes);
    SharedSpace space(std::stoul(arguments[1]),(scaled?std::stoul(arguments[8]):128)*mebibyte,
                      (scaled?std::stoul(arguments[9]):4)*mebibyte);
    if(count==9) {
        unsigned readers=std::stoul(arguments[8]);
        require(!space.count && (readers==8 || readers==16 || readers==32));
        register_readers(space.head,readers);
    }
    Pattern pattern{static_cast<unsigned>(std::stoul(arguments[2])),bool(std::stoul(arguments[3]))};
    parallel(space,std::stoul(arguments[4]),pattern,std::stoul(arguments[5]),
             std::stoul(arguments[6]),std::stoul(arguments[7]));
}

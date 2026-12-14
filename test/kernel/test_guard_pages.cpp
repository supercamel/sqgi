// Generated machine code is not instrumented by ASan. Guard pages ensure an
// invalid load/store cannot touch either side of the declared array.
#include "kernel/kernel.h"
#include <iostream>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif
using namespace sqkernel;
struct Guarded {
    size_t page;void *base;
    Guarded() {
#ifdef _WIN32
        SYSTEM_INFO info;GetSystemInfo(&info);page=info.dwPageSize;
        base=VirtualAlloc(nullptr,page*3,MEM_RESERVE|MEM_COMMIT,PAGE_NOACCESS);
        DWORD old;if(!base||!VirtualProtect((char*)base+page,page,PAGE_READWRITE,&old))throw std::runtime_error("VirtualAlloc/Protect");
#else
        page=(size_t)sysconf(_SC_PAGESIZE);base=mmap(nullptr,page*3,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if(base==MAP_FAILED||mprotect((char*)base+page,page,PROT_READ|PROT_WRITE))throw std::runtime_error("mmap/mprotect");
#endif
    }
    ~Guarded(){
#ifdef _WIN32
        VirtualFree(base,0,MEM_RELEASE);
#else
        munmap(base,page*3);
#endif
    }
    uint64_t *data(){return (uint64_t*)((char*)base+page);}
};
int main() {
    if(!supported())return 77;
    try {
        Guarded memory;size_t n=memory.page/8;
        auto module=compile("export i64 read(in i64 a["+std::to_string(n)+"], i64 i) { return a[i]; }\n"
            "export void write(inout i64 a["+std::to_string(n)+"], i64 i) { a[i] = 42; }\n"
            "export i64 dynamic_read(in i64 a[], i64 i) { return a[i]; }\n"
            "export void dynamic_write(inout i64 a[], i64 i) { a[i] = 42; }\n"
            "export i64 byte_read(in u8 a[], i64 i) { return a[i]; }\n"
            "export i64 fixed_byte_read(in u8 a["+std::to_string(memory.page)+"], i64 i) { return a[i]; }","guard-pages.sqk");
        for(size_t fn=0;fn<4;++fn) {
            for(size_t i=0;i<n;++i)memory.data()[i]=19;
            for(int64_t index:{int64_t(-1),int64_t(n),INT64_MIN,INT64_MAX,int64_t(0),int64_t(n-1)}) {
                uint64_t args[]={(uint64_t)(uintptr_t)memory.data(),(uint64_t)index,n};Call call{args,0,100,0};
                bool valid=index>=0&&uint64_t(index)<n;
                if(execute(*module,fn,call)!=(valid?Success:BoundsError))throw std::runtime_error("guard status");
                if(valid && (fn%2==0?call.result!=19:memory.data()[index]!=42))throw std::runtime_error("guard result");
            }
            for(size_t i=1;i+1<n;++i)if(memory.data()[i]!=19)throw std::runtime_error("unexpected write");
        }
        // Even a pointer into inaccessible memory is safe for an empty view:
        // bounds must fail before any generated load or store executes.
        for(size_t fn=2;fn<5;++fn) {
            uint64_t args[]={(uint64_t)(uintptr_t)memory.base,0,0}; Call call{args,0,100,0};
            if(execute(*module,fn,call)!=BoundsError) throw std::runtime_error("empty dynamic guard status");
        }
        // A word-sized load of the last valid byte would cross into the guard page.
        auto *bytes=reinterpret_cast<unsigned char*>(memory.data());
        bytes[0]=128;bytes[memory.page-1]=255;
        for(size_t fn:{4,5}) {
            for(int64_t i:{int64_t(-1),int64_t(memory.page),INT64_MIN,INT64_MAX,int64_t(0),int64_t(memory.page-1)}) {
                uint64_t args[]={(uint64_t)(uintptr_t)bytes,(uint64_t)i,memory.page};
                Call call{args,0,100,0};
                bool valid=i>=0 && uint64_t(i)<memory.page;
                if(execute(*module,fn,call)!=(valid?Success:BoundsError) || (valid && call.result!=bytes[i]))
                    throw std::runtime_error("guarded byte load");
            }
        }
        // Place both views against a guard page. Exercise every tail length
        // after one or two groups, with either side of each view protected.
        Guarded target;
        auto copy=compile(R"(
            export void move_cells(in i64 src[23], inout i64 dst[23], i64 count) {
                require(count>=0 && count<=23);
                for(i64 i=0;i<count;i+=1) {dst[i]=src[i];}
            }
            export void update(inout f64 data[23], i64 count) {
                require(count>=0 && count<=23);
                for(i64 i=0;i<count;i+=1) {data[i]=data[i]*2.0+1.0;}
            }
        )","guarded-copy.sqk");
        for(size_t start:{size_t(0),n-23}) for(uint64_t count=0;count<=23;++count) {
            auto *src=memory.data()+start,*dst=target.data()+start;
            for(size_t i=0;i<23;++i) {src[i]=i+1;dst[i]=0;}
            uint64_t args[]={(uintptr_t)src,(uintptr_t)dst,count};
            Call call{args,0,24,0};
            if(execute(*copy,0,call)!=Success || call.fuel!=23-count)
                throw std::runtime_error("guarded copy status");
            for(size_t i=0;i<23;++i)
                if(dst[i]!=(i<count?i+1:0) || src[i]!=i+1)
                    throw std::runtime_error("guarded copy mismatch");
            for(size_t i=0;i<23;++i) dst[i]=0;
            uint64_t values[]={(uintptr_t)dst,count};
            Call update{values,0,24,0};
            if(execute(*copy,1,update)!=Success || update.fuel!=23-count)
                throw std::runtime_error("guarded map status");
            for(size_t i=0;i<23;++i)
                if(dst[i]!=(i<count?0x3ff0000000000000ULL:0))
                    throw std::runtime_error("guarded map mismatch");
        }
        // A dynamic range can end exactly on an inaccessible page. Keep
        // both ends protected in turn, including a completely empty view.
        auto ranges=compile(R"(
            export void transfer(in i64 src[], inout i64 dst[], i64 first) {
                for(i64 i=0;i<src.len();i+=1) {dst[first+i]=src[i];}
            }
            export void fill(inout i64 dst[], i64 first, i64 end) {
                for(i64 i=first;i<end;i+=1) {dst[i]=-1;}
            }
        )","guarded-ranges.sqk");
        unsigned cases=135;
        for(bool right:{false,true}) for(size_t count=0;count<=35;++count) {
            auto *src=memory.data()+(right?n-count:0);
            auto *dst=target.data()+(right?n-count:0);
            for(size_t i=0;i<count;++i) {src[i]=i+1;dst[i]=0;}
            uint64_t args[]={(uintptr_t)src,(uintptr_t)dst,0,count,count};
            Call move{args,0,count+1,0};
            if(execute(*ranges,0,move)!=Success || move.fuel)
                throw std::runtime_error("guarded range copy");
            for(size_t i=0;i<count;++i)
                if(dst[i]!=i+1 || src[i]!=i+1) throw std::runtime_error("range copy data");
            for(size_t extra:{0,1}) {
                uint64_t fillArgs[]={(uintptr_t)dst,0,count+extra,count};
                Call fill{fillArgs,0,count+1,0};
                if(execute(*ranges,1,fill)!=(extra?BoundsError:Success) || fill.fuel)
                    throw std::runtime_error("guarded range fill");
                for(size_t i=0;i<count;++i) {
                    if(dst[i]!=UINT64_MAX) throw std::runtime_error("range fill data");
                    dst[i]=0;
                }
            }
            cases+=3;
        }
        std::cout<<cases<<" protected-page fixed/dynamic read/write cases passed\n";
    }catch(const std::exception &e){std::cerr<<e.what()<<"\n";return 1;}
}

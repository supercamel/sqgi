#include "sqgi_kernel.h"
#include "sqgi_async.h"
#include "sqgi_vm.h"
#include "sqgi_signal.h"
#include "kernel/kernel.h"
#include <atomic>
#include <cstring>
#include <cstdio>
#include <limits>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <new>
#include <vector>
#ifdef SQGI_ENABLE_LLVM_SQUIRREL
#include "kernel/inline.h"
#endif

namespace {
using namespace sqkernel;
char holder_tag, buffer_tag;
#ifdef SQGI_ENABLE_LLVM_SQUIRREL
std::atomic<uint64_t> next_identity{1};
#endif
struct Holder {
    std::shared_ptr<Module> module;
    size_t index;
    std::vector<const Record*> schemas;
    std::string error;
    PreparedCall prepared;
#ifdef SQGI_ENABLE_LLVM_SQUIRREL
    const uint64_t identity=next_identity.fetch_add(1,std::memory_order_relaxed);
#endif
    SQObjectType scalar_types[4],result_type;
    Holder(const std::shared_ptr<Module> &module,size_t index):module(module),index(index),prepared{nullptr,true},scalar_types{},result_type(OT_NULL) {}
};
struct Buffer {
    std::shared_ptr<Module> module;
    Type type;
    const Record *schema; // Immutable record owned by module; null for scalars.
    size_t count, stride;
    std::shared_ptr<std::vector<uint64_t>> cells;
    bool instance;
    uint32_t read_locks;
    bool write_locked;
};
struct CloseFile { void operator()(FILE *file) const { fclose(file); } };
SQInteger release_holder(SQUserPointer p,SQInteger) { ((Holder*)p)->~Holder(); return 0; }
SQInteger release_buffer(SQUserPointer p,SQInteger) { ((Buffer*)p)->~Buffer(); return 0; }
template<class T> T *userdata(HSQUIRRELVM v,SQInteger i,void *wanted) {
    void *p=nullptr,*tag=nullptr;
    if(SQ_FAILED(sq_getuserdata(v,i,&p,&tag)) || tag!=wanted) throw std::runtime_error("kernel: invalid typed handle");
    return (T*)p;
}
std::string string_arg(HSQUIRRELVM v,SQInteger i) {
    const SQChar *s=nullptr; SQInteger length=0;
    if(SQ_FAILED(sq_getstringandsize(v,i,&s,&length))) throw std::runtime_error("kernel: expected string");
    return std::string(s,(size_t)length);
}
SQInteger integer_arg(HSQUIRRELVM v,SQInteger i) {
    SQInteger n=0;
    if(sq_gettype(v,i)!=OT_INTEGER || SQ_FAILED(sq_getinteger(v,i,&n))) throw std::runtime_error("kernel: expected i64 integer");
    return n;
}
uint64_t scalar_value(const HSQOBJECT &value,Type t) {
    uint64_t bits=0;
    if(t==Type::I64) {
        if(value._type!=OT_INTEGER) throw std::runtime_error("kernel: expected i64 integer");
        static_assert(sizeof(SQInteger)==8,"kernel prototype requires 64-bit Squirrel integers");
        memcpy(&bits,&value._unVal.nInteger,8);
    } else if(t==Type::F64) {
        if(value._type!=OT_FLOAT) throw std::runtime_error("kernel: expected f64 float (use 1.0, not 1)");
        static_assert(sizeof(SQFloat)==8,"kernel prototype requires binary64 Squirrel floats");
        memcpy(&bits,&value._unVal.fFloat,8);
    } else {
        if(value._type!=OT_BOOL) throw std::runtime_error("kernel: expected bool");
        bits=value._unVal.nInteger?1:0;
    }
    return bits;
}
uint64_t scalar(HSQUIRRELVM v,SQInteger i,Type t) {
    HSQOBJECT value;
    if(SQ_FAILED(sq_getstackobj(v,i,&value))) throw std::runtime_error("kernel: missing scalar argument");
    return scalar_value(value,t);
}
// Synchronous callers root the original string. Workers can outlive their VM,
// so give each async argument its own stable allocation before dispatch.
using ByteCopies=std::vector<std::string>;
uint64_t byte_buffer(const HSQOBJECT &value,const Parameter &p,uint64_t *arguments,ByteCopies *copies=nullptr) {
    static_assert(sizeof(SQChar)==1,"kernel byte buffers require byte strings");
    const SQChar *data=nullptr;
    SQInteger length=0;
    if(SQ_FAILED(sq_getobjstringandsize(&value,&data,&length)))
        throw std::runtime_error("kernel: expected string for byte buffer " + p.name);
    if(p.dynamic) arguments[p.length_slot]=(uint64_t)length;
    else if((size_t)length!=p.extent) throw std::runtime_error("kernel: byte buffer extent mismatch for " + p.name);
    if(copies) {
        copies->emplace_back(data,(size_t)length);
        data=copies->back().data();
    }
    return (uint64_t)(uintptr_t)data;
}
void push_scalar(HSQUIRRELVM v,Type t,uint64_t bits) {
    if(t==Type::F64) { double d; memcpy(&d,&bits,8); sq_pushfloat(v,d); }
    else if(t==Type::Bool) sq_pushbool(v,bits?SQTrue:SQFalse);
    else { SQInteger n; memcpy(&n,&bits,8); sq_pushinteger(v,n); }
}
const Record *record(const Buffer &b) {
    return b.schema;
}
size_t buffer_index(HSQUIRRELVM v,const Buffer &b) {
    SQInteger n=integer_arg(v,2);
    if(n<0 || (uint64_t)n>=b.count) throw std::runtime_error("kernel: host array index out of bounds");
    return (size_t)n*b.stride;
}
SQInteger buffer_get(HSQUIRRELVM v) {
    try {
        if(sq_gettop(v)!=2) throw std::runtime_error("kernel array.get expects index");
        auto b=userdata<Buffer>(v,1,&buffer_tag);
        if(b->write_locked) throw std::runtime_error("kernel: buffer is locked by an active async call");
        size_t offset=buffer_index(v,*b);
        if(auto r=record(*b)) {
            sq_newtable(v);
            for(size_t n=0;n<r->fields.size();++n) { sq_pushstring(v,r->fields[n].name.c_str(),-1); push_scalar(v,r->fields[n].type,(*b->cells)[offset+n]); sq_newslot(v,-3,SQFalse); }
        } else push_scalar(v,b->type,(*b->cells)[offset]);
        return 1;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
SQInteger buffer_set(HSQUIRRELVM v) {
    try {
        if(sq_gettop(v)!=3) throw std::runtime_error("kernel array.set expects index, value");
        auto b=userdata<Buffer>(v,1,&buffer_tag);
        if(b->write_locked || b->read_locks>0) throw std::runtime_error("kernel: buffer is locked by an active async call");
        size_t offset=buffer_index(v,*b);
        if(auto r=record(*b)) {
            if(sq_gettype(v,3)!=OT_TABLE || (size_t)sq_getsize(v,3)!=r->fields.size()) throw std::runtime_error("kernel: struct value requires exact field table");
            std::vector<uint64_t> values;
            for(auto &f:r->fields) {
                sq_pushstring(v,f.name.c_str(),-1);
                if(SQ_FAILED(sq_rawget(v,3))) throw std::runtime_error("kernel: missing struct field " + f.name);
                values.push_back(scalar(v,-1,f.type)); sq_poptop(v);
            }
            for(size_t n=0;n<values.size();++n) (*b->cells)[offset+n]=values[n];
        } else (*b->cells)[offset]=scalar(v,3,b->type);
        return 0;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
void method(HSQUIRRELVM v,const char *name,SQFUNCTION function) {
    sq_pushstring(v,name,-1); sq_newclosure(v,function,0); sq_newslot(v,-3,SQFalse);
}
void closure(HSQUIRRELVM v,const char *name,SQFUNCTION function,const std::shared_ptr<Module> &module,size_t index);
SQInteger invoke(HSQUIRRELVM v);
SQInteger buffer_len(HSQUIRRELVM v) {
    try {
        if(sq_gettop(v)!=1) throw std::runtime_error("kernel array.len expects no arguments");
        auto b=userdata<Buffer>(v,1,&buffer_tag);
        sq_pushinteger(v,(SQInteger)b->count); return 1;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
size_t instance_field(HSQUIRRELVM v,const Buffer &b) {
    if(!b.instance) throw std::runtime_error("kernel: expected typed instance");
    auto name=string_arg(v,2);
    for(size_t i=0;i<b.schema->fields.size();++i) if(b.schema->fields[i].name==name) return i;
    throw std::runtime_error("kernel: unknown typed field " + name);
}
SQInteger instance_get(HSQUIRRELVM v) {
    try {
        if(sq_gettop(v)!=2) throw std::runtime_error("kernel: invalid field read");
        auto b=userdata<Buffer>(v,1,&buffer_tag);
        if(b->write_locked) throw std::runtime_error("kernel: instance is locked by an active async call");
        auto i=instance_field(v,*b);
        push_scalar(v,b->schema->fields[i].type,(*b->cells)[i]); return 1;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
SQInteger instance_set(HSQUIRRELVM v) {
    try {
        if(sq_gettop(v)!=3) throw std::runtime_error("kernel: invalid field write");
        auto b=userdata<Buffer>(v,1,&buffer_tag);
        if(b->write_locked || b->read_locks>0) throw std::runtime_error("kernel: instance is locked by an active async call");
        auto i=instance_field(v,*b);
        (*b->cells)[i]=scalar(v,3,b->schema->fields[i].type); return 0;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
SQInteger invoke_async(HSQUIRRELVM v);
SQInteger instance_new(HSQUIRRELVM v) {
    try {
        if(sq_gettop(v)!=2) throw std::runtime_error("kernel class constructor expects no arguments");
        auto h=userdata<Holder>(v,-1,&holder_tag);
        const auto &r=h->module->records[h->index];
        Buffer value{h->module,Type::Void,&r,1,r.fields.size(),std::make_shared<std::vector<uint64_t>>(r.fields.size(),0),true,0,false};
        void *p=sq_newuserdata(v,sizeof(Buffer)); new(p) Buffer(std::move(value));
        sq_settypetag(v,-1,&buffer_tag); sq_setreleasehook(v,-1,release_buffer);
        sq_newtable(v); method(v,"_get",instance_get); method(v,"_set",instance_set);
        for(size_t i=0;i<h->module->functions.size();++i) {
            const auto &f=h->module->functions[i];
            if(f.owner==r.name) {
                std::string mname=f.name.substr(r.name.size()+1);
                closure(v,mname.c_str(),f.is_async?invoke_async:invoke,h->module,i);
            }
        }
        sq_setdelegate(v,-2); return 1;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
SQInteger array_new(HSQUIRRELVM v) {
    try {
        if(sq_gettop(v)!=4) throw std::runtime_error("kernel module.array expects type, count");
        auto h=userdata<Holder>(v,-1,&holder_tag);
        std::string type=string_arg(v,2); SQInteger count=integer_arg(v,3); size_t stride=1;
        Type element_type=type=="f64"?Type::F64:Type::I64;
        const Record *schema=nullptr;
        if(type!="f64" && type!="i64") {
            const Record *r=nullptr; for(auto &candidate:h->module->records) if(candidate.name==type) r=&candidate;
            if(!r) throw std::runtime_error("kernel: unknown array element type " + type);
            if(r->is_class) throw std::runtime_error("kernel: class arrays are not supported yet");
            schema=r; element_type=Type::Void; stride=r->fields.size();
        }
        if(count<0 || count>1048576 || (uint64_t)count*stride>8*1024*1024) throw std::runtime_error("kernel: array allocation limit exceeded");
        // Construct into a temporary first: allocation failure cannot leave a half-built userdata.
        Buffer value{h->module,element_type,schema,(size_t)count,stride,std::make_shared<std::vector<uint64_t>>((size_t)count*stride,0),false,0,false};
        void *p=sq_newuserdata(v,sizeof(Buffer)); new(p) Buffer(std::move(value));
        sq_settypetag(v,-1,&buffer_tag); sq_setreleasehook(v,-1,release_buffer);
        sq_newtable(v); method(v,"get",buffer_get); method(v,"set",buffer_set); method(v,"len",buffer_len); sq_setdelegate(v,-2);
        return 1;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
void run(Holder &h,const void *objects,SQInteger count,SQUnsignedInteger stride,HSQOBJECT &result) {
    const Function &f=h.module->functions[h.index];
    if(count!=(SQInteger)f.parameters.size()+(f.owner.empty()?1:0)) throw std::runtime_error("kernel: wrong argument count for " + f.name);
    uint64_t arguments[MaxParameters*2];
    struct Borrowed { Buffer *buffer; bool writable; };
    Borrowed borrowed[MaxParameters]; size_t borrowed_count=0;
    for(size_t n=0;n<f.parameters.size();++n) {
        const Parameter &p=f.parameters[n];
        // The VM supplies the actual object stride; no SQObjectPtr layout is
        // assumed here beyond its public SQObject base at each element.
        const HSQOBJECT &value=*reinterpret_cast<const HSQOBJECT*>(
            static_cast<const char*>(objects)+(n+(f.owner.empty()?1:0))*stride);
        if(!p.borrowed()) { arguments[n]=scalar_value(value,p.type); continue; }
        if(p.type==Type::ByteBuffer) { arguments[n]=byte_buffer(value,p,arguments); continue; }
        void *data=nullptr,*tag=nullptr;
        if(SQ_FAILED(sq_getobjuserdata(&value,&data,&tag)) || tag!=&buffer_tag)
            throw std::runtime_error("kernel: invalid typed handle");
        auto b=static_cast<Buffer*>(data);
        if(b->module!=h.module || b->type!=p.type || b->schema!=h.schemas[n] || b->instance!=p.instance || (!p.dynamic && b->count!=p.extent))
            throw std::runtime_error("kernel: array schema/extent mismatch for " + p.name);
        if(b->write_locked || (p.writable && b->read_locks>0))
            throw std::runtime_error("kernel: buffer is locked by an active async call");
        for(size_t j=0;j<borrowed_count;++j)
            if(borrowed[j].buffer==b && (borrowed[j].writable || p.writable))
                throw std::runtime_error("kernel: overlapping mutable arguments");
        borrowed[borrowed_count++]={b,p.writable};
        arguments[n]=(uint64_t)(uintptr_t)b->cells->data();
        if(p.dynamic) arguments[p.length_slot]=b->count;
    }
    // Both adapters retain the closure/module and all buffers for this call.
    // Generated code cannot call the VM, allocate, resize or release owners.
    Call call{arguments,0,1000000,0};
    Status status=execute(h.prepared,call);
    if(status!=Success) throw std::runtime_error(h.module->filename+":"+std::to_string(call.error_line)+": "+h.module->functions.at(call.error_function).name+": "+status_name(status));
    result._unVal.raw=0;
    if(f.result==Type::Void) result._type=OT_NULL;
    else if(f.result==Type::F64) {result._type=OT_FLOAT;memcpy(&result._unVal.fFloat,&call.result,8);}
    else {result._type=f.result==Type::Bool?OT_BOOL:OT_INTEGER;memcpy(&result._unVal.nInteger,&call.result,8);}
}
SQRESULT invoke_leaf(SQUserPointer context,const void *objects,SQInteger count,
                     SQUnsignedInteger stride,HSQOBJECT *result,const SQChar **error) {
    auto &h=*static_cast<Holder*>(context);
    try { run(h,objects,count,stride,*result);return SQ_OK; }
    catch(const std::exception &e) {
        // No retry: failures may follow writes. Own diagnostic text until the
        // VM copies it, without calling any VM API from this leaf callback.
        try {h.error=e.what();*error=h.error.c_str();}
        catch(...) {*error="kernel: failed to allocate error diagnostic";}
        return SQ_ERROR;
    }
}
// Small scalar exports and instance methods avoid the general argument walker. Guard
// every argument before entry; failures use the existing diagnostic path.
template<size_t N,bool Instance=false> SQRESULT invoke_scalars(SQUserPointer context,const void *objects,SQInteger count,
                     SQUnsignedInteger stride,HSQOBJECT *result,const SQChar **error) {
    auto &h=*static_cast<Holder*>(context);
    if(count!=SQInteger(N+1))return invoke_leaf(context,objects,count,stride,result,error);
    uint64_t arguments[(N+Instance)?(N+Instance):1];
    if(Instance) {
        const auto &receiver=*static_cast<const HSQOBJECT*>(objects);
        void *data=nullptr,*tag=nullptr;
        if(SQ_FAILED(sq_getobjuserdata(&receiver,&data,&tag)) || tag!=&buffer_tag)
            return invoke_leaf(context,objects,count,stride,result,error);
        auto b=static_cast<Buffer*>(data);
        if(b->module!=h.module || b->type!=Type::Void || b->schema!=h.schemas[0] || !b->instance || b->count!=1 || b->write_locked || b->read_locks>0)
            return invoke_leaf(context,objects,count,stride,result,error);
        arguments[0]=(uint64_t)(uintptr_t)b->cells->data();
    }
    for(size_t n=0;n<N;++n) {
        const auto &value=*reinterpret_cast<const HSQOBJECT*>(static_cast<const char*>(objects)+(n+1)*stride);
        if(value._type!=h.scalar_types[n])return invoke_leaf(context,objects,count,stride,result,error);
        if(value._type==OT_BOOL)arguments[n+Instance]=value._unVal.nInteger?1:0;
        else memcpy(&arguments[n+Instance],&value._unVal,8);
    }
    Call call{arguments,0,1000000,0};
    Status status=execute(h.prepared,call);
    if(status!=Success) {
        // Execution may have effects. Format the error without re-entering.
        try {
            const auto &f=h.module->functions[h.index];
            h.error=h.module->filename+":"+std::to_string(call.error_line)+": "+h.module->functions.at(call.error_function).name+": "+status_name(status);
            *error=h.error.c_str();
        } catch(...) {*error="kernel: failed to allocate error diagnostic";}
        return SQ_ERROR;
    }
    result->_type=h.result_type;
    result->_unVal.raw=call.result;
    return SQ_OK;
}
SQObjectType object_type(Type type) {
    return type==Type::I64?OT_INTEGER:type==Type::F64?OT_FLOAT:type==Type::Bool?OT_BOOL:OT_NULL;
}
SQInteger invoke(HSQUIRRELVM v) {
    try {
        auto h=userdata<Holder>(v,-1,&holder_tag);
        SQInteger count=sq_gettop(v)-1;
        const auto &f=h->module->functions[h->index];
        if(count!=(SQInteger)f.parameters.size()+(f.owner.empty()?1:0))
            throw std::runtime_error("kernel: wrong argument count for " + h->module->functions[h->index].name);
        HSQOBJECT objects[MaxParameters+1],result;
        for(SQInteger i=0;i<count;++i)sq_getstackobj(v,i+1,&objects[i]);
        run(*h,objects,count,sizeof(HSQOBJECT),result);
        if(result._type==OT_NULL)return 0;
        sq_pushobject(v,result);return 1;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
struct AsyncBorrowed {
    HSQOBJECT obj;
    Buffer *buffer;
    std::shared_ptr<std::vector<uint64_t>> cells;
    bool writable;
};
struct AsyncKernelJob {
    HSQUIRRELVM vm;
    HSQOBJECT task_obj;
    std::shared_ptr<Module> module;
    size_t index;
    PreparedCall prepared;
    uint64_t arguments[MaxParameters*2];
    std::vector<AsyncBorrowed> borrowed;
    ByteCopies byte_copies;
    GCancellable *cancellable;
    gulong cancel_handler_id;
    volatile uint64_t cancel_flag;
    Status status;
    uint64_t result;
    uint32_t error_line;
    uint32_t error_function;
};
void async_kernel_on_cancel(GCancellable *, gpointer data) {
    auto *job=static_cast<AsyncKernelJob*>(data);
    __atomic_store_n(&job->cancel_flag, (uint64_t)1, __ATOMIC_RELEASE);
}
gboolean async_kernel_complete(gpointer data) {
    auto *job=static_cast<AsyncKernelJob*>(data);
    if(job->cancel_handler_id && job->cancellable) {
        g_cancellable_disconnect(job->cancellable, job->cancel_handler_id);
        job->cancel_handler_id=0;
    }
    if(job->vm && !sqgi_signal_vm_is_closing(job->vm)) {
        HSQUIRRELVM v=job->vm;
        for(auto &b:job->borrowed) {
            if(b.writable) b.buffer->write_locked=false;
            else if(b.buffer->read_locks>0) b.buffer->read_locks--;
            sq_release(v, &b.obj);
        }
        SQInteger top=sq_gettop(v);
        sq_pushobject(v, job->task_obj);
        sq_pushstring(v, "__cancellable_ptr", -1);
        sq_pushuserpointer(v, nullptr);
        sq_rawset(v, -3);
        const Function &f=job->module->functions[job->index];
        if(job->status==Success) {
            if(f.result==Type::Void) sq_pushnull(v);
            else push_scalar(v, f.result, job->result);
            sqgi_task_settle_external(v, -2, -1, SQFalse);
        } else if(job->status==CancelledError) {
            sq_newtable(v);
            sq_pushstring(v, "__cancelled", -1); sq_pushbool(v, SQTrue); sq_rawset(v, -3);
            sq_pushstring(v, "reason", -1); sq_pushstring(v, "cancelled", -1); sq_rawset(v, -3);
            sqgi_task_settle_external(v, -2, -1, SQTrue);
        } else {
            std::string msg=job->module->filename+":"+std::to_string(job->error_line)+": "+
                job->module->functions.at(job->error_function).name+": "+status_name(job->status);
            sq_pushstring(v, msg.c_str(), (SQInteger)msg.size());
            sqgi_task_settle_external(v, -2, -1, SQTrue);
        }
        sq_settop(v, top);
        sq_release(v, &job->task_obj);
    }
    if(job->cancellable) g_object_unref(job->cancellable);
    delete job;
    return G_SOURCE_REMOVE;
}
void async_kernel_worker(gpointer data, gpointer) {
    auto *job=static_cast<AsyncKernelJob*>(data);
    Call call{job->arguments, 0, std::numeric_limits<uint64_t>::max(), 0, 0, &job->cancel_flag};
    job->status=execute(job->prepared, call);
    job->result=call.result;
    job->error_line=call.error_line;
    job->error_function=call.error_function;
    g_idle_add_full(G_PRIORITY_DEFAULT, async_kernel_complete, job, nullptr);
}
GThreadPool *async_kernel_pool() {
    static GThreadPool *pool=nullptr;
    static std::atomic<bool> inited{false};
    if(!inited.load(std::memory_order_acquire)) {
        static GMutex mu;
        g_mutex_lock(&mu);
        if(!pool) {
            gint threads=(gint)g_get_num_processors();
            if(threads<1) threads=1;
            pool=g_thread_pool_new(async_kernel_worker, nullptr, threads, FALSE, nullptr);
        }
        inited.store(true, std::memory_order_release);
        g_mutex_unlock(&mu);
    }
    return pool;
}
SQInteger invoke_async(HSQUIRRELVM v) {
    try {
        auto h=userdata<Holder>(v,-1,&holder_tag);
        SQInteger count=sq_gettop(v)-1;
        const Function &f=h->module->functions[h->index];
        if(count!=(SQInteger)f.parameters.size()+(f.owner.empty()?1:0))
            throw std::runtime_error("kernel: wrong argument count for " + f.name);
        HSQUIRRELVM root_v=sqgi_root_vm(v);
        auto *job=new AsyncKernelJob{};
        job->vm=root_v;
        job->module=h->module;
        job->index=h->index;
        job->prepared=h->prepared;
        job->cancel_flag=0;
        job->status=Success;
        try {
            for(size_t n=0;n<f.parameters.size();++n) {
                const Parameter &p=f.parameters[n];
                HSQOBJECT value;
                sq_getstackobj(v, (SQInteger)(n+(f.owner.empty()?2:1)), &value);
                if(!p.borrowed()) { job->arguments[n]=scalar_value(value,p.type); continue; }
                if(p.type==Type::ByteBuffer) {
                    // Keep data pointers stable even for short inline strings.
                    if(job->byte_copies.empty()) job->byte_copies.reserve(f.parameters.size());
                    job->arguments[n]=byte_buffer(value,p,job->arguments,&job->byte_copies);
                    continue;
                }
                void *data=nullptr,*tag=nullptr;
                if(SQ_FAILED(sq_getobjuserdata(&value,&data,&tag)) || tag!=&buffer_tag)
                    throw std::runtime_error("kernel: invalid typed handle");
                auto b=static_cast<Buffer*>(data);
                if(b->module!=h->module || b->type!=p.type || b->schema!=h->schemas[n] || b->instance!=p.instance || (!p.dynamic && b->count!=p.extent))
                    throw std::runtime_error("kernel: array schema/extent mismatch for " + p.name);
                if(b->write_locked || (p.writable && b->read_locks>0))
                    throw std::runtime_error("kernel: buffer is locked by an active async call");
                for(const auto &prev:job->borrowed)
                    if(prev.buffer==b && (prev.writable || p.writable))
                        throw std::runtime_error("kernel: overlapping mutable arguments");
                job->borrowed.push_back({value, b, b->cells, p.writable});
                job->arguments[n]=(uint64_t)(uintptr_t)b->cells->data();
                if(p.dynamic) job->arguments[p.length_slot]=b->count;
            }
        } catch(...) {
            delete job;
            throw;
        }
        // Acquire borrow locks and addref buffer handles now that all validation succeeded.
        for(auto &b:job->borrowed) {
            if(b.writable) b.buffer->write_locked=true;
            else b.buffer->read_locks++;
            sq_addref(root_v, &b.obj);
        }
        sqgi_task_push_new(v);
        sq_getstackobj(v, -1, &job->task_obj);
        sq_addref(root_v, &job->task_obj);
        job->cancellable=g_cancellable_new();
        job->cancel_handler_id=g_cancellable_connect(job->cancellable, G_CALLBACK(async_kernel_on_cancel), job, nullptr);
        sq_pushstring(v, "__cancellable_ptr", -1);
        sq_pushuserpointer(v, job->cancellable);
        sq_rawset(v, -3);
        GError *gerr=nullptr;
        if(!g_thread_pool_push(async_kernel_pool(), job, &gerr)) {
            std::string emsg=gerr ? gerr->message : "failed to schedule async kernel";
            if(gerr) g_error_free(gerr);
            for(auto &b:job->borrowed) {
                if(b.writable) b.buffer->write_locked=false;
                else if(b.buffer->read_locks>0) b.buffer->read_locks--;
                sq_release(root_v, &b.obj);
            }
            g_cancellable_disconnect(job->cancellable, job->cancel_handler_id);
            g_object_unref(job->cancellable);
            sq_release(root_v, &job->task_obj);
            sq_poptop(v);
            delete job;
            throw std::runtime_error("kernel: " + emsg);
        }
        return 1;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
void closure(HSQUIRRELVM v,const char *name,SQFUNCTION function,const std::shared_ptr<Module> &module,size_t index) {
    sq_pushstring(v,name,-1);
    // Resolve record identity once, after compilation has finished growing the
    // module's record vector. Each holder and buffer retains that module.
    Holder value(module,index);
    if(function==invoke || function==invoke_async) for(const auto &parameter:module->functions[index].parameters) {
        const Record *schema=nullptr;
        if(!parameter.record.empty())for(const auto &record:module->records)
            if(record.name==parameter.record) { schema=&record; break; }
        value.schemas.push_back(schema);
    }
    SQLEAFFUNCTION leaf=invoke_leaf;
    if(function==invoke || function==invoke_async) {
        value.prepared=prepare(*module,index);
    }
    if(function==invoke) {
        const auto &f=module->functions[index];
        const bool instance=!f.owner.empty();
        const size_t offset=instance?1:0;
        bool scalars=f.parameters.size()>=offset && f.parameters.size()-offset<=4;
        if(instance && (f.parameters.empty() || !f.parameters[0].instance))scalars=false;
        for(size_t n=offset;n<f.parameters.size();++n)if(f.parameters[n].borrowed())scalars=false;
        if(scalars) {
            for(size_t n=offset;n<f.parameters.size();++n)value.scalar_types[n-offset]=object_type(f.parameters[n].type);
            value.result_type=object_type(f.result);
            const SQLEAFFUNCTION exports[]={invoke_scalars<0>,invoke_scalars<1>,invoke_scalars<2>,invoke_scalars<3>,invoke_scalars<4>,
        invoke_scalars<0,true>,invoke_scalars<1,true>,invoke_scalars<2,true>,invoke_scalars<3,true>,invoke_scalars<4,true>};
            const SQLEAFFUNCTION methods[]={invoke_scalars<0,true>,invoke_scalars<1,true>,invoke_scalars<2,true>,invoke_scalars<3,true>,invoke_scalars<4,true>};
            leaf=(instance?methods:exports)[f.parameters.size()-offset];
        }
    }
    void *p=sq_newuserdata(v,sizeof(Holder)); new(p) Holder(std::move(value));
    sq_settypetag(v,-1,&holder_tag); sq_setreleasehook(v,-1,release_holder);
    sq_newclosure(v,function,1);
    if(function==invoke)sq_setnativeleaf(v,-1,leaf,p);
    sq_setnativeclosurename(v,-1,name); sq_newslot(v,-3,SQFalse);
}
void push_module(HSQUIRRELVM v,const std::shared_ptr<Module> &module) {
    sq_newtable(v); closure(v,"array",array_new,module,0);
    for(size_t n=0;n<module->records.size();++n) if(module->records[n].is_class)
        closure(v,module->records[n].name.c_str(),instance_new,module,n);
    for(size_t n=0;n<module->functions.size();++n) if(module->functions[n].exported) {
        const auto &f=module->functions[n];
        closure(v,f.name.c_str(),f.is_async?invoke_async:invoke,module,n);
    }
}
bool read_kernel_file(const std::string &path, std::string &out, std::string &err) {
    std::unique_ptr<FILE,CloseFile> file(g_fopen(path.c_str(),"rb"));
    if(!file) { err="kernel: cannot open " + path; return false; }
    out.clear(); char block[4096]; size_t count;
    while((count=fread(block,1,sizeof(block),file.get()))!=0) {
        out.append(block,count);
        if(out.size()>1024*1024) { err="kernel source exceeds 1 MiB"; return false; }
    }
    if(ferror(file.get())) { err="kernel: source read failed"; return false; }
    return true;
}
std::string canonical_path(const std::string &path) {
    std::unique_ptr<gchar,decltype(&g_free)> canon(g_canonicalize_filename(path.c_str(),nullptr),g_free);
    return canon ? std::string(canon.get()) : path;
}
bool resolve_kernel_import(const std::string &importer, const std::string &imp_path,
                           std::string &resolved_out, std::string &source_out, std::string &err_out) {
    if(imp_path.empty() || imp_path.find('\0')!=std::string::npos) {
        err_out="kernel: invalid import path"; return false;
    }
    std::string candidate;
    if(g_path_is_absolute(imp_path.c_str())) {
        candidate=imp_path;
    } else {
        std::unique_ptr<gchar,decltype(&g_free)> dir(g_path_get_dirname(importer.c_str()),g_free);
        std::unique_ptr<gchar,decltype(&g_free)> joined(g_build_filename(dir.get(),imp_path.c_str(),nullptr),g_free);
        candidate=joined.get();
    }
    if(g_file_test(candidate.c_str(),G_FILE_TEST_IS_REGULAR)) {
        resolved_out=canonical_path(candidate);
        return read_kernel_file(resolved_out,source_out,err_out);
    }
    if(!g_path_is_absolute(imp_path.c_str())) {
        const char *app_share=g_getenv("SQGI_APP_SHARE");
        if(app_share && *app_share) {
            std::unique_ptr<gchar,decltype(&g_free)> packaged(g_build_filename(app_share,imp_path.c_str(),nullptr),g_free);
            if(g_file_test(packaged.get(),G_FILE_TEST_IS_REGULAR)) {
                resolved_out=canonical_path(packaged.get());
                return read_kernel_file(resolved_out,source_out,err_out);
            }
        }
    }
    err_out="kernel: cannot open import " + imp_path + " (resolved: " + candidate + ")";
    return false;
}
SQInteger compile_source(HSQUIRRELVM v) {
    try {
        if(sq_gettop(v)<2 || sq_gettop(v)>3) throw std::runtime_error("kernel.compile expects source and optional filename");
        std::string source=string_arg(v,2),filename=sq_gettop(v)==3?string_arg(v,3):"<kernel>";
        ImportResolver res = (sq_gettop(v)==3 && filename!="<kernel>") ? ImportResolver(resolve_kernel_import) : nullptr;
        push_module(v,compile(source,filename,res)); return 1;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
SQInteger load_source(HSQUIRRELVM v) {
    try {
        if(sq_gettop(v)!=2) throw std::runtime_error("kernel.load expects filename");
        std::string filename=string_arg(v,2);
        if(filename.find('\0')!=std::string::npos) throw std::runtime_error("kernel: invalid filename");
        if(!g_file_test(filename.c_str(),G_FILE_TEST_IS_REGULAR) && !g_path_is_absolute(filename.c_str())) {
            const char *app_share=g_getenv("SQGI_APP_SHARE");
            if(app_share && *app_share) {
                std::unique_ptr<gchar,decltype(&g_free)> packaged(
                    g_build_filename(app_share,filename.c_str(),nullptr),g_free);
                if(g_file_test(packaged.get(),G_FILE_TEST_IS_REGULAR)) filename=packaged.get();
            }
        }
        std::string source,err;
        if(!read_kernel_file(filename,source,err)) throw std::runtime_error(err);
        std::string canon=canonical_path(filename);
        push_module(v,compile(source,canon,resolve_kernel_import)); return 1;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
}
#ifdef SQGI_ENABLE_LLVM_SQUIRREL
bool sqgi_kernel_describe_leaf(SQLEAFFUNCTION leaf,void *context,SQKernelInline &out) {
    const SQLEAFFUNCTION entries[]={invoke_scalars<0>,invoke_scalars<1>,invoke_scalars<2>,invoke_scalars<3>,invoke_scalars<4>,
        invoke_scalars<0,true>,invoke_scalars<1,true>,invoke_scalars<2,true>,invoke_scalars<3,true>,invoke_scalars<4,true>};
    bool known=false;for(auto entry:entries)if(leaf==entry)known=true;
    if(!known || !context)return false;
    auto &h=*static_cast<Holder*>(context);
    out.module=h.module;out.function=h.index;out.identity=h.identity;
    out.leaf=leaf;out.context=context;out.prepared=h.prepared;return true;
}
bool sqgi_kernel_inline_receiver(const SQKernelInline &k,const HSQOBJECT &value,uint64_t *&cells) {
    const auto &f=k.module->functions[k.function];
    if(f.owner.empty() || f.parameters.empty() || !f.parameters[0].instance)return false;
    void *data=nullptr,*tag=nullptr;
    if(SQ_FAILED(sq_getobjuserdata(&value,&data,&tag)) || tag!=&buffer_tag)return false;
    const auto &b=*static_cast<Buffer*>(data);
    const Record *schema=nullptr;
    for(const auto &r:k.module->records)if(r.name==f.owner)schema=&r;
    if(b.module!=k.module || b.type!=Type::Void || b.schema!=schema || !b.instance || b.count!=1 || b.write_locked || b.read_locks>0)return false;
    cells=static_cast<Buffer*>(data)->cells->data();return true;
}
extern "C" void sqgi_llvm_register(HSQUIRRELVM v);
#endif
extern "C" SQRESULT sqgi_kernel_load_file(HSQUIRRELVM v, const char *filename) {
    try {
        if(!filename) throw std::runtime_error("kernel: invalid filename");
        std::string path(filename);
        if(path.find('\0')!=std::string::npos) throw std::runtime_error("kernel: invalid filename");
        std::string source,err;
        if(!read_kernel_file(path,source,err)) throw std::runtime_error(err);
        std::string canon=canonical_path(path);
        push_module(v,compile(source,canon,resolve_kernel_import));
        return SQ_OK;
    } catch(const std::exception &e) { return sq_throwerror(v,e.what()); }
}
extern "C" void sqgi_kernel_register(HSQUIRRELVM v) {
#ifdef SQGI_ENABLE_LLVM_SQUIRREL
    sqgi_llvm_register(v);
#endif
    sq_pushroottable(v); sq_pushstring(v,"sqgi",-1);
    if(SQ_FAILED(sq_rawget(v,-2))) { sq_poptop(v); return; }
    sq_pushstring(v,"kernel",-1); sq_newtable(v);
    method(v,"compile",compile_source); method(v,"load",load_source);
    sq_pushstring(v,"available",-1); sq_pushbool(v,sqkernel::supported()?SQTrue:SQFalse); sq_newslot(v,-3,SQFalse);
    sq_pushstring(v,"backend",-1); sq_pushstring(v,sqkernel::backend_name(),-1); sq_newslot(v,-3,SQFalse);
    sq_newslot(v,-3,SQFalse); sq_pop(v,2);
}

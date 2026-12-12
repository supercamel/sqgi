// Only private, typed arena offsets occur here. Never trace SQObjects or VM
// memory. At the outer loop header all inner calls have returned. Any aliases
// of an instance are in live frame slots, instance fields or array elements.
struct ArenaSurvivors {
    std::vector<SQInteger> roots;
    std::vector<std::vector<unsigned>> fields;
    bool object_arrays = false;

    static SQInteger compact(ArenaExecution *exec, SQInteger *frame, const ArenaSurvivors *layout) {
        auto &a = exec->storage;
        // Bound work even for a growing graph. A large live set simply keeps
        // the usual allocation policy for the remainder of this invocation.
        exec->next_compaction = INT64_MAX;
        if(a.obj_len > 512 || a.arr_len > 32) return 1;
        const SQInteger stride = a.obj_stride, bytes = stride * sizeof(SQInteger);
        SQInteger copied[1024], count = 1;
        uint16_t forwarded[512] = {};
        auto retain = [&](SQInteger handle) {
            if(!handle) return true;
            const auto id = handle / bytes;
            if(id <= 0 || id >= a.obj_len || handle != id * bytes) return false;
            if(forwarded[id]) return true;
            if((count+1)*stride > 1024) return false;
            forwarded[id] = (uint16_t)(count * bytes);
            std::memcpy(copied + count*stride, a.obj_mem + id*stride, bytes);
            ++count;
            return true;
        };
        for(auto r : layout->roots) if(!retain(frame[-r])) return 1;
        if(layout->object_arrays) {
            SQInteger budget = 256;
            for(SQInteger i = 1; i < a.arr_len; ++i) {
                auto &arr = a.arrs[i];
                if(arr.len > budget) return 1;
                budget -= arr.len;
                for(SQInteger j = 0; j < arr.len; ++j) if(!retain(arr.data[j])) return 1;
            }
        }
        // Forwarding precedes traversal, so cycles and multiple references
        // retain one identity. The original graph is untouched until commit.
        for(SQInteger i = 1; i < count; ++i) {
            auto *obj = copied + i*stride;
            if((size_t)obj[0] >= layout->fields.size()) return 1;
            for(auto field : layout->fields[obj[0]]) {
                if(!retain(obj[field])) return 1;
                obj[field] = forwarded[obj[field] / bytes];
            }
        }
        if(count*2 > a.obj_len) return 1;
        for(auto r : layout->roots) frame[-r] = forwarded[frame[-r] / bytes];
        if(layout->object_arrays) {
            for(SQInteger i = 1; i < a.arr_len; ++i) {
                auto &arr = a.arrs[i];
                for(SQInteger j = 0; j < arr.len; ++j)
                    arr.data[j] = forwarded[arr.data[j] / bytes];
            }
        }
        std::memcpy(a.obj_mem + stride, copied + stride, (count-1)*bytes);
        a.obj_len = count;
        exec->next_compaction = std::max<SQInteger>(count*2, 256);
        return 1;
    }
};

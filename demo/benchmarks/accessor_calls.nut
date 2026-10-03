// Synthetic runtime benchmark; no application source or model data.
// Run with SQGI_JIT=0/1 to compare interpreted and compiled calls.
local GLib=import("GLib")
local iterations=vargv.len()?vargv[0].tointeger():500000
if(iterations<1)throw "iteration count must be positive"
function third(record) { return record.entries[2] }
class IndexedRecord {
    entries=null
    constructor() { entries=[1,2,3] }
    function _get(key) { return entries[2] }
}
function fields(n) {
    local record=IndexedRecord(),sum=0
    for(local i=0;i<n;i++)sum+=third(record)
    return sum
}
function metamethods(n) {
    local record=IndexedRecord(),sum=0
    for(local i=0;i<n;i++)sum+=record[17]
    return sum
}
function numeric_types(n) {
    local sum=0
    for(local i=0;i<n;i++) {
        if(typeof i=="integer")sum++
        if(typeof (i*0.25)=="float")sum++
    }
    return sum
}
foreach(work in [["field_accessor",fields,3],["metamethod",metamethods,3],
                ["numeric_typeof",numeric_types,2]]) {
    work[1](10000)
    local samples=[]
    for(local r=0;r<5;r++) {
        local start=GLib.get_monotonic_time()
        local result=work[1](iterations)
        samples.append((GLib.get_monotonic_time()-start)/1000000.0)
        if(result!=iterations*work[2])throw "benchmark result mismatch"
    }
    samples.sort()
    print(sqgi.json.stringify({name=work[0],iterations=iterations,seconds=samples[2]})+"\n")
}

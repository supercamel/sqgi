// Warm ordinary tables before changing the receiver's behavior.
function writeTable(t,k,v) { t[k] <- v; return v }
function removeTable(t,k) { local x = delete t[k]; return x }
function contains(t,k) { return k in t }
local t = {}
for(local i=0;i<64;i++) {
    writeTable(t,"member",i)
    if(!contains(t,"member") || removeTable(t,"member")!=i) throw "plain members"
}
local made = 0, removed = 0
t.own <- 2
t.setdelegate({
    inherited=42,
    _newslot = function(k,v) { ++made; this.rawset(k,v+1) },
    _delslot = function(k) { ++removed; return 8 }
})
if(contains(t,"inherited") || !contains(t,"own")) throw "raw membership"
writeTable(t,"own",4)
if(t.own!=4 || made!=0) throw "overwrite"
writeTable(t,"fresh",6)
if(t.fresh!=7 || made!=1) throw "newslot delegate bypassed"
if(removeTable(t,"fresh")!=8 || removed!=1 || t.fresh!=7) throw "delslot delegate bypassed"

// Throwing handlers must run exactly once, including on a compiled call.
t.setdelegate({
    _newslot = function(k,v) { ++made; throw "deny write" },
    _delslot = function(k) { ++removed; throw "deny delete" }
})
local err = null
try { writeTable(t,"absent",3) } catch(e) { err=e }
if(err!="deny write" || made!=2 || contains(t,"absent")) throw "newslot exception"
err = null
try { removeTable(t,"own") } catch(e) { err=e }
if(err!="deny delete" || removed!=2 || t.own!=4) throw "delslot exception"
t.setdelegate(null)
if(removeTable(t,"own")!=4 || contains(t,"own")) throw "delegate removed"

function weakOnly() {
    local owner = {}
    return owner.weakref()
}
local values = {host=null, flag=false, gone=weakOnly()}
if(!contains(values,"xhost".slice(1)) || !contains(values,"flag") ||
    !contains(values,"gone") || values.gone!=null || contains(values,"len") ||
    contains(values,null)) throw "membership checks keys, not values"
values[0] <- 3
if(contains(values,false) || !contains(values,0)) throw "key type"

// Fill main buckets out of order and displace colliding keys across
// several rehashes. Each new-slot expression must still yield its value.
local indexed = {}
for (local pass = 0; pass < 4; ++pass) {
    for (local i = 0; i < 96; ++i) {
        local k = ((i * 37) % 96) * 64
        local v = i + 100 * pass
        if ((indexed[k] <- v) != v) throw "new-slot expression value"
    }
    if (indexed.len() != 96) throw "collision count"
    for (local i = 0; i < 96; ++i) {
        local k = ((i * 37) % 96) * 64
        if (indexed[k] != i + 100 * pass) throw "collision contents"
        if ((i + pass) % 3 == 0) delete indexed[k]
    }
    if (indexed.len() != 64) throw "collision removal"
}
err = null
try { writeTable(indexed, null, 7) } catch(e) { err = e }
if (!err || indexed.len() != 64) throw "new slot with a null key"

local plain = {}
err = null
try { plain[null] = 3 } catch(e) { err=e }
if(err==null || plain.len()!=0 || contains(plain,null)) throw "null is not a slot"
local handled = 0
plain.setdelegate({_set = function(k,v) { if(k==null) handled+=v }})
plain[null] = 7
if(handled!=7 || plain.len()!=0) throw "null assignment fallback"

class Holder { item = null }
if(!contains(Holder(),"item") || !contains([null],0) || contains([],0) ||
    !contains("ab",1) || contains("ab",2)) throw "non-table membership"

// A jump following a lookup can use the result immediately or test an
// unrelated register. Keep the boolean available for later code.
function checkBranches(t,k,other) {
    local hit = k in t
    if(other) {
        if(k in t) return [hit,1]
        return [hit,2]
    }
    return [hit,3]
}
foreach(k in ["host","absent"]) foreach(other in [true,false]) {
    local out = checkBranches(values,k,other)
    local present = k=="host"
    if(out[0]!=present || out[1]!=(other ? (present ? 1 : 2) : 3)) throw "membership branch"
}
local seq = { [0]=0, [1]=null, [2]=true }
local cursor = 0
while(cursor in seq) ++cursor
if(cursor!=3) throw "membership loop"

print("table membership tests passed\n")

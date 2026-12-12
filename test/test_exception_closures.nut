function check(ok,message){if(!ok)throw message}
function exercise(){
 local keep=5,outer=@()keep,first=null,second=null,caught=null
 try {
  local value=42,other={text="saved"}
  first=function(delta=0){value+=delta;return value}
  second=@()other.text
  throw "expected"
 }catch(problem){
  caught=problem
  local reused={unrelated=true}
  check(first()==42,"Try closure lost its captured integer inside catch")
  keep=7
 }
 check(caught=="expected","Catch did not receive the original error")
 check(second()=="saved","Try closure lost its captured object")
 check(first(1)==43,"Captured local no longer mutable after catch")
 keep=9;check(outer()==9,"Outer live scope was incorrectly closed")
 local escaped=null,catchClosure=null
 try {
  local middle=13
  escaped=@()middle
  try {
   local inner=29
   local readInner=@()inner
   throw readInner
  }catch(error){
   check(error()==29,"Inner try capture changed on first catch")
   catchClosure=error
   middle=17
   throw "again"
  }
 }catch(error){check(error=="again","Rethrow changed value")}
 check(escaped()==17 && catchClosure()==29,"Nested unwinding corrupted captures")
 return first
}
for(local i=0;i<2000;i++){local fn=exercise();check(fn()==43,"Capture lost after its defining frame returned")}

// Binding checks happen when a closure is created, even if its body never
// refers to this. Inlining a factory must preserve that exception.
function bind_direct(env) {
    local cb=function[env](x) { return x+3 }
    return cb(1)
}
function bind_factory(env) {
    return function[env](x) { return x+env }
}
function bind_nested(env) {
    local cb=bind_factory(env)
    return cb(1)
}
function bind_chain(n) {
    local make=function(b) { return function[b](x) { return x+b } }
    local stages=[make(1),make(3)]
    foreach(f in stages) n=f(n)
    return n
}
function bind_sum(n) {
    local a=[1,2,3]
    local add=function[n](prev,x) { return prev+x }
    return a.reduce(add,0)
}
function bound_read(env) {
    local cb=function[env]() { return this.value }
    return cb()
}
for(local i=0;i<8;i++) {
    foreach(fn in [bind_direct,bind_nested,bind_chain,bind_sum]) {
        local caught=false
        try { fn(i) } catch(e) {
            caught=typeof e=="string" && e.find("cannot bind")!=null
        }
        check(caught,"Invalid closure environment was accepted")
    }
    check(bind_direct({})==4 && bound_read({value=i})==i,"Valid bound environment lost")
}
print("PASS escaped closures across catch, nested rethrow, mutable outer scope and frame return\n")

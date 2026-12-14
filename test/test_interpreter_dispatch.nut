// Exercise dispatch across scope cleanup, frame changes and exceptional exits.
function check(value, message) { if(!value) throw message; }
function ephemeral(refs) {
    local owner={value=17};
    refs.append(owner.weakref());
    return function() { local keep=owner; return 17; };
}
function tail(f) { return f(); }
function invoke(refs) { local result=ephemeral(refs)(); return result; }
function invoke_tail(refs) { return tail(ephemeral(refs)); }
for(local i=0;i<20;i++) {
    local refs=[];
    local value=invoke(refs);
    local scratch={value=0}.value; // clear unrelated VM scratch ownership
    // CALL owns a temporary closure in C++. Dispatch must run its destructor;
    // after clearing VM scratch, its captured owner must have died.
    check(value==17 && refs[0]==null, "call temporary releases captured owner");
    refs=[];
    value=invoke_tail(refs);
    scratch={value=0}.value;
    check(value==17, "tail call result");
}
escaped <- null;
function throwing(refs) {
    local owner={value=42};
    refs.append(owner.weakref());
    escaped=function() { return owner.value; };
    throw "expected";
}
local refs=[], caught=false;
try { throwing(refs); } catch(e) { caught=(e=="expected"); }
check(caught && escaped()==42, "exception closes captured outer");
escaped=null;
local closures=[];
for(local i=0;i<8;i++) {
    local captured=i;
    closures.append(function() { return captured; });
}
foreach(i,f in closures) check(f()==i, "closed outer survives loop scope");
function squares(n) { for(local i=0;i<n;i++) yield i*i; }
local total=0;
foreach(value in squares(8)) total+=value;
check(total==140, "generator resume and return");
local worker=newthread(function() { local value=suspend(5); return value+7; });
check(worker.call()==5 && worker.wakeup(3)==10, "coroutine suspend and resume");
local hooks=0;
setdebughook(function(kind,source,line,name) { hooks++; });
check(tail(function() { return 19; })==19, "debugged calls");
setdebughook(null);
check(hooks>0, "debug hook still executes");

// Dynamic GET must retain a borrowed value before overwriting its receiver,
// unwrap weak slots, and preserve all general lookup fallback behavior.
function dynamic_read(owner,key) { return owner[key]; }
function overwrite_receiver(owner,key) { owner=owner[key]; return owner; }
class DynamicFields { value=23; function method(){return 29;} }
for(local pass=0;pass<40;pass++) {
    local table={value=[31]}, instance=DynamicFields();
    check(overwrite_receiver(table,"value")[0]==31,"read aliases receiver");
    check(dynamic_read(instance,"value")==23,"dynamic instance field");
    check(dynamic_read(instance,"method").call(instance)==29,"dynamic method fallback");
    table.setdelegate({inherited=37});
    check(dynamic_read(table,"inherited")==37,"dynamic delegate fallback");
    table.setdelegate({_get=function(key){if(key=="virtual")return 41;throw "missing";}});
    check(dynamic_read(table,"virtual")==41,"dynamic metamethod fallback");
    local missing=false;
    try {dynamic_read(table,"absent");} catch(e) {missing=true;}
    check(missing,"dynamic missing key raises");
    // The caller's spare argument slots can retain a previous result.
    // Let the producing thread and all of its temporaries go out of scope
    // before testing the same weak slot after its target dies.
    local producer=newthread(function(owner) {
        local referent={alive=43};
        owner.weak <- referent.weakref();
        return dynamic_read(owner,"weak")==referent;
    });
    check(producer.call(table),"dynamic live weak slot");
    producer=null;
    collectgarbage();
    check(dynamic_read(table,"weak")==null,"dynamic dead weak slot");
    check(dynamic_read([47,53],1)==53,"integer array index");
    check(dynamic_read([47,53],1.0)==53,"float array index fallback");
    check(dynamic_read("abc",-1)==99,"negative string index fallback");
    for(local j=0;j<100;j++)table[j]<-j;
    check(dynamic_read(table,"value")[0]==31,"read after table rehash");
    delete table.value;
    table.value <- [59];
    check(dynamic_read(table,"value")[0]==59,"read after delete and reinsert");
}
print("dynamic object read tests passed\n");

// Integer formatting is shared by tostring, concatenation and in-place append.
// Compare against the independent printf implementation, including signed ends.
local integer_cases=[0,1,-1,9,-9,10,-10,99,-99,100,-100,2147483647,-2147483647-1];
if(_intsize_ == 8) {
    integer_cases.append("9223372036854775807".tointeger());
    integer_cases.append(-"9223372036854775807".tointeger()-1);
}
local magnitude=1, digits=(_intsize_ == 8 ? 19 : 10);
for(local digit=0;digit<digits;digit++) {
    integer_cases.append(magnitude-1); integer_cases.append(magnitude+1);
    integer_cases.append(-magnitude+1); integer_cases.append(-magnitude-1);
    if(digit+1<digits) magnitude*=10;
}
foreach(value in integer_cases) {
    local expected=format("%d",value);
    check(value.tostring()==expected,"integer decimal conversion");
    check("prefix:"+value=="prefix:"+expected,"integer concatenation");
    local text="prefix:"; local original=text; text+=value;
    check(text=="prefix:"+expected && original=="prefix:","integer append preserves aliases");
    check(value+":suffix"==expected+":suffix","integer left concatenation");
}
// A default method can be aliased or rebound independently of its call site.
function measure(receiver) { return receiver.measure() }
function expect_error(f, description) {
    try { f() } catch (e) { return }
    throw description
}
local owner = { a = 1, b = 2 }
local receiver = { measure = owner.len }
for (local i = 0; i < 100; ++i)
    check(measure(receiver) == 1, "ordinary alias uses the caller")
receiver.measure = owner.len.bindenv(owner)
for (local i = 0; i < 100; ++i)
    check(measure(receiver) == 2, "bound len uses its owner after warmup")
local items = [10, 20, 30]
receiver.measure = items.len
expect_error(@() measure(receiver), "array len must reject a table")
receiver.measure = "hello".len
expect_error(@() measure(receiver), "string len must reject a table")
receiver.measure = items.len.bindenv(owner)
expect_error(@() measure(receiver), "binding cannot bypass the original caller mask")
receiver.measure = owner.len
check(measure(receiver) == 1, "original method still works")
// bindenv is weak and can substitute a different kind of object after the
// caller has passed the original method's argument mask.
local badAppend = items.append.bindenv(owner)
local badSlice = "abc".slice.bindenv(owner)
local badCase = "abc".toupper.bindenv(owner)
expect_error(@() badAppend.call(items, 4), "append must check its bound receiver")
expect_error(@() badSlice.call("abc", 1), "slice must check its bound receiver")
expect_error(@() badCase.call("abc"), "case conversion must check its bound receiver")
check(items.len() == 3, "failed append leaves caller untouched")

// Go through runtime values so folding cannot hide branch or stack errors.
function checkCondition(value, expected) {
    local entered = false, effects = 0
    if (value) entered = true
    check(entered == expected && (!value) == (!expected), "branch and logical negation")
    local a = value && (++effects)
    check(effects == (expected ? 1 : 0), "and evaluates the right side exactly when true")
    local b = value || (++effects)
    check(effects == 1, "or evaluates the right side exactly when false")
    check(expected ? a == 1 : b == 1, "short circuit result")
    local saved = expected ? b : a
    check(typeof saved == typeof value && saved == value, "short circuit preserves the operand")
}
foreach (v in [null, false, 0, 0.0, -0.0]) checkCondition(v, false)
foreach (v in [true, 1, -1, 0.5, -0.5, "", "0", [], {}]) checkCondition(v, true)

print("interpreter dispatch tests passed\n");

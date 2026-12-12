#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqstring.h"
#include "sqbytecode.h"
#include "sqjit_backend_x64_scalar.h"
#include "sqjit_context.h"
#include "sqjit_leaf.h"
#include "sqjit_local_array.h"
#include "sqjit_local_graph.h"
#include "sqjit_numeric_ops.h"
#include "sqjit_intrinsics.h"
#include "sqjit_backend.h"
#include <xmmintrin.h>
#include "sqjit_write_log.h"
#include <algorithm>

extern bool sq_nativeclosure_is_base_array(SQNativeClosure *);
#include "sqjit_backend_x64_reduce.inc"
#include "sqjit_backend_x64_affine.inc"

// Inlining copies arguments into private slots. Forward those copies within
// each basic block, then let ordinary liveness remove unused assignments.
// A slot can also be overwritten implicitly, e.g. by an indexed cell store.
static void forward_scalar_copies(std::vector<SQInstruction> &code, const SQBytecodeAnalysis &a,
    SQInteger slots)
{
    std::vector<SQInteger> source(slots, -1);
    for(size_t ip=0; ip<code.size(); ++ip) {
        if(a.leaders[ip]) std::fill(source.begin(), source.end(), -1);
        auto &i = code[ip];
        auto read = [&](SQInteger r) { return source[r] < 0 ? r : source[r]; };
        switch(i.op) {
        case SQJIT_OP_TOFLOAT: case _OP_MOVE: case _OP_NEG: case _OP_NOT: case _OP_BWNOT:
            i._arg1 = read(i._arg1); break;
        case SQJIT_OP_MATH: case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD:
        case _OP_CMP: case _OP_BITW: case _OP_EQ: case _OP_NE:
            if((i.op != _OP_EQ && i.op != _OP_NE) || !i._arg3) i._arg1 = read(i._arg1);
            i._arg2 = read(i._arg2); break;
        case _OP_JZ: i._arg0 = read(i._arg0); break;
        case _OP_JCMP: i._arg0 = read(i._arg0); i._arg2 = read(i._arg2); break;
        case _OP_RETURN: if(i._arg0 != 255) i._arg1 = read(i._arg1); break;
        default: break;
        }
        const auto &writes = a.facts[ip].writes;
        for(SQInteger r=1; r<slots; ++r)
            if(source[r]>=0 && (writes.test(r) || writes.test(source[r]))) source[r]=-1;
        if(i.op == _OP_MOVE && i._arg0 != i._arg1) source[i._arg0]=i._arg1;
    }
}

// Remove private default initializers and argument shuffles overwritten
// before use. Keep branch offsets stable and preserve every arithmetic
// operation, including possible guard failures and floating-point effects.
void sqjit_x64_simplify_object_copies(std::vector<SQInstruction> &code, SQInteger slots)
{
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(code.data(),code.size(),slots)) return;
    forward_scalar_copies(code,analysis,slots);
    for(int pass=0; pass<3; ++pass) {
        if(!analysis.Build(code.data(),code.size(),slots)) return;
        bool changed=false;
        for(size_t ip=0;ip<code.size();++ip) {
            auto &i=code[ip];
            if((i.op==_OP_MOVE || i.op==_OP_LOAD) && !analysis.live_in[ip+1].test(i._arg0)) {
                i=SQInstruction(_OP_LINE);
                changed=true;
            }
        }
        if(!changed) break;
    }
}

// Inlining leaves chains of moves and branches, especially where several
// virtual receivers were possible. Work only on a proven integer body.
// Retain every operation that can guard out, even when its result is dead.
static void simplify_integer_body(std::vector<SQInstruction> &code, SQInteger slots)
{
    const SQInteger count = code.size();
    SQBytecodeAnalysis a;
    // Larger bodies still need one reachability pass after branch folding.
    const int rounds = count <= 512 ? 8 : 1;
    for(int round = 0; round < rounds; ++round) {
        if(!a.Build(code.data(), count, slots)) return;
        forward_scalar_copies(code, a, slots);
        if(!a.Build(code.data(), count, slots)) return;
        std::vector<bool> reached(count);
        std::vector<SQInteger> pending(1,0);
        while(!pending.empty()) {
            SQInteger ip = pending.back();
            pending.pop_back();
            if(ip >= count || reached[ip]) continue;
            reached[ip] = true;
            const auto &f = a.facts[ip];
            if(f.target >= 0) pending.push_back(f.target);
            if(f.fallthrough) pending.push_back(ip+1);
        }
        bool changed = false;
        SQInteger next = count;
        for(SQInteger ip=count; ip-- > 0;) {
            auto &i = code[ip];
            if(i.op == _OP_LINE) continue;
            const auto &f = a.facts[ip];
            bool drop = !reached[ip] || (i.op == _OP_JMP && f.target > ip && f.target <= next);
            switch(i.op) {
            case _OP_MOVE:
                if(i._arg0 == i._arg1) drop = true;
                // fall through
            case _OP_DMOVE: case _OP_LOAD: case _OP_DLOAD: case _OP_LOADINT: case _OP_LOADBOOL:
            case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_BITW: case _OP_NEG: case _OP_BWNOT:
            case _OP_EQ: case _OP_NE: case _OP_CMP: case _OP_NOT:
                if((f.writes & a.live_in[ip+1]).none()) drop = true;
                break;
            }
            if(drop) {
                i = SQInstruction(_OP_LINE);
                changed = true;
            } else next = ip;
        }
        if(!changed) break;
    }
}

// The graph pass emits alternative receivers, including explicit failure
// blocks. Use the scalar proof to drop unreachable alternatives. A reachable
// integer division by zero must replay the original function in the VM.
static bool compact_scalar_body(SQFunctionProto *p, SQObjectPtr &lowered, bool recursive, bool callbacks)
{
    std::vector<SQJitSlotKind> arguments(p->_nparameters, SQ_JIT_SLOT_INT);
    SQJitLeafPlan plan;
    if(!plan.Build(p, arguments, true) || plan.mixed_returns) return false;
    if(recursive && plan.return_kind != SQ_JIT_SLOT_INT) return false;
    std::vector<SQInstruction> body(p->_instructions, p->_instructions+p->_ninstructions);
    for(auto &i : body)
        if(i.op == _OP_JMP && i._arg1 == 0) i = SQInstruction(_OP_LINE);
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(body.data(), p->_ninstructions, p->_stacksize)) return false;
    bool integers = !recursive;
    for(SQInteger ip=0; ip<p->_ninstructions && integers; ++ip) {
        if(!plan.instructions[ip].reachable) continue;
        // result describes only the last destination of a paired load.
        const auto &i = body[ip];
        if(plan.instructions[ip].result == SQ_JIT_SLOT_FLOAT ||
           (i.op == _OP_DLOAD && sq_type(p->_literals[i._arg1]) == OT_FLOAT)) integers = false;
    }
    if(integers) {
        // Use the original join facts before changing operands. Equality
        // tests on literal keys frequently resolve a virtual dispatch here.
        for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
            const auto &node = plan.instructions[ip];
            if(!node.reachable) continue;
            auto &i = body[ip];
            if(i.op == _OP_MOVE) {
                const auto &v = node.incoming[i._arg1];
                if(v.constant && v.kind == SQ_JIT_SLOT_INT && v.integer >= INT32_MIN && v.integer <= INT32_MAX)
                    i = SQInstruction(_OP_LOADINT, i._arg0, v.integer);
            } else if((i.op == _OP_EQ || i.op == _OP_NE) && !i._arg3 && ip+1<p->_ninstructions) {
                auto &branch = body[ip+1];
                const auto &lhs = node.incoming[i._arg2], &rhs = node.incoming[i._arg1];
                if(!lhs.constant || !rhs.constant || branch.op != _OP_JZ ||
                   branch._arg0 != i._arg0 || analysis.leaders[ip+1]) continue;
                const bool result = (lhs.integer == rhs.integer) == (i.op == _OP_EQ);
                i = SQInstruction(_OP_LOADBOOL, i._arg0, result);
                branch = result ? SQInstruction(_OP_LINE) : SQInstruction(_OP_JMP, 0, branch._arg1);
            }
        }
    }
    forward_scalar_copies(body, analysis, p->_stacksize);
    if(!analysis.Build(body.data(), p->_ninstructions, p->_stacksize)) return false;
    std::vector<SQInstruction> code;
    std::vector<SQInteger> offsets(p->_ninstructions);
    struct Branch { SQInteger ip, target; };
    std::vector<Branch> branches;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        offsets[ip] = code.size();
        const auto &node = plan.instructions[ip];
        if(!node.reachable) continue;
        SQInstruction i = body[ip];
        if(i.op > SQJIT_OP_MATH && !(recursive && i.op == SQJIT_OP_SELF_CALL) &&
            i.op != SQJIT_OP_CELL_GET && i.op != SQJIT_OP_CELL_SET && i.op != SQJIT_OP_CAUGHT) return false;
        if(i.op == SQJIT_OP_CAUGHT && node.incoming[i._arg0].kind != SQ_JIT_SLOT_INT) return false;
        if(recursive && node.result == SQ_JIT_SLOT_FLOAT) return false;
        const auto &facts = analysis.facts[ip];
        if(i.op == _OP_LINE || (i.op == _OP_MOVE && i._arg0 == i._arg1)) continue;
        if((i.op == _OP_MOVE || i.op == _OP_LOADINT || i.op == _OP_LOAD || i.op == _OP_LOADBOOL) &&
            !analysis.live_in[ip + 1].test(i._arg0)) continue;
        if(i.op == _OP_DIV && node.result == SQ_JIT_SLOT_INT &&
            node.incoming[i._arg1].constant && node.incoming[i._arg1].integer == 0)
            i = SQInstruction(_OP_THROW, i._arg1);
        if(facts.target >= 0) branches.push_back({(SQInteger)code.size(), facts.target});
        code.push_back(i);
    }
    for(const auto &branch : branches) {
        if(branch.target >= p->_ninstructions || offsets[branch.target] >= (SQInteger)code.size()) return false;
        code[branch.ip]._arg1 = offsets[branch.target] - branch.ip - 1;
    }
    if(code.empty() || code.size() > 2048) return false;
    for(int pass = 0; integers && pass < 2; ++pass) {
        simplify_integer_body(code, p->_stacksize);
        // Preserve original indices until both ends of every edge are known.
        SQInteger length = 0;
        for(size_t ip=0; ip<code.size(); ++ip) {
            offsets[ip] = length;
            if(code[ip].op != _OP_LINE) ++length;
        }
        for(size_t ip=0; ip<code.size(); ++ip) {
            auto i=code[ip];
            if(i.op == _OP_LINE) continue;
            SQInteger target;
            if(sq_bytecode_branch_target(i, ip, target)) {
                if(target < 0 || target >= (SQInteger)code.size() || offsets[target] >= length) return false;
                i._arg1 = offsets[target] - offsets[ip] - 1;
            }
            code[offsets[ip]]=i;
        }
        if(!length) return false;
        code.resize(length);
        if(pass || !callbacks || !fold_callback_loop(code, p->_stacksize)) break;
    }
    auto *result = SQFunctionProto::Create(p->_sharedstate, code.size(), p->_nliterals, p->_nparameters, 0, 0, 0, 0, 0);
    if(!result) return false;
    lowered = result;
    result->_stacksize = p->_stacksize;
    result->_bgenerator = false;
    result->_varparams = 0;
    result->_name = p->_name;
    result->_sourcename = p->_sourcename;
    std::copy(code.begin(), code.end(), result->_instructions);
    std::copy(p->_literals, p->_literals + p->_nliterals, result->_literals);
    return true;
}

bool SQJitX64ScalarPlan::Build(SQFunctionProto *p, SQObjectPtr *entry, SQClosure *closure,
    SQObjectPtr &lowered, SQInteger &allocations, SQInteger &calls)
{
    if(!closure || closure->_env || p->_noutervalues || p->_bgenerator || p->_varparams ||
        p->_ndefaultparams || p->_nparameters < 1 || p->_nparameters > p->_stacksize ||
        p->_ninstructions <= 0 || p->_ninstructions > 512) return false;
    for(SQInteger n = 1; n < p->_nparameters; ++n)
        if(sq_type(entry[n]) != OT_INTEGER) return false;
    bool local_array = false, has_store = false, has_trap = false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if(i.op >= SQJIT_OP_TOFLOAT) return false;
        if(i.op == _OP_CALL || i.op == _OP_TAILCALL) ++calls;
        if(i.op == _OP_NEWOBJ && i._arg3 == NOT_ARRAY) local_array = true;
        if(i.op == _OP_SET) has_store = true;
        if(i.op == _OP_PUSHTRAP) has_trap = true;
    }
    // Read-only literal arrays already have a fast loop path. Writes can
    // avoid the journal entirely when all elements are private scalars.
    if(!calls && !has_trap && !(local_array && has_store)) return false;
    SQJitScalarInlinePlan helpers;
    SQJitObjectInlinePlan objects;
    SQObjectPtr local_closures;
    SQJitLocalArrayPlan arrays;
    SQJitLocalGraphPlan graph;
    std::vector<SQInteger> writes;
    SQObjectPtr reduction;
    if(lower_array_reduce(p, entry, reduction, array_stages, writes)) {
        p = _funcproto(reduction);
    }
    else if(helpers.Build(p, entry, closure, true)) {
        if(helpers.param_closure.param >= 0 || (helpers.has_self_calls && !helpers.numeric_bindings.empty())) return false;
        numbers = std::move(helpers.numeric_bindings);
        p = helpers.Lowered();
        functions = std::move(helpers.bindings);
        writes = std::move(helpers.temporary_writes);
    }
    SQObjectPtr traps;
    if(has_trap) {
        if(!sqjit_lower_static_traps(p, writes, traps, catches) || !catches) return false;
        p = _funcproto(traps);
    }
    else if(sqjit_lower_local_closures(p, entry, closure, functions, writes, local_closures, true)) {
        p = _funcproto(local_closures);
        if(arrays.Build(p, writes)) {
            p = arrays.Lowered();
            writes = std::move(arrays.temporary_writes);
        }
    }
    else if(objects.Build(p, entry, closure, writes, !helpers.has_self_calls)) {
        p = objects.Lowered();
        classes = std::move(objects.bindings);
        array_constructor = objects.array_ctor_key;
        writes = std::move(objects.temporary_writes);
    }
    // Let the graph pass validate local updates with guarded len calls.
    // Read-only string indexing is cheaper through the arena's byte loads
    // than a branch for every possible string and character.
    else if(objects.retry || (calls && !helpers.Lowered() && !array_stages && !(local_array && has_store))) {
        retry = objects.retry;
        return false;
    }
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if(i.op == SQJIT_OP_INSTANCE || i.op == _OP_NEWOBJ) ++allocations;
    }
    if(graph.Build(p, writes, entry, !helpers.has_self_calls)) {
        p = graph.Lowered();
        writes = std::move(graph.temporary_writes);
        graph_flags = (graph.string_length ? 1 : 0) | (graph.array_length ? 2 : 0) | (graph.table_setdelegate ? 4 : 0);
    }
    if(array_stages && (!graph.Lowered() || !graph.array_length || graph.string_length ||
        !classes.empty() || !array_methods_match(p->_sharedstate, array_stages))) return false;
    // Only drop a deferred owner if a temporary write dominates every
    // successful exit. Array length shortcuts leave the temporary alone.
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if(i.op == _OP_JCMP || std::find(writes.begin(), writes.end(), ip) != writes.end()) {
            replaces_temporary = true;
            break;
        }
        SQInteger target;
        if(!sq_bytecode_fallthrough(i) || sq_bytecode_branch_target(i, ip, target)) break;
    }
    return compact_scalar_body(p, lowered, helpers.has_self_calls,
        helpers.Lowered() && sq_type(local_closures) == OT_FUNCPROTO);
}

bool sqjit_x64_numbers_match(const std::vector<SQJitNumericBinding> &numbers, SQObjectPtr *stack, SQClosure *closure)
{
    for(const auto &binding : numbers) {
        if(binding.kind > 0) {
            SQObjectPtr target;
            if(!_table(stack[0])->GetRaw(binding.key, target) || sq_type(target) != OT_NATIVECLOSURE ||
                _nativeclosure(target)->_env) return false;
            const auto *spec = sqjit_math_spec(_nativeclosure(target));
            if(!spec || spec->kind != binding.kind) return false;
        } else if(sqjit_number_delegate_guard(closure, &binding.key, binding.kind == SQ_JIT_TO_INTEGER ?
                sq_native_number_tointeger() : sq_native_number_tofloat()) != SQ_JIT_NATIVE_RETURNED)
            return false;
    }
    return true;
}

bool SQJitX64ScalarPlan::Guard(SQObjectPtr *entry, SQClosure *closure) const
{
    if(!closure || closure->_env || sq_type(entry[0]) != OT_TABLE || !closure->_root ||
        sq_type(closure->_root->_obj) != OT_TABLE || _table(closure->_root->_obj) != _table(entry[0])) return false;
    auto *p = closure->_function;
    for(SQInteger n = 1; n < p->_nparameters; ++n)
        if(sq_type(entry[n]) != OT_INTEGER) return false;
    // Calls and getters can replace the VM temporary. Let the interpreter
    // perform observable releases at their original bytecode.
    auto &ctx = sqjit_context(p->_sharedstate);
    SQVM *vm = ctx.active_vm;
    if(catches && !sqjit_can_defer_caught_error(p->_sharedstate)) return false;
    if(vm && ISREFCOUNTED(sq_type(vm->temp_reg)) &&
        (!replaces_temporary || ctx.active_logs || !SQJitWriteLog::CanReleaseInContext(ctx, vm->temp_reg))) return false;
    if(!numbers.empty() && ((_mm_getcsr() & 0xffc0) != 0x1f80 ||
        !sqjit_x64_numbers_match(numbers, entry, closure))) return false;
    if(!sqjit_class_bindings_match(classes, entry, closure)) return false;
    if(array_stages && !array_methods_match(p->_sharedstate, array_stages)) return false;
    if(graph_flags && !sqjit_graph_lengths_match(p->_sharedstate, graph_flags)) return false;
    if(sq_type(array_constructor) == OT_STRING) {
        SQObjectPtr value;
        if(!_table(entry[0])->GetRaw(array_constructor, value) || sq_type(value) != OT_NATIVECLOSURE ||
            _nativeclosure(value)->_env || !sq_nativeclosure_is_base_array(_nativeclosure(value))) return false;
    }
    for(const auto &binding : functions) {
        const SQObject &expected = _weakref(binding.target)->_obj;
        SQObjectPtr value;
        if(sq_type(expected) != OT_CLOSURE || _closure(expected)->_env || !_closure(expected)->_root ||
            sq_type(_closure(expected)->_root->_obj) != OT_TABLE || _table(_closure(expected)->_root->_obj) != _table(entry[0]) ||
            !_table(entry[0])->GetRaw(binding.key, value) || sq_type(value) != OT_CLOSURE ||
            _closure(value) != _closure(expected)) return false;
    }
    return true;
}

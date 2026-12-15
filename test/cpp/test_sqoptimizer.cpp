#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqbytecode.h"
#include "sqstring.h"
#include <stdio.h>
#include <string.h>
#include <vector>
#include <limits>
#include <sstream>
#ifdef SQ_ENABLE_JIT
#include "jit/sqjit_context.h"
#include "jit/sqjit_observe.h"
#include "jit/sqjit_platform.h"
#endif
#define CHECK(c, msg) do { if(!(c)) { fprintf(stderr, "FAIL: %s\n", msg); ++rc; } } while(0)

struct Buffer { std::vector<unsigned char> data; size_t offset = 0; };
static SQInteger write_buffer(SQUserPointer p, SQUserPointer data, SQInteger size)
{
    Buffer &b = *(Buffer *)p;
    unsigned char *bytes = (unsigned char *)data;
    b.data.insert(b.data.end(), bytes, bytes + size);
    return size;
}
static SQInteger read_buffer(SQUserPointer p, SQUserPointer data, SQInteger size)
{
    Buffer &b = *(Buffer *)p;
    if(size < 0 || (size_t)size > b.data.size() - b.offset) return -1;
    memcpy(data, b.data.data() + b.offset, size); b.offset += size;
    return size;
}
static bool execute(SQVM *v, const SQChar *source, bool roundtrip = false)
{
    SQInteger top = sq_gettop(v);
    bool ok = SQ_SUCCEEDED(sq_compilebuffer(v, source, scstrlen(source), _SC("optimizer"), SQTrue));
    if(ok && roundtrip) {
        Buffer buffer;
        ok = SQ_SUCCEEDED(sq_writeclosure(v, write_buffer, &buffer));
        sq_pop(v, 1);
        ok = ok && SQ_SUCCEEDED(sq_readclosure(v, read_buffer, &buffer));
    }
    if(ok) { sq_pushroottable(v); ok = SQ_SUCCEEDED(sq_call(v, 1, SQFalse, SQTrue)); }
    if(!ok) {
        sq_getlasterror(v); const SQChar *msg = NULL;
        if(SQ_SUCCEEDED(sq_getstring(v, -1, &msg))) scprintf(_SC("FAIL: %s\n"), msg);
    }
    sq_settop(v, top);
    return ok;
}
static SQFunctionProto *get_proto(SQVM *v, const SQChar *name)
{
    sq_pushroottable(v); sq_pushstring(v, name, -1);
    if(SQ_FAILED(sq_get(v, -2))) { sq_pop(v, 1); return NULL; }
    HSQOBJECT obj; sq_getstackobj(v, -1, &obj);
    SQFunctionProto *p = sq_type(obj) == OT_CLOSURE ? _closure(obj)->_function : NULL;
    sq_pop(v, 2); return p;
}

// A bytecode change can leave responses correct but make every HTTP
// field fall back to a per-byte interpreter loop. Check both the scan
// plan and the path taken by the handwritten backends.
static int check_http_predicates(bool jit, bool serialized)
{
    int rc = 0;
    SQVM *v = sq_open(64);
#ifdef SQ_ENABLE_JIT
    SQJitContext &ctx = sqjit_context(v->_sharedstate);
    ctx.enabled = jit;
    ctx.threshold = 1;
    sqjit_observe_enable(v);
#else
    (void)jit;
#endif
    CHECK(execute(v, _SC(R"SQ(
        local allowed = array(127, true)
        allowed[58] = false
        function token(s) {
            if (typeof s != "string" || !s.len()) return false
            foreach (c in s) if (c < 33 || c > 126 || !allowed[c]) return false
            return true
        }
        function field(s) {
            if (typeof s != "string") return false
            foreach (c in s) if ((c < 32 && c != 9) || c > 126) return false
            return true
        }
        local visits = 0
        function counted(s) {
            foreach (c in s) if (++visits && c == 0) return false
            return true
        }
        for (local i = 0; i < 32; ++i) {
            if (!token("content-type") || token("x:y") || token("")) throw "token"
            if (!field("a\tb") || field("a\0b") || !field("")) throw "field"
        }
        allowed[58] = true
        if (!token("x:y") || token("\xff") || field(123)) throw "live guard"
        if (counted("ab\0c") || visits != 3) throw "scan side effects"
    )SQ"), serialized), "HTTP predicate semantics");
    // Inspect the cached plan without invoking the recognizer ourselves.
    auto plan = [&](const SQChar *name) -> const SQByteScan * {
        SQFunctionProto *p = get_proto(v, name);
#if defined(SQ_ENABLE_JIT) && (SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE)
        if(jit) {
            SQJitObservation o = {};
            CHECK(p && sqjit_observe_proto(p, o) && o.frame.successes + o.direct.successes > 0,
                "header predicate executes natively");
        }
#endif
        return p ? p->_byte_scan.get() : NULL;
    };
    const SQByteScan *token = plan(_SC("token"));
    CHECK(token && token->outer >= 0 && token->length_key >= 0 && !token->empty &&
        token->accept[':'] == (SQByteScan::ReadsArray | SQByteScan::AcceptTrue) &&
        token->accept[255] == 0, "token scan guards and short-circuit array access");
    const SQByteScan *field = plan(_SC("field"));
    CHECK(field && field->outer < 0 && field->empty && field->accept[9] &&
        !field->accept[0] && !field->accept[127], "field scan byte classification");
    SQFunctionProto *counted = get_proto(v, _SC("counted"));
    CHECK(counted && !counted->_byte_scan, "side effects prevent a byte scan");
    // Replace len after the plan has warmed. A cached scan must still call it.
    sq_getdefaultdelegate(v, OT_STRING);
    sq_pushstring(v, _SC("len"), -1);
    sq_newclosure(v, [](HSQUIRRELVM vm) -> SQInteger {
        sq_pushinteger(vm, 0);
        return 1;
    }, 0);
    CHECK(SQ_SUCCEEDED(sq_rawset(v, -3)), "replace string length");
    sq_poptop(v);
    CHECK(execute(v, _SC("if (token(\"abc\")) throw \"stale length\"")),
        "byte predicate observes a replaced string delegate");
    sq_close(v);
    return rc;
}

int main()
{
    int rc = 0;
    // Closure streams use an integer-sized outer type, but the in-memory enum
    // can have padding before the next field. Poison it to catch bytecode that
    // leaks allocator contents or differs between Android ABI builds.
    {
        SQVM *v = sq_open(64);
        const SQChar *source = _SC("local value = 42; return function() { return value }");
        bool compiled = SQ_SUCCEEDED(sq_compilebuffer(v, source, scstrlen(source), _SC("outer-padding"), SQTrue));
        CHECK(compiled, "compile closure with captured variable");
        if(compiled) {
            HSQOBJECT object; sq_getstackobj(v, -1, &object);
            SQFunctionProto *nested = _funcproto(_closure(object)->_function->_functions[0]);
            CHECK(nested->_noutervalues == 1, "fixture has a captured outer");
            if(nested->_noutervalues == 1) {
                SQOuterVar &outer = nested->_outervalues[0];
                Buffer first, second;
                unsigned char *bytes = reinterpret_cast<unsigned char *>(&outer);
                for(size_t i = sizeof(outer._type); i < sizeof(SQUnsignedInteger); ++i) bytes[i] = 0x11;
                CHECK(SQ_SUCCEEDED(sq_writeclosure(v, write_buffer, &first)), "serialize first outer padding pattern");
                for(size_t i = sizeof(outer._type); i < sizeof(SQUnsignedInteger); ++i) bytes[i] = 0xee;
                CHECK(SQ_SUCCEEDED(sq_writeclosure(v, write_buffer, &second)), "serialize second outer padding pattern");
                CHECK(first.data == second.data, "serialized outers exclude padding bytes");
                sq_settop(v, 0);
                bool loaded = SQ_SUCCEEDED(sq_readclosure(v, read_buffer, &first));
                if(loaded) {
                    sq_pushroottable(v);
                    loaded = SQ_SUCCEEDED(sq_call(v, 1, SQTrue, SQTrue));
                }
                if(loaded) {
                    sq_pushroottable(v);
                    loaded = SQ_SUCCEEDED(sq_call(v, 1, SQTrue, SQTrue));
                }
                SQInteger value = 0;
                CHECK(loaded && SQ_SUCCEEDED(sq_getinteger(v, -1, &value)) && value == 42,
                    "serialized captured variable still executes");
            }
        }
        sq_close(v);
    }
    // Overflow/error expressions must remain runtime operations. Compiling
    // them must itself be safe under UBSan; deliberately do not execute them.
    {
        SQVM *v = sq_open(64);
        const SQInteger hi = std::numeric_limits<SQInteger>::max();
        const char *operators[] = {"+1", "*2", "/(-1)", "%(-1)", "-1", "/0"};
        const unsigned char opcodes[] = {_OP_ADD, _OP_MUL, _OP_DIV, _OP_MOD, _OP_SUB, _OP_DIV};
        for(int n = 0; n < 6; ++n) {
            std::basic_ostringstream<SQChar> source;
            source << _SC("return function() { return ");
            if(n >= 2 && n <= 4) source << _SC("(-") << hi << _SC("-1)");
            else source << hi;
            for(const char *c = operators[n]; *c; ++c) source << (SQChar)*c;
            source << _SC("; }");
            std::basic_string<SQChar> text = source.str();
            SQInteger top = sq_gettop(v);
            bool compiled = SQ_SUCCEEDED(sq_compilebuffer(v, text.c_str(), text.size(), _SC("overflow"), SQTrue));
            CHECK(compiled, "overflow boundary expression compiles safely");
            if(compiled) {
                HSQOBJECT obj; sq_getstackobj(v, -1, &obj);
                SQFunctionProto *p = _funcproto(_closure(obj)->_function->_functions[0]);
                bool retained = false;
                for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) retained |= p->_instructions[ip].op == opcodes[n];
                CHECK(retained, "overflow and division errors are not constant-folded");
            }
            sq_settop(v, top);
        }
        sq_close(v);
    }
    if(sizeof(SQChar) == 1) {
        SQVM *v = sq_open(64);
        CHECK(execute(v, _SC(
            "function word(s,p) { return (s[p]<<16) | (s[p+1]<<8) | s[p+2] }\n"
            "function rev(s,p) { return s[p] | (s[p+1]<<8) | (s[p+2]<<16) }\n"
            "if(word(\"abc\",0)!=0x616263 || rev(\"abc\",0)!=0x636261) throw \"round trip\""
        ), true), "serialized word loads");
        SQFunctionProto *p = get_proto(v, _SC("word"));
        SQFunctionProto *rev = get_proto(v, _SC("rev"));
        CHECK(p && rev && p->_ninstructions == 14 && rev->_ninstructions == 14 &&
              p->_instructions[0]._arg3 == 3 &&
              rev->_instructions[0]._arg3 == (SQByteLoad::Little | 3), "recognize both byte orders");
        if(p && rev && p->_ninstructions == 14 && rev->_ninstructions == 14) {
            const SQByteLoad big(p->_instructions[0]._arg3), little(rev->_instructions[0]._arg3);
            SQObjectPtr stack[6];
            stack[1] = SQString::Create(v->_sharedstate, _SC("abcd"), 4);
            stack[2] = SQInteger(1);
            stack[3] = SQInteger('b');
            stack[4] = stack[1];
            stack[5] = SQString::Create(v->_sharedstate, _SC("live"), 4);
            CHECK(!big.Try(p->_instructions, stack, 1) && _integer(stack[3]) == 'b' &&
                  sq_type(stack[4]) == OT_STRING && sq_type(stack[5]) == OT_STRING,
                  "observable scratch release leaves registers unchanged");
            stack[0] = stack[5];
            stack[4] = stack[5];
            stack[3] = SQInteger('a');
            CHECK(!big.Try(p->_instructions, stack, 1) && _integer(stack[3]) == 'a',
                  "validate the first GET after a release");
            stack[3] = SQInteger('b');
            CHECK(big.Try(p->_instructions, stack, 1) == 3 && _integer(stack[3]) == 0x626364 &&
                  _integer(stack[4]) == 'd' && _integer(stack[5]) == 8 &&
                  sq_type(stack[0]) == OT_STRING, "network order scratch retains the live owner");
            stack[3] = SQInteger('b');
            CHECK(little.Try(rev->_instructions, stack, 1) == 3 && _integer(stack[3]) == 0x646362 &&
                  _integer(stack[4]) == 0x640000 && _integer(stack[5]) == 16, "little endian scratch");

            // Truncated and near-matching instruction streams never reach the fast path.
            const auto size = p->_ninstructions;
            for(SQInteger n = 0; n < size-1; ++n) {
                p->_ninstructions = n;
                CHECK(!SQByteLoad::Match(p, 0), "truncated network order load");
            }
            p->_ninstructions = size;
            for(int i = 0; i < size-1; ++i) {
                const auto op = p->_instructions[i].op;
                p->_instructions[i].op = _OP_RETURN;
                CHECK(!SQByteLoad::Match(p, 0), "do not fuse across a control transfer");
                p->_instructions[i].op = op;
            }
            p->_instructions[4]._arg2 = 3;
            CHECK(!SQByteLoad::Match(p, 0), "base aliases overwritten result");
            p->_instructions[4]._arg2 = 2;
            p->_instructions[3]._arg1 = std::numeric_limits<SQInt32>::max();
            CHECK(!SQByteLoad::Match(p, 0), "nonconsecutive offsets at signed boundary");
            p->_instructions[3]._arg1 = 1;

            // Rebuild a missing hint and discard a bogus one on deserialization.
            Buffer stream;
            p->_instructions[0]._arg3 = 0;
            p->_instructions[5]._arg3 = 255;
            sq_pushroottable(v);
            sq_pushstring(v, _SC("word"), -1);
            bool ok = SQ_SUCCEEDED(sq_get(v, -2)) &&
                      SQ_SUCCEEDED(sq_writeclosure(v, write_buffer, &stream)) &&
                      SQ_SUCCEEDED(sq_readclosure(v, read_buffer, &stream));
            p->_instructions[0]._arg3 = 3;
            p->_instructions[5]._arg3 = 0;
            HSQOBJECT object;
            CHECK(ok && SQ_SUCCEEDED(sq_getstackobj(v, -1, &object)) &&
                  _closure(object)->_function->_instructions[0]._arg3 == 3 &&
                  _closure(object)->_function->_instructions[5]._arg3 == 0, "rebuild GET hints");
            sq_settop(v, 0);
        }
        sq_close(v);
    }
    if(sizeof(SQChar) == 1) {
        for(bool jit : {false, true}) for(bool serialized : {false, true})
            rc += check_http_predicates(jit, serialized);
    }
    SQInteger counts[2] = {};
    for(int optimized = 0; optimized < 2; ++optimized) for(int jit = 0; jit < 2; ++jit) {
        SQVM *v = sq_open(64);
        v->_sharedstate->_bytecode_optimization = optimized != 0;
        sq_enabledebuginfo(v, SQTrue);
#ifdef SQ_ENABLE_JIT
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = jit != 0; ctx.threshold = 1; ctx.trace = ctx.trace_stats = false;
        sqjit_observe_enable(v);
#endif
        CHECK(execute(v, _SC(
            "function constant() { return (2+3)*4 }\n"
            "function branch(x) { if(false) { x=x+999 }; return x+1 }\n"
            "function untyped(x) { return x+0 }\n"
            "function twice(x) { return (x*7)+(x*7) }\n"
            "function native_tail(a) { return a.len() }\n"
            "function zero() { local x=2+3; return x/0 }\n"
            "function trapped() { local x=2+3; try { x=x/0 } catch(e) { return x }; return -1 }\n"
            "function captured() { local x=2+3; local f=function() { x=11 }; f(); return x+1 }\n"
            "function mapping() {\n local named=2+3;\n if(false) { named=999 }\n return named/0;\n}\n"
        )), "define differential kernels");
        CHECK(execute(v, _SC(
            "if(constant()!=20) throw \"literal arithmetic\"; if(branch(3)!=4 || branch(8)!=9) throw \"constant branch\"; if(untyped(\"a\")!=\"a0\") throw \"string addition\";\n"
            "local calls=0; local obj=class { function _mul(x) { calls++; return 7 } }();\n"
            "if(twice(obj)!=14 || calls!=2) throw \"metamethod effects\";\n"
            "if(native_tail([1,2,3])!=3 || trapped()!=5 || captured()!=12) throw \"call/trap/outer effects\";\n"
            "local threw=false; try { zero() } catch(e) { threw=true }; if(!threw) throw \"division by zero moved away\";\n"
            "function truth(x) { if(0) return 99; if(0.0) return 98; if(true) return x+1; return 97 }\n"
            "if(truth(2)!=3) throw \"truth rules\";\n"
        ), true), "optimized/unoptimized interpreter/JIT and serialization agree");
        CHECK(execute(v, _SC(
            "function joined(flag) { local a=0; if(flag) a=17; else a=17; return a*3+2 }\n"
            "function different(flag) { local a=0; if(flag) a=17; else a=19; return a*3+2 }\n"
            "function loop_facts(n) { local a=2; local b=7; for(local i=0;i<n;i++) { a=a+3; if(i%2==0) b=b+1 }; return a*100+b }\n"
            "function loop_branch(n) { local sum=0; local x=1; while(n>0) { if(x==1) x=2; else x=1; sum+=x; n-- }; return sum }\n"
            "function exception_join() { local x=2; try { x=19; x=x/0 } catch(e) { return x+1 }; return -1 }\n"
            "for(local i=0;i<6;i++) { if(joined(i%2==0)!=53 || different(i%2==0)!=(i%2==0?53:59)) throw \"join facts\"; }\n"
            "if(loop_facts(0)!=207 || loop_facts(4)!=1409 || loop_branch(5)!=8 || exception_join()!=20) throw \"loop/exception facts\";\n"
        ), true), "forward joins, backedges, exceptional edges and serialization");
        CHECK(execute(v, _SC(
            "function peephole_split(x0, y0, x1, y1) {\n"
            "    local split_x = (x1 - x0) >= (y1 - y0), dx = split_x ? (x1 - x0) / 2 : 0, dy = split_x ? 0 : (y1 - y0) / 2;\n"
            "    return [split_x, dx, dy];\n"
            "}\n"
            "function peephole_cmp_const(w) {\n"
            "    local split_x = (w > 10), dx = split_x ? w : 0;\n"
            "    return [split_x, dx];\n"
            "}\n"
            "function peephole_cmp_other(w, h, x) {\n"
            "    local a = w > h, b = x ? 1 : 0;\n"
            "    return [a, b];\n"
            "}\n"
            "function peephole_comma_if(w, h, x) {\n"
            "    if (w > h, x) return 1;\n"
            "    return 0;\n"
            "}\n"
            "function peephole_local_move(x) {\n"
            "    local a = 5, b = a;\n"
            "    local c = x + 1, d = c, e = d;\n"
            "    local t = { k = 9 };\n"
            "    local f = t.k, g = f;\n"
            "    return [a, b, c, d, e, f, g];\n"
            "}\n"
            "function peephole_ret_helper() { return 99; }\n"
            "function peephole_comma_return(x) { return (peephole_ret_helper(), x); }\n"
            "function peephole_valid_tailcall(x) { return (x + 1, peephole_ret_helper()); }\n"
            "function peephole_valid_jcmp(w, h) { if (w > h) return 1; return 0; }\n"
            "for(local i=0; i<4; i++) {\n"
            "    local s0 = peephole_split(0, 0, 50, 100);\n"
            "    if(s0[0] != false || typeof s0[0] != \"bool\" || s0[1] != 0 || s0[2] != 50) throw \"split tall\";\n"
            "    local s1 = peephole_split(0, 0, 100, 50);\n"
            "    if(s1[0] != true || typeof s1[0] != \"bool\" || s1[1] != 50 || s1[2] != 0) throw \"split wide\";\n"
            "    local s2 = peephole_split(0, 0, 40, 40);\n"
            "    if(s2[0] != true || typeof s2[0] != \"bool\" || s2[1] != 20 || s2[2] != 0) throw \"split square\";\n"
            "    local cc = peephole_cmp_const(20);\n"
            "    if(cc[0] != true || typeof cc[0] != \"bool\" || cc[1] != 20) throw \"cmp const\";\n"
            "    local co0 = peephole_cmp_other(10, 5, false);\n"
            "    if(co0[0] != true || typeof co0[0] != \"bool\" || co0[1] != 0) throw \"cmp other 0\";\n"
            "    local co1 = peephole_cmp_other(5, 10, true);\n"
            "    if(co1[0] != false || typeof co1[0] != \"bool\" || co1[1] != 1) throw \"cmp other 1\";\n"
            "    if(peephole_comma_if(10, 5, false) != 0 || peephole_comma_if(5, 10, true) != 1) throw \"comma if\";\n"
            "    local lm = peephole_local_move(41);\n"
            "    if(lm[0]!=5 || lm[1]!=5 || lm[2]!=42 || lm[3]!=42 || lm[4]!=42 || lm[5]!=9 || lm[6]!=9) throw \"local move\";\n"
            "    if(peephole_comma_return(7) != 7 || peephole_valid_tailcall(7) != 99) throw \"comma return\";\n"
            "    if(peephole_valid_jcmp(10, 5) != 1 || peephole_valid_jcmp(5, 10) != 0) throw \"valid jcmp\";\n"
            "}\n"
        ), true), "peephole optimizer preserves live locals and operand registers");
        {
            SQFunctionProto *jcmp_proto = get_proto(v, _SC("peephole_valid_jcmp"));
            bool has_jcmp = false;
            for(SQInteger ip = 0; jcmp_proto && ip < jcmp_proto->_ninstructions; ++ip)
                has_jcmp |= jcmp_proto->_instructions[ip].op == _OP_JCMP;
            CHECK(jcmp_proto && has_jcmp, "temporary comparison still fuses into _OP_JCMP");
        }
        if(optimized) {
            SQFunctionProto *joined = get_proto(v, _SC("joined"));
            bool arithmetic = false;
            for(SQInteger ip=0; joined && ip<joined->_ninstructions; ++ip)
                arithmetic |= joined->_instructions[ip].op == _OP_MUL || joined->_instructions[ip].op == _OP_ADD;
            CHECK(joined && !arithmetic, "equal branch constants eliminate downstream arithmetic");
        }
        SQFunctionProto *p = get_proto(v, _SC("constant"));
        CHECK(p, "constant prototype exists");
        if(p) {
            counts[optimized] = p->_ninstructions;
            if(optimized) {
                SQInteger operations = 0;
                bool folded = false;
                for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
                    if(p->_instructions[ip].op != _OP_LINE) ++operations;
                    if(p->_instructions[ip].op == _OP_LOADINT && p->_instructions[ip]._arg1 == 20) folded = true;
                }
                CHECK(operations == 2 && folded,
                    "literal expression collapses to load and return");
            }
        }
        p = get_proto(v, _SC("mapping"));
        CHECK(p, "metadata prototype exists");
        if(p) {
            for(SQInteger n = 0; n < p->_ninstructions; ++n) if(p->_instructions[n].op == _OP_DIV)
                CHECK(p->GetLine(&p->_instructions[n]) == 12, "surviving error instruction retains source line");
            for(SQInteger n = 0; n < p->_nlocalvarinfos; ++n) {
                const SQLocalVarInfo &local = p->_localvarinfos[n];
                CHECK(local._start_op <= local._end_op && local._end_op < (SQUnsignedInteger)p->_ninstructions,
                    "local variable ranges map to surviving instructions");
            }
        }
#if defined(SQ_ENABLE_JIT) && (SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE)
        if(optimized && jit) {
            SQJitObservation o = {};
            CHECK(sqjit_observe_proto(get_proto(v, _SC("branch")), o) && o.frame.successes + o.direct.successes > 0,
                "constant branch simplification unlocks native execution");
        }
#endif
        sq_close(v);
    }
    CHECK(counts[1] < counts[0], "bytecode instruction count improves");
    return rc ? 1 : 0;
}

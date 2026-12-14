/* Keep frequently used SQGI keys and class resolutions in the VM registry.
 * This table is shared by coroutines, traced by Squirrel and released at
 * shutdown. Only the addresses of the private keys are process-wide. */
#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqarray.h"
#include "sqtable.h"
#include "sqgi_vm_tables.h"

namespace {
char typesKey, fieldsKey, asyncKey;

SQObjectPtr *lookup(HSQUIRRELVM v, char *key)
{
    return _table(_ss(v)->_registry)->GetRawSlot(SQObjectPtr((SQUserPointer)key));
}

enum Field { Task, Done, HasError, Result, Error, Waiters, Handled, Kind, Await, Coro, CancelPtr, Cancellable, Delegate };

const SQObjectPtr *fields(HSQUIRRELVM v)
{
    return _array(*lookup(v, &fieldsKey))->_values._vals;
}

bool flag(SQTable *table, const SQObjectPtr &key)
{
    SQObjectPtr *slot = table->GetRawSlot(key);
    return slot && sq_type(*slot) == OT_BOOL && _integer(*slot);
}
}

void sqgi_set_integer_getter(HSQUIRRELVM v, SqgiIntegerGetter *getter)
{
    _nativeclosure(v->Top())->SetIntegerGetter(getter);
}

void sqgi_clear_resolved_types(HSQUIRRELVM v)
{
    _table(_ss(v)->_registry)->Remove(SQObjectPtr((SQUserPointer)&typesKey));
}

SQBool sqgi_push_resolved_type(HSQUIRRELVM v, GType type)
{
    auto cache = lookup(v, &typesKey);
    if (!cache) return SQFalse;
    auto klass = _table(*cache)->GetRawSlot(SQObjectPtr(GSIZE_TO_POINTER(type)));
    if (!klass) return SQFalse;
    v->Push(*klass);
    return SQTrue;
}

void sqgi_remember_type(HSQUIRRELVM v, GType type)
{
    auto cache = lookup(v, &typesKey);
    if (!cache) {
        _table(_ss(v)->_registry)->NewSlot(SQObjectPtr((SQUserPointer)&typesKey),
                                           SQTable::Create(_ss(v), 16));
        cache = lookup(v, &typesKey);
    }
    _table(*cache)->NewSlot(SQObjectPtr(GSIZE_TO_POINTER(type)), v->GetUp(-1));
}

SQUserPointer sqgi_vm_async_state(HSQUIRRELVM v)
{
    auto slot = lookup(v, &asyncKey);
    return slot && sq_type(*slot) == OT_USERPOINTER ? _userpointer(*slot) : nullptr;
}

void sqgi_vm_set_async_state(HSQUIRRELVM v, SQUserPointer state)
{
    auto registry = _table(_ss(v)->_registry);
    SQObjectPtr key((SQUserPointer)&asyncKey);
    if (state) registry->NewSlot(key, SQObjectPtr(state));
    else registry->Remove(key);
}

void sqgi_task_init_fields(HSQUIRRELVM v)
{
    static const SQChar *const names[] = {
        "__sqgi_task", "__done", "__has_error", "__result", "__error",
        "__waiters", "__rejection_handled", "kind", "await", "coro",
        "__cancellable_ptr", "__cancellable"
    };
    static_assert(sizeof(names) / sizeof(*names) == Delegate, "task field list");
    SQArray *keys = SQArray::Create(_ss(v), Delegate + 1);
    for (int i = 0; i < Delegate; ++i)
        keys->_values[i] = SQString::Create(_ss(v), names[i]);
    keys->_values[Delegate] = v->GetUp(-1);
    _table(_ss(v)->_registry)->NewSlot(SQObjectPtr((SQUserPointer)&fieldsKey), keys);
}

/* The wrapper only inspects the final two arguments. Let Squirrel handle
 * explicit callbacks, possible cancellables and any observable _typeof. */
SQInteger sqgi_plain_task_args(HSQUIRRELVM v)
{
    if (sq_gettop(v) != 2 || sq_gettype(v, 2) != OT_ARRAY) return 0;
    auto args = _array(stack_get(v, 2));
    SQInteger n = args->Size();
    for (SQInteger i = n - 1; i >= 0 && i >= n - 2; --i) {
        const auto &arg = args->_values[i];
        if (sq_type(arg) == OT_CLOSURE || sq_type(arg) == OT_NATIVECLOSURE ||
            sq_type(arg) == OT_WEAKREF ||
            (i == n - 1 && (sq_type(arg) == OT_NULL || sq_type(arg) == OT_INSTANCE)))
            return 0;
        SQObjectPtr method;
        if (is_delegable(arg) && _delegable(arg)->_delegate &&
            _delegable(arg)->GetMetaMethod(v, MT_TYPEOF, method))
            return 0;
    }
    v->Push(true);
    return 1;
}

/* Caller has checked the array size against the spare VM stack space. */
void sqgi_push_task_args(HSQUIRRELVM v, SQInteger idx)
{
    auto args = _array(stack_get(v, idx));
    for (SQInteger i = 0; i < args->Size(); ++i)
        v->Push(_realval(args->_values[i]));
}

void sqgi_task_create(HSQUIRRELVM v, SQInteger capacity)
{
    const auto key = fields(v);
    SQTable *task = SQTable::Create(_ss(v), capacity);
    v->Push(task);
    task->NewSlot(key[Task], true);
    task->NewSlot(key[Done], false);
    task->NewSlot(key[HasError], false);
    task->NewSlot(key[Result], SQObjectPtr());
    task->NewSlot(key[Error], SQObjectPtr());
    task->NewSlot(key[Waiters], SQArray::Create(_ss(v), 0));
    task->NewSlot(key[Handled], false);
    task->SetDelegate(_table(key[Delegate]));
}

void sqgi_task_attach_cancellable(HSQUIRRELVM v, SQInteger task, SQInteger wrapper,
                                  SQUserPointer cancel)
{
    auto table = _table(stack_get(v, task));
    const auto key = fields(v);
    table->NewSlot(key[CancelPtr], SQObjectPtr(cancel));
    table->NewSlot(key[Cancellable], stack_get(v, wrapper));
}

SQBool sqgi_is_native_function(const HSQOBJECT *fn, SQFUNCTION expected)
{
    return sq_type(*fn) == OT_NATIVECLOSURE && _nativeclosure(*fn)->_function == expected;
}

SQInteger sqgi_copy_async_wrapper(HSQUIRRELVM v, SQFUNCTION original, SQFUNCTION shared)
{
    if (sq_gettop(v) != 2 || !sqgi_is_native_function(&stack_get(v, 2), original))
        return sq_throwerror(v, "inline_async: expected an async function");
    auto wrapper = _nativeclosure(stack_get(v, 2))->Clone();
    wrapper->_function = shared;
    v->Push(wrapper);
    return 1;
}

// A direct 'await f(args)' emits adjacent calls to f and the runtime's
// await handler. The native wrapper can tail-call its body in place and
// return straight to the second destination. Other uses still get a Task.
SQInteger sqgi_try_inline_async(HSQUIRRELVM v, SQFUNCTION await_fn)
{
    if (v->_nnativecalls != 2 || v->_callsstacksize < 2 || v->_debughook ||
        v->_nmetamethodscall || v->ci->_root || v->ci->_target < 0)
        return SQ_OK;
    const SQInteger nargs = sq_gettop(v) - 1; // exclude the captured body
    auto frame = v->ci;
    SQInteger base = v->_stackbase;
    SQInteger target;
    for (;;) {
        auto caller = frame - 1;
        if (sq_type(caller->_closure) != OT_CLOSURE) return SQ_OK;
        const auto proto = _closure(caller->_closure)->_function;
        const auto next = caller->_ip;
        if (next <= proto->_instructions || next >= proto->_instructions + proto->_ninstructions)
            return SQ_OK;
        const auto &call = next[-1];
        if (call._arg2 != frame->_prevstkbase || call._arg0 != frame->_target ||
            call._arg0 >= proto->_stacksize || (frame == v->ci && call._arg3 != nargs))
            return SQ_OK;
        base -= frame->_prevstkbase;

        // A plain forwarding helper, e.g. 'return stream.read(n)', leaves
        // a RETURN behind when the selected method is native. Preserve that
        // frame and only bypass the await in its caller. Squirrel already
        // collapses any intervening Squirrel-to-Squirrel tail calls.
        if (frame == v->ci && call.op == _OP_TAILCALL && next->op == _OP_RETURN &&
            next->_arg0 != 0xff && next->_arg1 == call._arg0 &&
            v->_callsstacksize >= 3 && !caller->_root && !caller->_generator &&
            !caller->_etraps && caller->_target >= 0) {
            frame = caller;
            continue;
        }
        if (call.op != _OP_CALL || (next->op != _OP_CALL && next->op != _OP_TAILCALL) ||
            next->_arg3 != 2 || next->_arg2 + 1 != call._arg0 ||
            next->_arg1 < 0 || next->_arg1 >= proto->_stacksize)
            return SQ_OK;
        auto stack = v->_stack._vals + base;
        if (!sqgi_is_native_function(&stack[next->_arg1], await_fn) ||
            sq_type(stack[next->_arg2]) != OT_NULL)
            return SQ_OK;
        target = next->_arg0 == 0xff ? -1 : next->_arg0;
        break;
    }
    const auto depth = frame - v->ci;
    auto &inner = v->GetUp(-1);
    if (sq_type(inner) != OT_CLOSURE || _closure(inner)->_function->_bgenerator)
        return SQ_OK;
    auto body = _closure(inner);
    if (v->_stackbase + body->_function->_nparameters >= (SQInteger)v->_stack.size())
        return SQ_OK;
    // 'this' and the arguments already occupy the correct slots. Leave
    // the caller untouched on arity errors so its catch still runs.
    if (!v->TailCall(body, 0, nargs)) return SQ_ERROR;
    v->ci[depth]._target = target;
    ++v->ci[depth - 1]._ip;
    return SQ_TAILCALL_FLAG;
}

SQBool sqgi_idx_is_task(HSQUIRRELVM v, SQInteger idx)
{
    auto &obj = stack_get(v, idx);
    return sq_type(obj) == OT_TABLE && flag(_table(obj), fields(v)[Task]);
}

SQBool sqgi_task_done(HSQUIRRELVM v, SQInteger idx)
{
    return flag(_table(stack_get(v, idx)), fields(v)[Done]);
}

SQBool sqgi_task_handled(HSQUIRRELVM v, SQInteger idx)
{
    return flag(_table(stack_get(v, idx)), fields(v)[Handled]);
}

SQBool sqgi_task_try_settle(HSQUIRRELVM v, SQInteger idx, SQInteger value, SQBool error)
{
    const auto key = fields(v);
    auto &obj = stack_get(v, idx);
    if (sq_type(obj) != OT_TABLE) return SQFalse;
    SQTable *task = _table(obj);
    if (flag(task, key[Done])) return SQFalse;
    // Use the normal mutation path. Scripts can add, remove or move fields.
    task->NewSlot(key[Done], true);
    task->NewSlot(key[HasError], error != SQFalse);
    task->NewSlot(key[error ? Error : Result], stack_get(v, value));
    return SQTrue;
}

SQBool sqgi_task_observe(HSQUIRRELVM v, SQInteger idx, SQBool *error, HSQOBJECT *value)
{
    const auto key = fields(v);
    SQTable *task = _table(stack_get(v, idx));
    task->NewSlot(key[Handled], true);
    if (!flag(task, key[Done])) return SQFalse;
    *error = flag(task, key[HasError]);
    SQObjectPtr result;
    task->Get(key[*error ? Error : Result], result);
    *value = result;
    return SQTrue;
}

SQBool sqgi_task_push_waiters(HSQUIRRELVM v, SQInteger idx)
{
    SQObjectPtr list;
    if (!_table(stack_get(v, idx))->Get(fields(v)[Waiters], list) ||
        sq_type(list) != OT_ARRAY) return SQFalse;
    v->Push(list);
    return SQTrue;
}

void sqgi_task_clear_waiters(HSQUIRRELVM v, SQInteger idx)
{
    // The previous array may be held by the application. Replace it as before.
    _table(stack_get(v, idx))->NewSlot(fields(v)[Waiters], SQArray::Create(_ss(v), 0));
}

SQBool sqgi_task_append_await(HSQUIRRELVM v, SQInteger idx)
{
    const auto key = fields(v);
    SQObjectPtr list;
    if (!_table(stack_get(v, idx))->Get(key[Waiters], list) ||
        sq_type(list) != OT_ARRAY) return SQFalse;
    auto waiter = SQTable::Create(_ss(v), 2);
    waiter->NewSlot(key[Kind], key[Await]);
    waiter->NewSlot(key[Coro], SQObjectPtr(v));
    _array(list)->Append(SQObjectPtr(waiter));
    return SQTrue;
}

SQBool sqgi_task_waiting_thread(HSQUIRRELVM v, SQInteger i, HSQOBJECT *thread)
{
    // The array is anchored on the stack by sqgi_task_push_waiters. Only
    // borrow ordinary slots. Let the normal dispatch handle delegates,
    // weak references, uninterned keys and user-edited records.
    auto list = _array(v->GetUp(-1));
    if (i < 0 || i >= list->Size()) return SQFalse;
    const auto &entry = list->_values[i];
    if (sq_type(entry) != OT_TABLE) return SQFalse;
    const auto key = fields(v);
    auto waiter = _table(entry);
    auto kind = waiter->GetRawSlot(key[Kind]);
    if (!kind || sq_type(*kind) != OT_STRING || _string(*kind) != _string(key[Await]))
        return SQFalse;
    auto coro = waiter->GetRawSlot(key[Coro]);
    if (!coro || sq_type(*coro) != OT_THREAD) return SQFalse;
    *thread = *coro;
    return SQTrue;
}

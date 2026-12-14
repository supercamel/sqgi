#pragma once
#include <squirrel.h>
#include <glib-object.h>

#ifdef __cplusplus
extern "C" {
#endif

/* For newly created native closures, with a static callback descriptor. */
typedef SQInteger (*SqgiIntegerGetter)(void);
void sqgi_set_integer_getter(HSQUIRRELVM v, SqgiIntegerGetter *getter);

/* Internal operations on tables owned by a single Squirrel shared state. */
void sqgi_clear_resolved_types(HSQUIRRELVM v);
SQBool sqgi_push_resolved_type(HSQUIRRELVM v, GType type);
void sqgi_remember_type(HSQUIRRELVM v, GType type);

SQUserPointer sqgi_vm_async_state(HSQUIRRELVM v);
void sqgi_vm_set_async_state(HSQUIRRELVM v, SQUserPointer state);

/* The delegate is on top of the stack during initialization. */
void sqgi_task_init_fields(HSQUIRRELVM v);
SQInteger sqgi_plain_task_args(HSQUIRRELVM v);
void sqgi_push_task_args(HSQUIRRELVM v, SQInteger idx);
void sqgi_task_attach_cancellable(HSQUIRRELVM v, SQInteger task, SQInteger wrapper,
                                  SQUserPointer cancel);
SQBool sqgi_is_native_function(const HSQOBJECT *fn, SQFUNCTION expected);
SQInteger sqgi_copy_async_wrapper(HSQUIRRELVM v, SQFUNCTION original, SQFUNCTION shared);
SQInteger sqgi_try_inline_async(HSQUIRRELVM v, SQFUNCTION await_fn);
void sqgi_task_create(HSQUIRRELVM v, SQInteger capacity);
SQBool sqgi_idx_is_task(HSQUIRRELVM v, SQInteger idx);
SQBool sqgi_task_done(HSQUIRRELVM v, SQInteger idx);
SQBool sqgi_task_handled(HSQUIRRELVM v, SQInteger idx);
SQBool sqgi_task_try_settle(HSQUIRRELVM v, SQInteger task, SQInteger value, SQBool error);
SQBool sqgi_task_push_waiters(HSQUIRRELVM v, SQInteger idx);
void sqgi_task_clear_waiters(HSQUIRRELVM v, SQInteger idx);
SQBool sqgi_task_append_await(HSQUIRRELVM v, SQInteger idx);
/* Requires the waiters array on top. The returned thread is borrowed. */
SQBool sqgi_task_waiting_thread(HSQUIRRELVM v, SQInteger i, HSQOBJECT *thread);
/* Mark handled and read an already completed task. The returned object is
 * borrowed and must be rooted before invoking user code. */
SQBool sqgi_task_observe(HSQUIRRELVM v, SQInteger idx, SQBool *error, HSQOBJECT *value);

#ifdef __cplusplus
}
#endif

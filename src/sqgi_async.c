/* sqgi_async.c — JS-style async/await for SQGI.
 *
 * Public Squirrel surface (under root.sqgi):
 *
 *   sqgi.Task()                  — new pending Task.
 *   sqgi.wait(task)              — wait on the caller's async stack.
 *   sqgi.inline_async(fn)        — allow direct awaits to share the caller's stack.
 *   sqgi.sleep(ms)               — Task that resolves with elapsed ms.
 *   sqgi.timeout_add(ms, fn)     — low-level GLib timeout. Returns source id.
 *   sqgi.socket_add_watch(socket, condition, fn[, cancellable]) — watch socket readiness.
 *   sqgi.source_remove(id)       — cancel a timeout or socket source.
 *
 *   On a Task t:
 *     t.resolve(v)   — fulfill with v; wakes waiters.
 *     t.reject(e)    — reject with e; wakes waiters.
 *     t.then(fn)     — register continuation; returns a derived Task.
 *     t.catch(fn)    — register rejection handler; returns a derived Task.
 *
 * The compiler emits `::sqgi.__make_async(<closure>)` for `async function`
 * literals. The wrapped closure, when called with `(this, ...args)`,
 *   1. creates a Task,
 *   2. spawns a fresh Squirrel thread,
 *   3. calls the inner closure on the thread,
 *   4. resolves the Task with the body's return value when it completes
 *      (synchronously or after suspending on `await`),
 *   5. rejects the Task if the body throws.
 *
 * `await x` is sugar for `::sqgi.__await(x)`:
 *   - integer: suspend for that many ms, resume with elapsed ms.
 *   - Task: suspend until settled; resume with result, or throw on rejection.
 */

#include "sqgi_async.h"
#include "sqgi_vm.h"
#include "sqgi_vm_tables.h"
#include "sqgi_gi.h"
#include "sqgi_gi_object.h"
#include "sqgi_gerror.h"
#include <string.h>
#include <stdio.h>
#include <gio/gio.h>

/* ── Forward decls ───────────────────────────────────────────────────────── */

static void    sqgi_task_settle   (HSQUIRRELVM v, SQInteger task_idx, SQInteger value_idx, SQBool is_error);
static void    sqgi_async_check_complete(HSQUIRRELVM thread_v);
static void    sqgi_async_finish_wakeup(HSQUIRRELVM thread_v);

/* Registry entries belong to the shared state, never to the process. */
#define TASK_DELEGATE_KEY "sqgi_task_delegate"
/* Each scheduled job starts with its own list link. The list is needed
 * for VM shutdown, including GIO operations with no public GSource. */
typedef struct SqgiAsyncSource SqgiAsyncSource;
struct SqgiAsyncSource {
    SqgiAsyncSource **prev_link;
    SqgiAsyncSource *next;
    GSource *source;
    GDestroyNotify destroy;
};

typedef struct {
    GHashTable *bindings;
    SqgiAsyncSource *sources;
    /* An async body has no binding until its first suspension. */
    HSQUIRRELVM starting;
    char *read_buffer;
} SqgiAsyncState;

static SqgiAsyncState *sqgi_async_state(HSQUIRRELVM v)
{
    return sqgi_vm_async_state(v);
}

static void sqgi_async_unlink(SqgiAsyncSource *job)
{
    /* Unlink before releasing references, which can cancel other jobs. */
    *job->prev_link = job->next;
    if (job->next) job->next->prev_link = job->prev_link;
}

static void sqgi_async_source_destroy(gpointer data)
{
    SqgiAsyncSource *job = data;
    sqgi_async_unlink(job);
    job->destroy(job);
}

static void sqgi_async_track(HSQUIRRELVM v, GSource *source, SqgiAsyncSource *job,
                             GDestroyNotify destroy)
{
    SqgiAsyncState *state = sqgi_async_state(v);
    job->source = source;
    job->destroy = destroy;
    job->prev_link = &state->sources;
    job->next = state->sources;
    if (job->next) job->next->prev_link = &job->next;
    state->sources = job;
}

static guint sqgi_async_source_add(HSQUIRRELVM v, GSource *source,
                                  GSourceFunc callback, SqgiAsyncSource *job,
                                  GDestroyNotify destroy)
{
    sqgi_async_track(v, source, job, destroy);
    g_source_set_callback(source, callback, job, sqgi_async_source_destroy);
    /* Preserve the public source_remove(id) contract on the default context. */
    guint id = g_source_attach(source, NULL);
    g_source_unref(source);
    return id;
}

/* HSQOBJECT(thread) → SQVM pointer. */
static inline HSQUIRRELVM sqgi_obj_thread(HSQOBJECT *obj)
{
    return (HSQUIRRELVM)obj->_unVal.pThread;
}

/* ── Async binding: per-thread state for async function wrappers ─────── */

typedef struct {
    HSQUIRRELVM parent_v;
    HSQUIRRELVM child_v;
    HSQOBJECT   thread_ref;
    HSQOBJECT   task_ref;
} SqgiAsyncBinding;

static void sqgi_async_binding_install(HSQUIRRELVM child_v, SqgiAsyncBinding *b)
{
    b->child_v = child_v;
    g_hash_table_insert(sqgi_async_state(child_v)->bindings, child_v, b);
}

static SqgiAsyncBinding* sqgi_async_binding_get(HSQUIRRELVM child_v)
{
    SqgiAsyncState *state = sqgi_async_state(child_v);
    return state ? g_hash_table_lookup(state->bindings, child_v) : NULL;
}

static gboolean sqgi_async_managed(HSQUIRRELVM v)
{
    SqgiAsyncState *state = sqgi_async_state(v);
    return state && (state->starting == v || g_hash_table_contains(state->bindings, v));
}

static void sqgi_async_binding_free(SqgiAsyncBinding *b)
{
    if (!b) return;
    g_hash_table_remove(sqgi_async_state(b->parent_v)->bindings, b->child_v);
    sq_release(b->parent_v, &b->task_ref);
    sq_release(b->parent_v, &b->thread_ref);
    g_free(b);
}

void sqgi_async_shutdown(HSQUIRRELVM v)
{
    SqgiAsyncState *state = sqgi_async_state(v);
    if (!state) return;
    GHashTableIter iter;
    gpointer binding;
    while (state->sources) {
        SqgiAsyncSource *job = state->sources;
        if (job->source) g_source_destroy(job->source);
        else sqgi_async_source_destroy(job);
    }
    while (g_hash_table_size(state->bindings)) {
        g_hash_table_iter_init(&iter, state->bindings);
        g_hash_table_iter_next(&iter, NULL, &binding);
        sqgi_async_binding_free(binding);
    }
    g_hash_table_destroy(state->bindings);
    g_free(state->read_buffer);
    sqgi_vm_set_async_state(v, NULL);
    g_free(state);
}

/* ── Task helpers ────────────────────────────────────────────────────────── */

void sqgi_task_push_new(HSQUIRRELVM v)
{
    sqgi_task_create(v, 8);
}

static SQInteger sq_fn_task_new(HSQUIRRELVM v)
{
    sqgi_task_push_new(v);
    return 1;
}

void sqgi_task_settle_external(HSQUIRRELVM v, SQInteger task_idx, SQInteger value_idx, SQBool is_error)
{
    sqgi_task_settle(v, task_idx, value_idx, is_error);
}

/* ── Wake jobs (deferred to GLib idle) ───────────────────────────────────── */

typedef struct {
    SqgiAsyncSource job;
    HSQUIRRELVM parent_v;
    HSQOBJECT   thread_ref;   /* HSQOBJECT of thread to wake */
    HSQOBJECT   value;        /* result or error to push */
    SQBool      is_error;
} SqgiWakeJob;

static void sqgi_wake_destroy(gpointer user_data)
{
    SqgiWakeJob *j = user_data;
    sq_release(j->parent_v, &j->thread_ref);
    sq_release(j->parent_v, &j->value);
    g_free(j);
}

static gboolean sqgi_wake_idle_cb(gpointer user_data)
{
    SqgiWakeJob *j = (SqgiWakeJob *)user_data;
    HSQUIRRELVM coro = sqgi_obj_thread(&j->thread_ref);

    if (coro && sq_getvmstate(coro) == SQ_VMSTATE_SUSPENDED) {
        SQRESULT wr;
        sq_pushobject(coro, j->value);
        if (j->is_error) {
            sq_throwobject(coro);
            wr = sq_wakeupvm(coro, SQFalse, SQTrue, SQFalse, SQTrue);
        } else {
            wr = sq_wakeupvm(coro, SQTrue, SQTrue, SQFalse, SQFalse);
        }

        if (SQ_FAILED(wr)) {
            /* Body threw out of the async function: reject the bound Task. */
            SqgiAsyncBinding *b = sqgi_async_binding_get(coro);
            if (b) {
                sq_getlasterror(coro);
                HSQOBJECT err; sq_resetobject(&err);
                sq_getstackobj(coro, -1, &err);
                sq_pop(coro, 1);

                HSQUIRRELVM parent = b->parent_v;
                sq_pushobject(parent, b->task_ref);
                sq_pushobject(parent, err);
                sqgi_task_settle(parent, -2, -1, SQTrue);
                sq_pop(parent, 2);

                sqgi_async_binding_free(b);
            }
        } else {
            sqgi_async_finish_wakeup(coro);
        }
    }

    return G_SOURCE_REMOVE;
}

static void sqgi_wake_schedule(HSQUIRRELVM v, HSQOBJECT *thread_ref, HSQOBJECT *value, SQBool is_error)
{
    /* Always anchor the wake job to the root VM. The caller `v` may be a
     * coroutine thread that gets freed before the idle fires — using it for
     * later sq_release would UAF inside _ss(v). */
    HSQUIRRELVM rv = sqgi_root_vm(v);
    SqgiWakeJob *j = g_new0(SqgiWakeJob, 1);
    j->parent_v   = rv;
    j->thread_ref = *thread_ref;
    j->value      = *value;
    j->is_error   = is_error;
    sq_addref(rv, &j->thread_ref);
    sq_addref(rv, &j->value);
    sqgi_async_source_add(rv, g_idle_source_new(), sqgi_wake_idle_cb, &j->job,
                          sqgi_wake_destroy);
}

/* Continuation job for t.then / t.catch. */
typedef struct {
    SqgiAsyncSource job;
    HSQUIRRELVM parent_v;
    HSQOBJECT   handler_succ;  /* may be null → propagate */
    HSQOBJECT   handler_rej;   /* may be null → propagate */
    HSQOBJECT   downstream;
    HSQOBJECT   value;
    SQBool      is_error;
} SqgiThenJob;

static void sqgi_then_destroy(gpointer user_data)
{
    SqgiThenJob *j = user_data;
    HSQUIRRELVM v = j->parent_v;
    sq_release(v, &j->handler_succ);
    sq_release(v, &j->handler_rej);
    sq_release(v, &j->downstream);
    sq_release(v, &j->value);
    g_free(j);
}

static gboolean sqgi_then_idle_cb(gpointer user_data)
{
    SqgiThenJob *j = (SqgiThenJob *)user_data;
    HSQUIRRELVM v = j->parent_v;
    SQInteger top = sq_gettop(v);

    HSQOBJECT *use = j->is_error ? &j->handler_rej : &j->handler_succ;

    if (sq_isnull(*use)) {
        /* No applicable handler → propagate unchanged. */
        sq_pushobject(v, j->downstream);
        sq_pushobject(v, j->value);
        sqgi_task_settle(v, -2, -1, j->is_error);
        sq_settop(v, top);
    } else {
        sq_pushobject(v, *use);
        SQInteger nparams = -1, nfreevars = 0;
        sq_getclosureinfo(v, -1, &nparams, &nfreevars);
        sq_pop(v, 1);

        sq_pushobject(v, *use);
        sq_pushroottable(v);
        SQInteger call_args = 1;
        if (nparams < 0 || nparams >= 2) {
            sq_pushobject(v, j->value);
            call_args = 2;
        }
        if (SQ_SUCCEEDED(sq_call(v, call_args, SQTrue, SQFalse))) {
            sq_pushobject(v, j->downstream);
            sq_push(v, -2); /* result */
            sqgi_task_settle(v, -2, -1, SQFalse);
            sq_settop(v, top);
        } else {
            HSQOBJECT err; sq_resetobject(&err);
            sq_getlasterror(v);
            sq_getstackobj(v, -1, &err);
            sq_settop(v, top);
            sq_pushobject(v, j->downstream);
            sq_pushobject(v, err);
            sqgi_task_settle(v, -2, -1, SQTrue);
            sq_settop(v, top);
        }
    }

    return G_SOURCE_REMOVE;
}

/* ── Unhandled rejection reporting ───────────────────────────────────────── */

typedef struct {
    SqgiAsyncSource job;
    HSQUIRRELVM parent_v;
    HSQOBJECT   task_ref;
} SqgiUnhandledJob;

static void sqgi_unhandled_destroy(gpointer ud)
{
    SqgiUnhandledJob *j = ud;
    sq_release(j->parent_v, &j->task_ref);
    g_free(j);
}

static gboolean sqgi_unhandled_idle_cb(gpointer ud)
{
    SqgiUnhandledJob *j = (SqgiUnhandledJob *)ud;
    HSQUIRRELVM v = j->parent_v;
    SQInteger top = sq_gettop(v);
    sq_pushobject(v, j->task_ref);
    if (!sqgi_task_handled(v, -1)) {
        sq_pushstring(v, "__error", -1);
        if (SQ_FAILED(sq_rawget(v, -2))) sq_pushnull(v);
        sq_tostring(v, -1);
        const SQChar *msg = NULL;
        sq_getstring(v, -1, &msg);
        fprintf(stderr, "[sqgi] Unhandled promise rejection: %s\n",
                msg ? msg : "(unknown)");
        fflush(stderr);
        sq_pop(v, 2);
    }
    sq_settop(v, top);
    return G_SOURCE_REMOVE;
}

/* ── Settle a Task: set state + dispatch waiters ────────────────────────── */

static void sqgi_task_settle(HSQUIRRELVM v, SQInteger task_idx, SQInteger value_idx, SQBool is_error)
{
    SQInteger top = sq_gettop(v);
    if (task_idx  < 0) task_idx  = top + task_idx  + 1;
    if (value_idx < 0) value_idx = top + value_idx + 1;

    if (!sqgi_task_try_settle(v, task_idx, value_idx, is_error)) return;

    /* Capture value as HSQOBJECT for waiter dispatch. */
    HSQOBJECT value_obj; sq_resetobject(&value_obj);
    sq_getstackobj(v, value_idx, &value_obj);

    /* Keep the array rooted while dispatching in insertion order. */
    if (!sqgi_task_push_waiters(v, task_idx)) return;
    SQInteger nw = sq_getsize(v, -1);
    for (SQInteger i = 0; i < nw; i++) {
        HSQOBJECT coro;
        if (sqgi_task_waiting_thread(v, i, &coro)) {
            sqgi_wake_schedule(v, &coro, &value_obj, is_error);
            continue;
        }
        sq_pushinteger(v, i);
        if (SQ_FAILED(sq_get(v, -2))) continue;

        sq_pushstring(v, "kind", -1);
        if (SQ_FAILED(sq_get(v, -2))) { sq_pop(v, 1); continue; }
        const SQChar *kind = NULL;
        sq_getstring(v, -1, &kind);

        if (kind && strcmp(kind, "await") == 0) {
            sq_pop(v, 1); /* kind */
            sq_pushstring(v, "coro", -1);
            if (SQ_SUCCEEDED(sq_get(v, -2))) {
                if (sq_gettype(v, -1) == OT_THREAD) {
                    sq_getstackobj(v, -1, &coro);
                    sqgi_wake_schedule(v, &coro, &value_obj, is_error);
                }
                sq_pop(v, 1);
            }
        } else if (kind && strcmp(kind, "then") == 0) {
            sq_pop(v, 1); /* kind */
            HSQUIRRELVM rv = sqgi_root_vm(v);
            SqgiThenJob *j = g_new0(SqgiThenJob, 1);
            j->parent_v = rv;
            j->is_error = is_error;
            sq_resetobject(&j->handler_succ);
            sq_resetobject(&j->handler_rej);
            sq_resetobject(&j->downstream);

            sq_pushstring(v, "succ", -1);
            if (SQ_SUCCEEDED(sq_get(v, -2))) {
                sq_getstackobj(v, -1, &j->handler_succ);
                sq_addref(rv, &j->handler_succ);
                sq_pop(v, 1);
            }
            sq_pushstring(v, "rej", -1);
            if (SQ_SUCCEEDED(sq_get(v, -2))) {
                sq_getstackobj(v, -1, &j->handler_rej);
                sq_addref(rv, &j->handler_rej);
                sq_pop(v, 1);
            }
            sq_pushstring(v, "down", -1);
            if (SQ_SUCCEEDED(sq_get(v, -2))) {
                sq_getstackobj(v, -1, &j->downstream);
                sq_addref(rv, &j->downstream);
                sq_pop(v, 1);
            }
            j->value = value_obj;
            sq_addref(rv, &j->value);
            sqgi_async_source_add(rv, g_idle_source_new(), sqgi_then_idle_cb,
                                  &j->job, sqgi_then_destroy);
        } else {
            sq_pop(v, 1); /* unknown kind */
        }
        sq_pop(v, 1); /* waiter */
    }

    sq_settop(v, top);

    /* An immediately completed task already has an empty list. */
    if (nw > 0) sqgi_task_clear_waiters(v, task_idx);

    /* If rejected and no rejection handler attached yet, schedule a deferred
     * unhandled-rejection check (matches Node.js semantics: gives synchronous
     * follow-up code one tick to attach a .catch). */
    if (is_error) {
        if (!sqgi_task_handled(v, task_idx)) {
            HSQUIRRELVM rv = sqgi_root_vm(v);
            SqgiUnhandledJob *uj = g_new0(SqgiUnhandledJob, 1);
            uj->parent_v = rv;
            sq_resetobject(&uj->task_ref);
            sq_getstackobj(v, task_idx, &uj->task_ref);
            sq_addref(rv, &uj->task_ref);
            sqgi_async_source_add(rv, g_idle_source_new(), sqgi_unhandled_idle_cb,
                                  &uj->job, sqgi_unhandled_destroy);
        }
    }
}

/* ── Task delegate methods ───────────────────────────────────────────────── */

static SQInteger sq_fn_task_resolve_m(HSQUIRRELVM v)
{
    if (!sqgi_idx_is_task(v, 1)) return sq_throwerror(v, "resolve: not a Task");
    if (sq_gettop(v) < 2) sq_pushnull(v);
    sqgi_task_settle(v, 1, 2, SQFalse);
    sq_push(v, 1);
    return 1;
}

static SQInteger sq_fn_task_reject_m(HSQUIRRELVM v)
{
    if (!sqgi_idx_is_task(v, 1)) return sq_throwerror(v, "reject: not a Task");
    if (sq_gettop(v) < 2) return sq_throwerror(v, "reject: expected value");
    sqgi_task_settle(v, 1, 2, SQTrue);
    sq_push(v, 1);
    return 1;
}

/* Register a then-waiter on `task_idx`. Either succ_idx or rej_idx may be 0,
 * meaning "no handler — propagate". The downstream task is settled with the
 * handler's return value, or rejected if the handler throws, or passed
 * through unchanged if no applicable handler was provided. */
static SQInteger sqgi_register_then(HSQUIRRELVM v, SQInteger task_idx,
                                   SQInteger succ_idx, SQInteger rej_idx,
                                   SQInteger down_idx)
{
    /* Either handler registration counts as "handled" for the upstream:
     * even .then(succ) without a rejection handler propagates rejection to
     * the downstream task, which is itself watched for unhandled errors. */
    SQBool err;
    HSQOBJECT value;
    if (sqgi_task_observe(v, task_idx, &err, &value)) {
        HSQUIRRELVM rv = sqgi_root_vm(v);
        SqgiThenJob *j = g_new0(SqgiThenJob, 1);
        j->parent_v = rv;
        j->is_error = err;
        sq_resetobject(&j->handler_succ);
        sq_resetobject(&j->handler_rej);
        sq_resetobject(&j->downstream);
        if (succ_idx > 0) {
            sq_getstackobj(v, succ_idx, &j->handler_succ);
            sq_addref(rv, &j->handler_succ);
        }
        if (rej_idx > 0) {
            sq_getstackobj(v, rej_idx, &j->handler_rej);
            sq_addref(rv, &j->handler_rej);
        }
        sq_getstackobj(v, down_idx, &j->downstream); sq_addref(rv, &j->downstream);
        j->value = value; sq_addref(rv, &j->value);
        sqgi_async_source_add(rv, g_idle_source_new(), sqgi_then_idle_cb,
                              &j->job, sqgi_then_destroy);
        return SQ_OK;
    }

    if (!sqgi_task_push_waiters(v, task_idx)) return SQ_ERROR;
    sq_newtableex(v, 4);
    sq_pushstring(v, "kind", -1); sq_pushstring(v, "then", -1); sq_rawset(v, -3);
    if (succ_idx > 0) {
        sq_pushstring(v, "succ", -1); sq_push(v, succ_idx); sq_rawset(v, -3);
    }
    if (rej_idx > 0) {
        sq_pushstring(v, "rej", -1); sq_push(v, rej_idx); sq_rawset(v, -3);
    }
    sq_pushstring(v, "down", -1); sq_push(v, down_idx); sq_rawset(v, -3);
    sq_arrayappend(v, -2);
    sq_pop(v, 1);
    return SQ_OK;
}

static SQInteger sq_fn_task_then_m(HSQUIRRELVM v)
{
    if (!sqgi_idx_is_task(v, 1)) return sq_throwerror(v, "then: not a Task");
    SQInteger top = sq_gettop(v);
    if (top < 2) return sq_throwerror(v, "then: expected handler");

    /* Optional second arg: rejection handler (Promise-style two-arg then). */
    SQBool has_rej = (top >= 3 &&
                      (sq_gettype(v, 3) == OT_CLOSURE ||
                       sq_gettype(v, 3) == OT_NATIVECLOSURE));

    sqgi_task_push_new(v);
    SQInteger down = sq_gettop(v);
    sqgi_register_then(v, 1, 2, has_rej ? 3 : 0, down);
    sq_push(v, down);
    return 1;
}

static SQInteger sq_fn_task_catch_m(HSQUIRRELVM v)
{
    if (!sqgi_idx_is_task(v, 1)) return sq_throwerror(v, "catch: not a Task");
    if (sq_gettop(v) < 2) return sq_throwerror(v, "catch: expected handler");

    sqgi_task_push_new(v);
    SQInteger down = sq_gettop(v);
    sqgi_register_then(v, 1, 0, 2, down);
    sq_push(v, down);
    return 1;
}

/* ── task.cancel(reason?) ────────────────────────────────────────────────── */

static SQInteger sq_fn_task_cancel_m(HSQUIRRELVM v)
{
    if (!sqgi_idx_is_task(v, 1)) return sq_throwerror(v, "cancel: not a Task");

    if (sqgi_task_done(v, 1)) { sq_push(v, 1); return 1; }

    /* If the task tracks a GLib source id, remove it. */
    SQInteger top = sq_gettop(v);
    sq_push(v, 1);
    sq_pushstring(v, "__source_id", -1);
    if (SQ_SUCCEEDED(sq_rawget(v, -2))) {
        SQInteger sid = 0;
        if (SQ_SUCCEEDED(sq_getinteger(v, -1, &sid)) && sid > 0) {
            g_source_remove((guint)sid);
        }
        sq_pop(v, 1);
    }
    /* If the task carries a Gio.Cancellable, cancel it. The wrapper is
     * stored as an opaque GObject pointer in __cancellable_ptr (userpointer)
     * so we don't depend on the GI binding being loaded here. */
    sq_pushstring(v, "__cancellable_ptr", -1);
    if (SQ_SUCCEEDED(sq_rawget(v, -2))) {
        SQUserPointer up = NULL;
        if (SQ_SUCCEEDED(sq_getuserpointer(v, -1, &up)) && up != NULL) {
            g_cancellable_cancel((GCancellable *)up);
        }
        sq_pop(v, 1);
    }
    sq_settop(v, top);

    /* Build cancellation error: { __cancelled = true, reason = <arg or null> } */
    sq_newtable(v);
    sq_pushstring(v, "__cancelled", -1); sq_pushbool(v, SQTrue); sq_rawset(v, -3);
    sq_pushstring(v, "reason", -1);
    if (sq_gettop(v) >= 3) sq_push(v, 2); else sq_pushnull(v);
    sq_rawset(v, -3);

    sqgi_task_settle(v, 1, -1, SQTrue);
    sq_pop(v, 1); /* pop error table */
    sq_push(v, 1);
    return 1;
}

static void sqgi_task_delegate_init(HSQUIRRELVM v)
{
    sq_pushregistrytable(v);
    sq_pushstring(v, TASK_DELEGATE_KEY, -1);
    sq_newtable(v);

    sq_pushstring(v, "resolve", -1);
    sq_newclosure(v, sq_fn_task_resolve_m, 0);
    sq_setnativeclosurename(v, -1, "Task.resolve");
    sq_newslot(v, -3, SQFalse);

    sq_pushstring(v, "reject", -1);
    sq_newclosure(v, sq_fn_task_reject_m, 0);
    sq_setnativeclosurename(v, -1, "Task.reject");
    sq_newslot(v, -3, SQFalse);

    sq_pushstring(v, "then", -1);
    sq_newclosure(v, sq_fn_task_then_m, 0);
    sq_setnativeclosurename(v, -1, "Task.then");
    sq_newslot(v, -3, SQFalse);

    sq_pushstring(v, "catch", -1);
    sq_newclosure(v, sq_fn_task_catch_m, 0);
    sq_setnativeclosurename(v, -1, "Task.catch");
    sq_newslot(v, -3, SQFalse);

    sq_pushstring(v, "cancel", -1);
    sq_newclosure(v, sq_fn_task_cancel_m, 0);
    sq_setnativeclosurename(v, -1, "Task.cancel");
    sq_newslot(v, -3, SQFalse);
    sqgi_task_init_fields(v);

    sq_rawset(v, -3);
    sq_pop(v, 1);
}

/* ── timeout_add / source_remove ────────────────────────────────────────── */

typedef struct {
    SqgiAsyncSource job;
    HSQUIRRELVM v;
    HSQOBJECT   fn;
} SqgiTimeoutData;

static gboolean sqgi_timeout_cb(gpointer user_data)
{
    SqgiTimeoutData *d = (SqgiTimeoutData *)user_data;
    HSQUIRRELVM v = d->v;

    sq_pushobject(v, d->fn);
    sq_pushroottable(v);
    SQRESULT res = sq_call(v, 1, SQTrue, SQTrue);

    gboolean keep = G_SOURCE_REMOVE;
    if (SQ_SUCCEEDED(res)) {
        SQBool b = SQFalse;
        if (sq_gettype(v, -1) == OT_BOOL) {
            sq_getbool(v, -1, &b);
            keep = b ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
        }
        sq_pop(v, 1);
    }
    sq_pop(v, 1);

    return keep;
}

static void sqgi_timeout_destroy(gpointer user_data)
{
    SqgiTimeoutData *d = (SqgiTimeoutData *)user_data;
    sq_release(d->v, &d->fn);
    g_free(d);
}

static SQInteger sq_fn_timeout_add(HSQUIRRELVM v)
{
    SQInteger ms;
    if (SQ_FAILED(sq_getinteger(v, 2, &ms))) return sq_throwerror(v, "timeout_add: expected integer ms");
    if (sq_gettype(v, 3) != OT_CLOSURE && sq_gettype(v, 3) != OT_NATIVECLOSURE)
        return sq_throwerror(v, "timeout_add: expected function");

    HSQUIRRELVM rv = sqgi_root_vm(v);
    SqgiTimeoutData *d = g_new0(SqgiTimeoutData, 1);
    d->v = rv;
    sq_resetobject(&d->fn);
    sq_getstackobj(v, 3, &d->fn);
    sq_addref(rv, &d->fn);

    guint id = sqgi_async_source_add(rv, g_timeout_source_new((guint)ms),
                                     sqgi_timeout_cb, &d->job, sqgi_timeout_destroy);
    sq_pushinteger(v, (SQInteger)id);
    return 1;
}

/* A GSocketSourceFunc receives the actual readiness mask. A generic
 * GSourceFunc trampoline only has a user data argument. */
typedef struct {
    SqgiAsyncSource job;
    HSQUIRRELVM v;
    HSQOBJECT fn;
    HSQOBJECT socket;
    GCancellable *cancel;
} SqgiSocketWatch;

static gboolean socket_watch_ready(GSocket *socket, GIOCondition condition, gpointer data)
{
    SqgiSocketWatch *watch = data;
    if (g_cancellable_is_cancelled(watch->cancel) || g_socket_is_closed(socket))
        return G_SOURCE_REMOVE;

    HSQUIRRELVM v = watch->v;
    SQInteger top = sq_gettop(v);
    sq_pushobject(v, watch->fn);
    sq_pushroottable(v);
    sq_pushobject(v, watch->socket);
    sq_pushinteger(v, condition);
    SQBool keep = SQFalse;
    if (SQ_SUCCEEDED(sq_call(v, 3, SQTrue, SQTrue)) && sq_gettype(v, -1) == OT_BOOL)
        sq_getbool(v, -1, &keep);
    sq_settop(v, top);
    return keep && !g_socket_is_closed(socket) && !g_cancellable_is_cancelled(watch->cancel);
}

static void socket_watch_destroy(gpointer data)
{
    SqgiSocketWatch *watch = data;
    sq_release(watch->v, &watch->fn);
    sq_release(watch->v, &watch->socket);
    g_clear_object(&watch->cancel);
    g_free(watch);
}

static SQInteger sq_fn_socket_add_watch(HSQUIRRELVM v)
{
    SQInteger argc = sq_gettop(v), mask;
    if (argc < 4 || argc > 5)
        return sq_throwerror(v, "socket_add_watch: expected socket, condition, callback and optional cancellable");
    GObject *obj = sqgi_gi_object_get_instance(v, 2);
    if (!G_IS_SOCKET(obj) || g_socket_is_closed(G_SOCKET(obj)))
        return sq_throwerror(v, "socket_add_watch: expected an open Gio.Socket");
    if (sq_gettype(v, 3) != OT_INTEGER || SQ_FAILED(sq_getinteger(v, 3, &mask)) ||
        mask <= 0 || (mask & ~(G_IO_IN | G_IO_OUT | G_IO_PRI | G_IO_ERR | G_IO_HUP | G_IO_NVAL)))
        return sq_throwerror(v, "socket_add_watch: expected GLib.IOCondition flags");
    if (sq_gettype(v, 4) != OT_CLOSURE && sq_gettype(v, 4) != OT_NATIVECLOSURE)
        return sq_throwerror(v, "socket_add_watch: expected a function");

    GCancellable *cancel = NULL;
    if (argc == 5 && sq_gettype(v, 5) != OT_NULL) {
        GObject *token = sqgi_gi_object_get_instance(v, 5);
        if (!G_IS_CANCELLABLE(token))
            return sq_throwerror(v, "socket_add_watch: expected a Gio.Cancellable or null");
        cancel = G_CANCELLABLE(token);
    }

    SqgiSocketWatch *watch = g_new0(SqgiSocketWatch, 1);
    watch->v = sqgi_root_vm(v);
    sq_getstackobj(v, 2, &watch->socket);
    sq_getstackobj(v, 4, &watch->fn);
    sq_addref(watch->v, &watch->socket);
    sq_addref(watch->v, &watch->fn);
    if (cancel) watch->cancel = g_object_ref(cancel);
    GSource *source = g_socket_create_source(G_SOCKET(obj), (GIOCondition)mask, cancel);
    guint id = sqgi_async_source_add(watch->v, source, G_SOURCE_FUNC(socket_watch_ready),
                                     &watch->job, socket_watch_destroy);
    sq_pushinteger(v, id);
    return 1;
}

static SQInteger sq_fn_source_remove(HSQUIRRELVM v)
{
    SQInteger id;
    if (SQ_FAILED(sq_getinteger(v, 2, &id))) return sq_throwerror(v, "source_remove: expected integer id");
    gboolean removed = g_source_remove((guint)id);
    sq_pushbool(v, removed ? SQTrue : SQFalse);
    return 1;
}

/* ── sqgi.sleep(ms) → Task ────────────────────────────────────────────────── */

typedef struct {
    SqgiAsyncSource job;
    HSQUIRRELVM v;
    HSQOBJECT   task_ref;
    gint64      start_us;
} SqgiSleepData;

static gboolean sqgi_sleep_cb(gpointer user_data)
{
    SqgiSleepData *d = (SqgiSleepData *)user_data;
    gint64 elapsed_us = g_get_monotonic_time() - d->start_us;

    sq_pushobject(d->v, d->task_ref);
    sq_pushinteger(d->v, (SQInteger)(elapsed_us / 1000));
    sqgi_task_settle(d->v, -2, -1, SQFalse);
    sq_pop(d->v, 2);
    return G_SOURCE_REMOVE;
}

static void sqgi_sleep_destroy(gpointer user_data)
{
    SqgiSleepData *d = (SqgiSleepData *)user_data;
    sq_release(d->v, &d->task_ref);
    g_free(d);
}

static SQInteger sq_fn_sleep(HSQUIRRELVM v)
{
    SQInteger ms;
    if (SQ_FAILED(sq_getinteger(v, 2, &ms))) return sq_throwerror(v, "sleep: expected integer ms");

    sqgi_task_push_new(v);

    HSQUIRRELVM rv = sqgi_root_vm(v);
    SqgiSleepData *d = g_new0(SqgiSleepData, 1);
    d->v = rv;
    d->start_us = g_get_monotonic_time();
    sq_resetobject(&d->task_ref);
    sq_getstackobj(v, -1, &d->task_ref);
    sq_addref(rv, &d->task_ref);

    guint sid = sqgi_async_source_add(rv, g_timeout_source_new((guint)ms),
                                      sqgi_sleep_cb, &d->job, sqgi_sleep_destroy);

    /* Record source id so task.cancel() can remove it. */
    sq_pushstring(v, "__source_id", -1);
    sq_pushinteger(v, (SQInteger)sid);
    sq_rawset(v, -3);

    return 1;
}

/* ── __await ─────────────────────────────────────────────────────────────── */

typedef struct {
    SqgiAsyncSource job;
    HSQUIRRELVM v;
    HSQOBJECT   thread_ref;
    gint64      start_us;
} SqgiAwaitTimeoutData;

static void sqgi_await_timeout_destroy(gpointer user_data)
{
    SqgiAwaitTimeoutData *d = user_data;
    sq_release(d->v, &d->thread_ref);
    g_free(d);
}

static gboolean sqgi_await_timeout_cb(gpointer user_data)
{
    SqgiAwaitTimeoutData *d = (SqgiAwaitTimeoutData *)user_data;
    HSQUIRRELVM coro = sqgi_obj_thread(&d->thread_ref);

    if (coro && sq_getvmstate(coro) == SQ_VMSTATE_SUSPENDED) {
        gint64 elapsed_us = g_get_monotonic_time() - d->start_us;
        sq_pushinteger(coro, (SQInteger)(elapsed_us / 1000));
        SQRESULT wr = sq_wakeupvm(coro, SQTrue, SQTrue, SQFalse, SQFalse);
        if (SQ_FAILED(wr)) {
            SqgiAsyncBinding *b = sqgi_async_binding_get(coro);
            if (b) {
                sq_getlasterror(coro);
                HSQOBJECT err; sq_resetobject(&err);
                sq_getstackobj(coro, -1, &err);
                sq_pop(coro, 1);

                HSQUIRRELVM parent = b->parent_v;
                sq_pushobject(parent, b->task_ref);
                sq_pushobject(parent, err);
                sqgi_task_settle(parent, -2, -1, SQTrue);
                sq_pop(parent, 2);

                sqgi_async_binding_free(b);
            }
        } else {
            sqgi_async_finish_wakeup(coro);
        }
    }

    return G_SOURCE_REMOVE;
}

static SQInteger sqgi_suspend_for_timeout(HSQUIRRELVM v, SQInteger ms)
{
    HSQUIRRELVM rv = sqgi_root_vm(v);
    SqgiAwaitTimeoutData *d = g_new0(SqgiAwaitTimeoutData, 1);
    d->v = rv;
    d->start_us = g_get_monotonic_time();

    sq_resetobject(&d->thread_ref);
    sq_pushthread(v, v);
    sq_getstackobj(v, -1, &d->thread_ref);
    sq_addref(rv, &d->thread_ref);
    sq_pop(v, 1);

    sqgi_async_source_add(rv, g_timeout_source_new((guint)ms),
                          sqgi_await_timeout_cb, &d->job, sqgi_await_timeout_destroy);
    return sq_suspendvm(v);
}

static SQInteger sqgi_suspend_for_task(HSQUIRRELVM v, SQInteger task_idx)
{
    /* SQVM::Suspend validates the stack. Only returning its flag from the
     * native closure suspends execution. Check before observing the Task
     * so an invalid call never handles a rejection or leaves a waiter. */
    SQRESULT status = sq_suspendvm(v);
    if (status == SQ_ERROR) return status;

    /* await rethrows on rejection, so an awaited task counts as handled. */
    SQBool err;
    HSQOBJECT result;
    if (sqgi_task_observe(v, task_idx, &err, &result)) {
        sq_pushobject(v, result);
        return err ? sq_throwobject(v) : 1;
    }

    if (!sqgi_task_append_await(v, task_idx))
        return sq_throwerror(v, "await: bad task");
    return status;
}

/* A synchronous helper can borrow an async caller's stack. Never park the
 * root VM or a user-managed newthread, even if called during a nested loop. */
static SQInteger sq_fn_wait(HSQUIRRELVM v)
{
    if (sq_gettop(v) != 2 || !sqgi_idx_is_task(v, 2))
        return sq_throwerror(v, "sqgi.wait: expected one Task");
    if (!sqgi_async_managed(v))
        return sq_throwerror(v, "sqgi.wait: requires an async caller");
    return sqgi_suspend_for_task(v, 2);
}

static SQInteger sq_fn___await(HSQUIRRELVM v)
{
    SQObjectType t = sq_gettype(v, 2);
    if (t == OT_INTEGER) {
        SQInteger ms; sq_getinteger(v, 2, &ms);
        return sqgi_suspend_for_timeout(v, ms);
    }
    if (sqgi_idx_is_task(v, 2)) {
        return sqgi_suspend_for_task(v, 2);
    }
    /* Non-thenable: pass through. */
    sq_push(v, 2);
    return 1;
}

/* ── Async function wrapper ─────────────────────────────────────────────── */

static void sqgi_async_check_complete(HSQUIRRELVM thread_v)
{
    if (sq_getvmstate(thread_v) != SQ_VMSTATE_IDLE) return;

    SqgiAsyncBinding *b = sqgi_async_binding_get(thread_v);
    if (!b) return;

    HSQUIRRELVM v = b->parent_v;
    HSQOBJECT ret; sq_resetobject(&ret);
    sq_getstackobj(thread_v, -1, &ret);

    sq_pushobject(v, b->task_ref);
    sq_pushobject(v, ret);
    sqgi_task_settle(v, -2, -1, SQFalse);
    sq_pop(v, 2);

    sqgi_async_binding_free(b);
}

static void sqgi_async_finish_wakeup(HSQUIRRELVM thread_v)
{
    /* With retval = SQTrue, sq_wakeupvm always pushes Execute's return object.
     * It is the async body's final result when the thread becomes idle, but is
     * only a temporary value when execution immediately suspends at another
     * await. Keeping those temporary values grows _top once per wake and
     * eventually makes SQVM::Push write past the thread's fixed-size stack. */
    if (sq_getvmstate(thread_v) == SQ_VMSTATE_SUSPENDED) {
        sq_pop(thread_v, 1);
        return;
    }

    sqgi_async_check_complete(thread_v);
}

static SQInteger sq_fn___async_run(HSQUIRRELVM v)
{
    /* Stack layout (1-indexed): [this, ...user_args, INNER_CLOSURE (free var)].
     * sq_gettop returns the last slot, which holds the free var. */
    SQInteger total_top = sq_gettop(v);
    SQInteger inner_idx = total_top;
    SQInteger nuser_args = total_top - 2; /* exclude 'this' and free var */
    if (nuser_args < 0) nuser_args = 0;

    HSQOBJECT inner; sq_resetobject(&inner);
    sq_getstackobj(v, inner_idx, &inner);

    HSQOBJECT this_obj; sq_resetobject(&this_obj);
    sq_getstackobj(v, 1, &this_obj);

    /* Create Task. Leave it on the stack so it stays alive until we return. */
    sqgi_task_push_new(v);
    HSQOBJECT task_obj; sq_resetobject(&task_obj);
    sq_getstackobj(v, -1, &task_obj);

    /* Create thread (also leaves it on stack with a stack-held ref). */
    HSQUIRRELVM child = sq_newthread(v, MAX(1024, nuser_args + 2));
    if (!child) return sq_throwerror(v, "__async_run: failed to create thread");
    HSQOBJECT thread_obj; sq_resetobject(&thread_obj);
    sq_getstackobj(v, -1, &thread_obj);

    /* Push closure + this + user args on the child. */
    sq_pushobject(child, inner);
    sq_pushobject(child, this_obj);
    for (SQInteger i = 0; i < nuser_args; i++) {
        HSQOBJECT a; sq_resetobject(&a);
        sq_getstackobj(v, 2 + i, &a);
        sq_pushobject(child, a);
    }

    SqgiAsyncState *state = sqgi_async_state(v);
    HSQUIRRELVM previous = state->starting;
    state->starting = child;
    SQRESULT cr = sq_call(child, 1 + nuser_args, SQTrue, SQFalse);
    state->starting = previous;

    /* Until the first suspension the caller's stack roots both objects.
     * Only a suspended thread needs a binding for later wakeups. */
    if (SQ_SUCCEEDED(cr) && sq_getvmstate(child) == SQ_VMSTATE_SUSPENDED) {
        HSQUIRRELVM rv = sqgi_root_vm(v);
        SqgiAsyncBinding *b = g_new0(SqgiAsyncBinding, 1);
        b->parent_v   = rv;
        b->thread_ref = thread_obj;
        b->task_ref   = task_obj;
        sq_addref(rv, &b->thread_ref);
        sq_addref(rv, &b->task_ref);
        sqgi_async_binding_install(child, b);
    } else {
        HSQOBJECT result;
        if (SQ_FAILED(cr)) sq_getlasterror(child);
        sq_getstackobj(child, -1, &result);
        sq_pushobject(v, result);
        sqgi_task_settle(v, -3, -1, SQ_FAILED(cr));
        sq_pop(v, 1);
    }

    /* A suspended thread is now retained by its binding. */
    sq_pop(v, 1);
    /* Task is now at the top of stack — that's our return value. */
    return 1;
}

static SQInteger sq_fn_shared_async_run(HSQUIRRELVM v)
{
    if (sqgi_async_managed(v)) {
        SQInteger result = sqgi_try_inline_async(v, sq_fn___await);
        if (result != SQ_OK) return result;
    }
    return sq_fn___async_run(v);
}

static SQInteger sq_fn_inline_async(HSQUIRRELVM v)
{
    return sqgi_copy_async_wrapper(v, sq_fn___async_run, sq_fn_shared_async_run);
}

static SQInteger sq_fn___make_async(HSQUIRRELVM v)
{
    if (sq_gettype(v, 2) != OT_CLOSURE && sq_gettype(v, 2) != OT_NATIVECLOSURE)
        return sq_throwerror(v, "__make_async: expected function");

    sq_push(v, 2);                              /* push inner_fn to capture */
    sq_newclosure(v, sq_fn___async_run, 1);     /* capture as free var 0 */
    sq_setnativeclosurename(v, -1, "<async>");
    return 1;
}

/* GAsyncReadyCallback supplies (source, result). Capture the receiver, finish
 * method name and task in a single closure. Look up finish at completion,
 * including after cancellation, just as the general wrapper does. */
SQInteger sqgi_task_ready(HSQUIRRELVM v)
{
    /* [this, source, result, receiver, finish name, task] */
    sq_push(v, 5);
    SQRESULT status = sq_get(v, 4);
    if (SQ_SUCCEEDED(status)) {
        sq_push(v, 4);
        sq_push(v, 3);
        status = sq_call(v, 2, SQTrue, SQFalse);
    }
    if (SQ_FAILED(status)) sq_getlasterror(v);
    sqgi_task_settle(v, 6, -1, SQ_FAILED(status));
    return 0;
}

/* Push a task and its cancellable wrapper. The wrapper owns the reference. */
static GCancellable *sqgi_push_cancellable_task(HSQUIRRELVM v)
{
    /* Seven standard task fields and two cancellable fields. */
    sqgi_task_create(v, 16);
    SQInteger task = sq_gettop(v);
    GCancellable *cancel = g_cancellable_new();
    sqgi_gi_object_push_instance(v, G_OBJECT(cancel));
    if (sq_gettype(v, -1) != OT_INSTANCE) {
        g_object_unref(cancel);
        sq_settop(v, task - 1);
        return NULL;
    }
    sqgi_task_attach_cancellable(v, task, task + 1, cancel);
    return cancel;
}

/* [this, receiver, raw name, finish name, vargv]. The regular GI trampoline
 * still checks and marshals every input and owns the one-shot callback.
 * A null result requests the general wrapper before starting any operation. */
static SQInteger sqgi_try_task(HSQUIRRELVM v)
{
    if (sq_gettop(v) != 5 || sq_gettype(v, 2) != OT_INSTANCE ||
        sq_gettype(v, 3) != OT_STRING || sq_gettype(v, 4) != OT_STRING ||
        sq_gettype(v, 5) != OT_ARRAY) return 0;
    SQInteger n = sq_getsize(v, 5);
    sq_push(v, 3);
    if (SQ_FAILED(sq_rawget(v, 2)) || !sqgi_gi_is_task_method(v, -1, n))
        return 0;
    /* Keep the task, wrapper, arguments and captures within the VM's
     * 15 spare stack slots. Larger signatures use the general wrapper. */
    if (n > 6) return 0;
    if (!sqgi_push_cancellable_task(v)) return 0;
    SQInteger task = sq_gettop(v) - 1;
    sq_push(v, task - 1); /* raw GI method */
    sq_push(v, 2);
    sqgi_push_task_args(v, 5);
    sq_push(v, task + 1);
    sq_push(v, task);
    sq_push(v, 4);
    sq_push(v, 2);
    sq_newclosure(v, sqgi_task_ready, 3);
    if (SQ_FAILED(sq_call(v, n + 3, SQFalse, SQFalse))) return SQ_ERROR;
    sq_settop(v, task);
    return 1;
}

/* Pollable streams need storage only during the readiness callback.
 * Large reads and GIO async operations keep their own buffer. GIO can
 * still be writing to it after cancellation or VM teardown. */
#define SQGI_READ_BUFFER_SIZE (64 * 1024)
typedef struct {
    SqgiAsyncSource job;
    HSQUIRRELVM root;
    HSQOBJECT task;
    GCancellable *cancel;
    GInputStream *pending;
    gsize count;
    char bytes[];
} SqgiRead;

static void read_free(gpointer data)
{
    SqgiRead *r = data;
    if (r->pending) {
        g_input_stream_clear_pending(r->pending);
        g_object_unref(r->pending);
    }
    if (r->root) sq_release(r->root, &r->task);
    g_object_unref(r->cancel);
    g_free(r);
}

static void read_settle(SqgiRead *r, const char *bytes, gssize n, GError *error)
{
    HSQUIRRELVM v = r->root;
    SQInteger top = sq_gettop(v);
    sq_pushobject(v, r->task);
    gboolean invalid = n < 0 || (gsize)n > r->count;
    if (error) sqgi_gerror_push(v, error);
    else if (invalid) sq_pushstring(v, "read_string_async: invalid read count", -1);
    else sq_pushstring(v, bytes, n);
    sqgi_task_settle(v, -2, -1, error != NULL || invalid);
    sq_settop(v, top);
}

static gboolean read_ready(GObject *stream, gpointer data)
{
    SqgiRead *r = data;
    GError *error = NULL;
    SqgiAsyncState *state = sqgi_async_state(r->root);
    char *bytes = r->bytes;
    if (r->count <= SQGI_READ_BUFFER_SIZE) {
        /* A nested main loop can dispatch a second read. Lend the buffer
         * exclusively until sq_pushstring has copied the result. */
        bytes = g_steal_pointer(&state->read_buffer);
        if (!bytes) bytes = g_try_malloc(SQGI_READ_BUFFER_SIZE);
        if (!bytes) {
            error = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                                        "read_string_async: cannot allocate buffer");
            read_settle(r, NULL, -1, error);
            g_error_free(error);
            return G_SOURCE_REMOVE;
        }
    }
    gssize n = g_pollable_input_stream_read_nonblocking(G_POLLABLE_INPUT_STREAM(stream),
                                                       bytes, r->count, r->cancel, &error);
    gboolean retry = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
    if (!retry) read_settle(r, bytes, n, error);
    g_clear_error(&error);
    if (r->count <= SQGI_READ_BUFFER_SIZE) {
        if (state->read_buffer) g_free(bytes);
        else state->read_buffer = bytes;
    }
    return retry ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

/* The GIO callback must still call finish and free the buffer after the
 * owning VM has gone away. Detach the VM before requesting cancellation. */
static void read_detach(gpointer data)
{
    SqgiRead *r = data;
    HSQUIRRELVM v = r->root;
    HSQOBJECT task = r->task;
    GCancellable *cancel = g_object_ref(r->cancel);
    r->root = NULL;
    sq_release(v, &task);
    g_cancellable_cancel(cancel);
    g_object_unref(cancel);
}

static void read_finished(GObject *stream, GAsyncResult *result, gpointer data)
{
    SqgiRead *r = data;
    GError *error = NULL;
    gssize n = g_input_stream_read_finish(G_INPUT_STREAM(stream), result, &error);
    if (r->root) {
        sqgi_async_unlink(&r->job);
        read_settle(r, r->bytes, n, error);
    }
    g_clear_error(&error);
    read_free(r);
}

SQInteger sqgi_async_read_string(HSQUIRRELVM v, GInputStream *stream, gsize count, gint priority)
{
    if (count > G_MAXSSIZE - sizeof(SqgiRead))
        return sq_throwerror(v, "read_string_async: buffer too large");
    /* Memory streams already complete without polling. Let GIO handle
     * private contexts and report closed or busy streams as usual. */
    gboolean use_source = !g_main_context_get_thread_default() && !G_IS_MEMORY_INPUT_STREAM(stream) &&
        G_IS_POLLABLE_INPUT_STREAM(stream) &&
        g_pollable_input_stream_can_poll(G_POLLABLE_INPUT_STREAM(stream)) &&
        g_input_stream_set_pending(stream, NULL);
    gsize extra = use_source && count <= SQGI_READ_BUFFER_SIZE ? 0 : count;
    SqgiRead *r = g_try_malloc(sizeof(*r) + extra);
    if (!r) {
        if (use_source) g_input_stream_clear_pending(stream);
        return sq_throwerror(v, "read_string_async: cannot allocate buffer");
    }
    r->count = count;
    r->root = sqgi_root_vm(v);
    r->cancel = sqgi_push_cancellable_task(v);
    if (!r->cancel) {
        if (use_source) g_input_stream_clear_pending(stream);
        g_free(r);
        return sq_throwerror(v, "read_string_async: cannot wrap cancellable");
    }
    r->pending = use_source ? g_object_ref(stream) : NULL;
    g_object_ref(r->cancel);
    sq_poptop(v);
    sq_getstackobj(v, -1, &r->task);
    sq_addref(r->root, &r->task);

    if (use_source) {
        GSource *source = g_pollable_input_stream_create_source(G_POLLABLE_INPUT_STREAM(stream),
                                                               r->cancel);
        g_source_set_priority(source, priority);
        sqgi_async_source_add(v, source, G_SOURCE_FUNC(read_ready), &r->job, read_free);
    } else {
        sqgi_async_track(v, NULL, &r->job, read_detach);
        g_input_stream_read_async(stream, r->bytes, count, priority, r->cancel, read_finished, r);
    }
    return 1;
}

/* sqgi.__task_attach_cancellable(task, cancellable_instance)
 *
 * Wires a Gio.Cancellable into a Task so that task.cancel() calls
 * g_cancellable_cancel() on it. Used by sqgi.gio_async (Squirrel bootstrap)
 * to thread cancellation through GIO async calls.
 *
 * Stores both:
 *   __cancellable_ptr  — raw GObject* (userpointer) for the fast-cancel
 *                        path in sq_fn_task_cancel_m
 *   __cancellable      — the Squirrel wrapper instance, to keep the
 *                        GObject alive for the duration of the task
 */
static SQInteger sq_fn___task_attach_cancellable(HSQUIRRELVM v)
{
    if (sq_gettop(v) < 3)
        return sq_throwerror(v, "__task_attach_cancellable: expected (task, cancellable)");
    if (!sqgi_idx_is_task(v, 2))
        return sq_throwerror(v, "__task_attach_cancellable: arg 1 not a Task");

    SQUserPointer up = NULL;
    if (sq_gettype(v, 3) != OT_INSTANCE ||
        SQ_FAILED(sq_getinstanceup(v, 3, &up, NULL, SQFalse)) ||
        up == NULL)
    {
        return sq_throwerror(v, "__task_attach_cancellable: arg 2 not a GObject instance");
    }
    if (!G_IS_CANCELLABLE(up)) {
        return sq_throwerror(v, "__task_attach_cancellable: arg 2 is not a Gio.Cancellable");
    }

    sqgi_task_attach_cancellable(v, 2, 3, up);
    return 0;
}

/* ── Registration ────────────────────────────────────────────────────────── */

static void reg_fn(HSQUIRRELVM v, const SQChar *name, SQFUNCTION fn)
{
    sq_pushstring(v, name, -1);
    sq_newclosure(v, fn, 0);
    sq_setnativeclosurename(v, -1, name);
    sq_newslot(v, -3, SQFalse);
}

/* sqgi.bytes_to_array(buf) → array of integers (0..255)
 *
 * Inverse of bytes_from_array. Mostly useful when a script wants to inspect
 * or mutate individual bytes — SQGI's normal GI marshaller keeps byte
 * buffers as Squirrel strings for performance (see src/sqgi_gi.c). Accepts
 * either a string or an existing integer-array (pass-through). */
static SQInteger sq_fn_bytes_to_array(HSQUIRRELVM v)
{
    if (sq_gettop(v) < 2) return sq_throwerror(v, "bytes_to_array: missing argument");
    SQObjectType t = sq_gettype(v, 2);
    if (t == OT_ARRAY) { sq_push(v, 2); return 1; }
    if (t != OT_STRING) return sq_throwerror(v, "bytes_to_array: expected string");
    const SQChar *s = NULL;
    if (SQ_FAILED(sq_getstring(v, 2, &s))) return SQ_ERROR;
    SQInteger n = sq_getsize(v, 2);
    sq_newarray(v, 0);
    for (SQInteger i = 0; i < n; i++) {
        sq_pushinteger(v, (SQInteger)(unsigned char)s[i]);
        sq_arrayappend(v, -2);
    }
    return 1;
}

/* sqgi.bytes_from_array(arr) → byte-string
 *
 * Builds an 8-bit-clean Squirrel string from an array of integers in
 * [0,255]. Values outside that range are truncated to their low 8 bits.
 * Accepts a string for pass-through symmetry. */
static SQInteger sq_fn_bytes_from_array(HSQUIRRELVM v)
{
    if (sq_gettop(v) < 2) return sq_throwerror(v, "bytes_from_array: missing argument");
    SQObjectType t = sq_gettype(v, 2);
    if (t == OT_STRING) { sq_push(v, 2); return 1; }
    if (t != OT_ARRAY) return sq_throwerror(v, "bytes_from_array: expected array");
    SQInteger n = sq_getsize(v, 2);
    if (n < 0) return sq_throwerror(v, "bytes_from_array: bad array size");
    char *buf = (char *)g_malloc((gsize)(n > 0 ? n : 1));
    for (SQInteger i = 0; i < n; i++) {
        sq_pushinteger(v, i);
        if (SQ_FAILED(sq_get(v, 2))) { g_free(buf); return SQ_ERROR; }
        SQInteger iv = 0;
        if (SQ_FAILED(sq_getinteger(v, -1, &iv))) {
            sq_pop(v, 1);
            g_free(buf);
            return sq_throwerror(v, "bytes_from_array: non-integer element");
        }
        sq_pop(v, 1);
        buf[i] = (char)(unsigned char)(iv & 0xFF);
    }
    sq_pushstring(v, buf, n);
    g_free(buf);
    return 1;
}

void sqgi_async_register(HSQUIRRELVM v)
{
    SqgiAsyncState *state = g_new0(SqgiAsyncState, 1);
    state->bindings = g_hash_table_new(g_direct_hash, g_direct_equal);
    sqgi_vm_set_async_state(v, state);
    sqgi_task_delegate_init(v);

    sq_pushroottable(v);
    sq_pushstring(v, "sqgi", -1);
    sq_newtable(v);

    reg_fn(v, "timeout_add",    sq_fn_timeout_add);
    reg_fn(v, "socket_add_watch", sq_fn_socket_add_watch);
    reg_fn(v, "source_remove",  sq_fn_source_remove);
    reg_fn(v, "sleep",          sq_fn_sleep);
    reg_fn(v, "Task",           sq_fn_task_new);
    reg_fn(v, "wait",           sq_fn_wait);
    reg_fn(v, "inline_async",   sq_fn_inline_async);
    reg_fn(v, "__await",        sq_fn___await);
    reg_fn(v, "__make_async",   sq_fn___make_async);
    reg_fn(v, "__plain_task_args", sqgi_plain_task_args);
    reg_fn(v, "__try_task",      sqgi_try_task);
    reg_fn(v, "__task_attach_cancellable", sq_fn___task_attach_cancellable);
    reg_fn(v, "bytes_to_array",   sq_fn_bytes_to_array);
    reg_fn(v, "bytes_from_array", sq_fn_bytes_from_array);

    sq_newslot(v, -3, SQFalse);
    sq_pop(v, 1);

    /* Bootstrap pure-Squirrel helpers (Promise.all / Promise.race style). */
    static const char k_bootstrap[] =
        "sqgi.all <- function(tasks) {\n"
        "  local agg = sqgi.Task()\n"
        "  local n = tasks.len()\n"
        "  if (n == 0) { agg.resolve([]); return agg }\n"
        "  local results = array(n, null)\n"
        "  local remaining = n\n"
        "  for (local i = 0; i < n; i++) {\n"
        "    local idx = i\n"
        "    local t = tasks[i]\n"
        "    if (typeof t != \"table\" || !(\"__sqgi_task\" in t)) {\n"
        "      results[idx] = t\n"
        "      remaining--\n"
        "      if (remaining == 0) agg.resolve(results)\n"
        "      continue\n"
        "    }\n"
        "    t.then(function(v) {\n"
        "        results[idx] = v\n"
        "        remaining--\n"
        "        if (remaining == 0) agg.resolve(results)\n"
        "    }).catch(function(e) { agg.reject(e) })\n"
        "  }\n"
        "  return agg\n"
        "}\n"
        "sqgi.race <- function(tasks) {\n"
        "  local agg = sqgi.Task()\n"
        "  foreach (t in tasks) {\n"
        "    if (typeof t != \"table\" || !(\"__sqgi_task\" in t)) {\n"
        "      agg.resolve(t)\n"
        "      return agg\n"
        "    }\n"
        "    t.then(function(v) { agg.resolve(v) })\n"
        "     .catch(function(e) { agg.reject(e) })\n"
        "  }\n"
        "  return agg\n"
        "}\n"
        /* sqgi.gio_async(initiator, finisher) — wrap a GIO _async/_finish pair
         * as an awaitable Task whose cancel() propagates through a GCancellable.
         *
         *   initiator(cancellable, ready_cb)  invokes the *_async call
         *   finisher(async_result)            calls *_finish, returns value
         *
         * Example:
         *   local Gio = import(\"Gio\")
         *   local f = Gio.File.new_for_path(path)
         *   local stream = await sqgi.gio_async(
         *     @(c, cb) f.read_async(0, c, cb),
         *     @(res) f.read_finish(res))
         */
        "sqgi.gio_async <- function(initiator, finisher) {\n"
        "  local root = ::getroottable()\n"
        "  if (!(\"Gio\" in root)) ::import(\"Gio\")\n"
        "  local Gio = root[\"Gio\"]\n"
        "  local task = sqgi.Task()\n"
        "  local cancellable = sqgi.new_object(Gio.Cancellable, {})\n"
        "  sqgi.__task_attach_cancellable(task, cancellable)\n"
        "  local ready = function(source, async_result) {\n"
        "    try {\n"
        "      local value = finisher(async_result)\n"
        "      if (!task.__done) task.resolve(value)\n"
        "    } catch (e) {\n"
        "      if (!task.__done) task.reject(e)\n"
        "    }\n"
        "  }\n"
        "  initiator(cancellable, ready)\n"
        "  return task\n"
        "}\n"
        /* sqgi.__find_async_pairs(klass) — return an array of base names for
         * which both `<bn>_async` and `<bn>_finish` exist on klass (including
         * inherited slots; Squirrel-side foreach walks the inheritance chain
         * whereas C sq_next only sees own slots). */
        "sqgi.__find_async_pairs <- function(klass) {\n"
        "  local seen = {}\n"
        "  foreach (k, dummy in klass) {\n"
        "    if (typeof(k) != \"string\") continue\n"
        "    local L = k.len()\n"
        "    if (L <= 6) continue\n"
        "    if (k.slice(L - 6) != \"_async\") continue\n"
        "    local bn = k.slice(0, L - 6)\n"
        "    if (!((bn + \"_finish\") in klass)) continue\n"
        "    seen[bn] <- true\n"
        "  }\n"
        "  local out = []\n"
        "  foreach (bn, dummy in seen) out.append(bn)\n"
        "  return out\n"
        "}\n"
        /* sqgi.__make_async_wrapper(bn) — return a closure that, when invoked
         * as a method (this = instance), calls `<bn>_async_raw(...args, c, cb)`
         * on the instance and returns an awaitable Task whose resolved value
         * is `<bn>_finish(res)`. The C side (sqgi_install_async_wrappers in
         * sqgi_gi_object.c) preserves the raw GI method as `<bn>_async_raw`
         * and overrides `<bn>_async` with this wrapper, so user code can
         * write `await obj.foo_async(args)` without the two-lambda dance and
         * without args being shifted into the cancellable/callback slots.
         *
         * IMPORTANT: when the wrapper runs, `this` is the GObject instance
         * whose `_get` metamethod is `gobject_get`. Squirrel's identifier
         * resolution first searches `this` for free names — so an unqualified
         * `sqgi` or `foreach` literal would trigger `gobject_get` and throw
         * "property not found" before we get a chance to do anything. All
         * globals therefore use the explicit `::` root prefix. */
        "local plainTaskArgs = delete sqgi.__plain_task_args\n"
        "local tryTask = delete sqgi.__try_task\n"
        "local standardGioAsync = sqgi.gio_async\n"
        "local standardTask = sqgi.Task\n"
        "sqgi.__make_async_wrapper <- function(bn, no_cancellable = false) {\n"
        "  local raw = bn + \"_async_raw\"\n"
        "  local fn  = bn + \"_finish\"\n"
        "  return function(...) {\n"
        "    local self = this\n"
        "    local args = vargv\n"
        /* Pass-through to raw GI form when the caller is using the native
         * callback shape: …, cancellable, callback[, user_data]. Detect by
         * looking for a closure in the trailing two slots — this catches both
         * `obj.foo_async(arg, c, cb)` and `obj.foo_async(arg, c, cb, ud)`.
         * Without this, code inside signal handlers (where you can't `await`)
         * has no way to use the native API, and existing GI scripts break
         * the moment the wrapper is installed. */
        "    local plain = plainTaskArgs(args)\n"
        "    if (!plain) {\n"
        "      local n = args.len()\n"
        "      if ((n >= 1 && typeof(args[n-1]) == \"function\") ||\n"
        "          (n >= 2 && typeof(args[n-2]) == \"function\")) {\n"
        "        local call_args = [self]\n"
        "        foreach (a in args) call_args.append(a)\n"
        "        return self[raw].acall(call_args)\n"
        "      }\n"
        "    }\n"
        /* If the caller passed an explicit trailing cancellable (the natural
         * GI shape: `foo_async(..., cancellable)`), strip it and let
         * sqgi.gio_async manage its own cancellable so `task.cancel()` keeps
         * working. A trailing `null` is the same idiom — drop it too. This
         * makes `await f.load_contents_async(null)` work even though the
         * wrapper appends its own cancellable+callback slots. */
        "    local root = ::getroottable()\n"
        "    if (!(\"Gio\" in root)) ::import(\"Gio\")\n"
        "    local Gio = root[\"Gio\"]\n"
        "    if (!plain) {\n"
        "      local n = args.len()\n"
        "      local tail = args[n-1]\n"
        "      if (tail == null || (typeof(tail) == \"instance\" &&\n"
        "                           tail instanceof Gio.Cancellable)) {\n"
        "        local trimmed = []\n"
        "        for (local i = 0; i < n - 1; i++) trimmed.append(args[i])\n"
        "        args = trimmed\n"
        "      }\n"
        "    }\n"
        "    if (!no_cancellable && ::sqgi.gio_async == standardGioAsync && ::sqgi.Task == standardTask) {\n"
        "      local task = tryTask(self, raw, fn, args)\n"
        "      if (task != null) return task\n"
        "    }\n"
        "    return ::sqgi.gio_async(\n"
        "      function(c, cb) {\n"
        "        local call_args = [self]\n"
        "        foreach (a in args) call_args.append(a)\n"
        "        if (!no_cancellable) call_args.append(c)\n"
        "        call_args.append(cb)\n"
        "        if (no_cancellable) {\n"
        "          self[raw].acall(call_args)\n"
        "          return\n"
        "        }\n"
        "        try {\n"
        "          self[raw].acall(call_args)\n"
        "        } catch (with_cancellable_error) {\n"
        "          local no_cancellable_args = [self]\n"
        "          foreach (a in args) no_cancellable_args.append(a)\n"
        "          no_cancellable_args.append(cb)\n"
        "          self[raw].acall(no_cancellable_args)\n"
        "        }\n"
        "      },\n"
        "      function(r) { return self[fn](r) })\n"
        "  }\n"
        "}\n";

    if (SQ_SUCCEEDED(sq_compilebuffer(v, k_bootstrap,
                                      (SQInteger)(sizeof(k_bootstrap) - 1),
                                      "<sqgi async bootstrap>", SQFalse))) {
        sq_pushroottable(v);
        sq_call(v, 1, SQFalse, SQTrue);
        sq_pop(v, 1); /* closure */
    }
}

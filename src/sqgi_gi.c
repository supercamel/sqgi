#include "sqgi_gi.h"
#include "sqgi_gi_call_plan.h"
#include "sqgi_gi_object.h"
#include "sqgi_marshal.h"
#include "sqgi_stack.h"
#include "sqgi_gerror.h"
#include "sqgi_cairo.h"
#include "sqgi_signal.h"
#include "sqgi_vm.h"
#include "sqgi_async.h"
#include "sqgi_vm_tables.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ffi.h>
#include <gio/gio.h>


static gboolean sqgi_trace_gi_import_enabled(void)
{
    const char *value = getenv("SQGI_TRACE_GI_IMPORT");
    return value && value[0] != '\0' && strcmp(value, "0") != 0;
}

static const char *sqgi_safe_str(const char *value)
{
    return value ? value : "<null>";
}

static void sqgi_trace_gi_import(const char *namespace_name, gint index,
                                 GIInfoType type, const char *name)
{
    if (!sqgi_trace_gi_import_enabled()) return;
    fprintf(stderr, "[sqgi] wrapping ns=%s i=%d type=%d name=%s\n",
            sqgi_safe_str(namespace_name), (int)index, (int)type,
            sqgi_safe_str(name));
    fflush(stderr);
}

static char *sqgi_gi_namespace_error_message(const char *namespace_name,
                                             const char *version)
{
    GString *msg = g_string_new(NULL);
    const char *typelib_path = getenv("GI_TYPELIB_PATH");
    const char *path = getenv("PATH");
    GSList *search_path = g_irepository_get_search_path();

    g_string_append_printf(msg,
                           "failed to load GI namespace '%s' version '%s': "
                           "g_irepository_require returned no typelib and no GError",
                           sqgi_safe_str(namespace_name),
                           version ? version : "<default>");
    g_string_append_printf(msg, "; GI_TYPELIB_PATH=%s",
                           typelib_path && typelib_path[0] ? typelib_path : "<unset>");
    g_string_append(msg, "; GI search path=");
    if (!search_path) {
        g_string_append(msg, "<empty>");
    } else {
        for (GSList *node = search_path; node; node = node->next) {
            if (node != search_path) g_string_append_c(msg, G_SEARCHPATH_SEPARATOR);
            g_string_append(msg, node->data ? (const char *)node->data : "<null>");
        }
    }
    g_string_append_printf(msg, "; PATH=%s", path && path[0] ? path : "<unset>");
    return g_string_free(msg, FALSE);
}

typedef struct {
    HSQUIRRELVM v;
    HSQOBJECT fn;
    GHashTable *owner; /* borrowed until VM shutdown */
    /* True when the trampoline is responsible for releasing this struct
     * after invocation (one-shot callback with no GI-declared destroy notify,
     * typically GI_SCOPE_TYPE_ASYNC). */
    gboolean free_after_call;
    /* libffi closure backing this callback; owned here. */
    void *ffi_executable;       /* code pointer passed to GLib */
    ffi_closure *ffi_closure;   /* writable closure object */
    ffi_cif ffi_cif;
    ffi_type **ffi_arg_types;
    gint ffi_arg_count;
    GICallableInfo *cb_info;    /* refed; describes the callback signature */
} SqgiCallbackData;

typedef struct {
    gint arg_index;
    gint closure_index;
    gint destroy_index;
    GIScopeType scope;
    SqgiCallbackData *cb_data;
} SqgiCallbackBinding;

/* Outstanding callbacks belong to the shared VM, including callbacks
 * created from coroutines. Clear their back-pointers before finalizers run. */
static char callbacks_key;
static GHashTable *sqgi_callback_table(HSQUIRRELVM v, gboolean create)
{
    SQInteger top = sq_gettop(v);
    SQUserPointer table = NULL;
    sq_pushregistrytable(v);
    sq_pushuserpointer(v, &callbacks_key);
    if (SQ_SUCCEEDED(sq_rawget(v, -2))) sq_getuserpointer(v, -1, &table);
    sq_settop(v, top);
    if (!table && create) {
        table = g_hash_table_new(g_direct_hash, g_direct_equal);
        sq_pushregistrytable(v);
        sq_pushuserpointer(v, &callbacks_key);
        sq_pushuserpointer(v, table);
        sq_rawset(v, -3);
        sq_pop(v, 1);
    }
    return table;
}

static void sqgi_callback_register(SqgiCallbackData *cb)
{
    cb->owner = sqgi_callback_table(cb->v, TRUE);
    g_hash_table_add(cb->owner, cb);
}

void sqgi_gi_shutdown_callbacks(HSQUIRRELVM v)
{
    GHashTable *callbacks = sqgi_callback_table(v, FALSE);
    if (!callbacks) return;
    GHashTableIter iter;
    gpointer key;
    GArray *handlers = g_array_new(FALSE, FALSE, sizeof(HSQOBJECT));
    g_hash_table_iter_init(&iter, callbacks);
    while (g_hash_table_iter_next(&iter, &key, NULL)) {
        SqgiCallbackData *d = key;
        d->owner = NULL;
        d->v = NULL;
        g_array_append_val(handlers, d->fn);
        sq_resetobject(&d->fn);
    }
    g_hash_table_destroy(callbacks);
    sq_pushregistrytable(v);
    sq_pushuserpointer(v, &callbacks_key);
    sq_rawdeleteslot(v, -2, SQFalse);
    sq_pop(v, 1);
    /* Releasing a handler may destroy native objects and their callbacks. */
    for (guint i = 0; i < handlers->len; i++) {
        sq_release(v, &g_array_index(handlers, HSQOBJECT, i));
    }
    g_array_free(handlers, TRUE);
}

static gssize sqgi_gi_argument_to_length(const GIArgument *arg, GITypeInfo *type_info)
{
    if (!arg || !type_info) return -1;

    switch (g_type_info_get_tag(type_info)) {
    case GI_TYPE_TAG_INT8:   return (gssize)arg->v_int8;
    case GI_TYPE_TAG_UINT8:  return (gssize)arg->v_uint8;
    case GI_TYPE_TAG_INT16:  return (gssize)arg->v_int16;
    case GI_TYPE_TAG_UINT16: return (gssize)arg->v_uint16;
    case GI_TYPE_TAG_INT32:  return (gssize)arg->v_int32;
    case GI_TYPE_TAG_UINT32: return (gssize)arg->v_uint32;
    case GI_TYPE_TAG_INT64:  return (gssize)arg->v_int64;
    case GI_TYPE_TAG_UINT64: return (gssize)arg->v_uint64;
    default:                 return -1;
    }
}

static void sqgi_callback_destroy_notify(gpointer user_data)
{
    SqgiCallbackData *d = (SqgiCallbackData *)user_data;
    if (!d) return;
    if (d->ffi_closure) {
        ffi_closure_free(d->ffi_closure);
        d->ffi_closure = NULL;
        d->ffi_executable = NULL;
    }
    if (d->ffi_arg_types) {
        g_free(d->ffi_arg_types);
        d->ffi_arg_types = NULL;
    }
    if (d->cb_info) {
        g_base_info_unref((GIBaseInfo *)d->cb_info);
        d->cb_info = NULL;
    }
    /* Long-lived callbacks (set_draw_func, add_tick_callback, …) may be
     * destroyed from inside GLib widget teardown, which can happen *after*
     * sqgi_vm_free has marked the VM as closing and begun tearing down the
     * reftable. Releasing into a partially-destroyed VM would trip the
     * RefTable::Release assertion. Skip the release in that case — the VM
     * is about to free the reftable wholesale anyway. */
    if (d->owner) g_hash_table_remove(d->owner, d);
    if (d->v && !sqgi_signal_vm_is_closing(d->v) &&
        sq_getrefcount(d->v, &d->fn) > 0) {
        sq_release(d->v, &d->fn);
    }
    sq_resetobject(&d->fn);
    g_free(d);
}

/* Map a GI type tag to a libffi type for use in callback CIFs. We only
 * advertise types whose value can fit in a single `void *` / `long`-sized
 * register slot (which is how libffi passes integer/pointer args). Anything
 * larger (float/double passed by value, structs) is rejected at preparation
 * time so we never silently truncate. */
ffi_type *sqgi_ffi_type_for_gi(GITypeInfo *ti, gboolean is_return)
{
    GITypeTag tag = g_type_info_get_tag(ti);
    switch (tag) {
    case GI_TYPE_TAG_VOID:    return is_return ? &ffi_type_void : &ffi_type_pointer;
    case GI_TYPE_TAG_BOOLEAN: return &ffi_type_sint;     /* gboolean = int */
    case GI_TYPE_TAG_INT8:    return &ffi_type_sint8;
    case GI_TYPE_TAG_UINT8:   return &ffi_type_uint8;
    case GI_TYPE_TAG_INT16:   return &ffi_type_sint16;
    case GI_TYPE_TAG_UINT16:  return &ffi_type_uint16;
    case GI_TYPE_TAG_INT32:   return &ffi_type_sint32;
    case GI_TYPE_TAG_UINT32:  return &ffi_type_uint32;
    case GI_TYPE_TAG_INT64:   return &ffi_type_sint64;
    case GI_TYPE_TAG_UINT64:  return &ffi_type_uint64;
    case GI_TYPE_TAG_FLOAT:   return &ffi_type_float;
    case GI_TYPE_TAG_DOUBLE:  return &ffi_type_double;
    case GI_TYPE_TAG_GTYPE:   return &ffi_type_pointer;  /* gsize-shaped */
    case GI_TYPE_TAG_UTF8:
    case GI_TYPE_TAG_FILENAME:
    case GI_TYPE_TAG_ARRAY:
    case GI_TYPE_TAG_GLIST:
    case GI_TYPE_TAG_GSLIST:
    case GI_TYPE_TAG_GHASH:
    case GI_TYPE_TAG_ERROR:
        return &ffi_type_pointer;
    case GI_TYPE_TAG_INTERFACE: {
        GIBaseInfo *iface = g_type_info_get_interface(ti);
        GIInfoType itype = g_base_info_get_type(iface);
        g_base_info_unref(iface);
        if (itype == GI_INFO_TYPE_ENUM || itype == GI_INFO_TYPE_FLAGS)
            return &ffi_type_sint;
        /* Objects, interfaces, structs, boxed, union — all by pointer. */
        return &ffi_type_pointer;
    }
    default:
        return NULL;
    }
}

/* Pull a GIArgument out of a void* libffi arg slot for a given type tag. */
void sqgi_ffi_arg_to_gi(GIArgument *out, GITypeInfo *ti, void *slot)
{
    GITypeTag tag = g_type_info_get_tag(ti);
    memset(out, 0, sizeof(*out));
    switch (tag) {
    case GI_TYPE_TAG_BOOLEAN: out->v_boolean = *(gint *)slot ? TRUE : FALSE; break;
    case GI_TYPE_TAG_INT8:    out->v_int8    = *(gint8 *)slot; break;
    case GI_TYPE_TAG_UINT8:   out->v_uint8   = *(guint8 *)slot; break;
    case GI_TYPE_TAG_INT16:   out->v_int16   = *(gint16 *)slot; break;
    case GI_TYPE_TAG_UINT16:  out->v_uint16  = *(guint16 *)slot; break;
    case GI_TYPE_TAG_INT32:   out->v_int32   = *(gint32 *)slot; break;
    case GI_TYPE_TAG_UINT32:  out->v_uint32  = *(guint32 *)slot; break;
    case GI_TYPE_TAG_INT64:   out->v_int64   = *(gint64 *)slot; break;
    case GI_TYPE_TAG_UINT64:  out->v_uint64  = *(guint64 *)slot; break;
    case GI_TYPE_TAG_FLOAT:   out->v_float   = *(gfloat *)slot; break;
    case GI_TYPE_TAG_DOUBLE:  out->v_double  = *(gdouble *)slot; break;
    case GI_TYPE_TAG_INTERFACE: {
        GIBaseInfo *iface = g_type_info_get_interface(ti);
        GIInfoType itype = g_base_info_get_type(iface);
        g_base_info_unref(iface);
        if (itype == GI_INFO_TYPE_ENUM || itype == GI_INFO_TYPE_FLAGS) {
            out->v_int32 = *(gint *)slot;
        } else {
            out->v_pointer = *(gpointer *)slot;
        }
        break;
    }
    default:
        out->v_pointer = *(gpointer *)slot;
        break;
    }
}

/* GAsyncReadyCallback has a stable ABI and delivers its own context.
 * Avoid an executable libffi closure and GI signature walk per operation.
 * Keep the same borrowed-object ownership, root VM and shutdown handling. */
static void sqgi_async_ready(GObject *source, GAsyncResult *result, gpointer data)
{
    SqgiCallbackData *d = data;
    HSQUIRRELVM v = d->v;
    if (v) {
        SQInteger top = sq_gettop(v);
        sq_pushobject(v, d->fn);
        sq_pushnull(v);
        /* Our private task closure already holds the receiver and ignores
         * the source. Preserve ownership of floating references and always
         * supply both objects to script callbacks. */
        if (source && !g_object_is_floating(source) &&
            sqgi_is_native_function(&d->fn, sqgi_task_ready))
            source = NULL;
        GObject *args[] = { source, G_OBJECT(result) };
        for (guint i = 0; i < G_N_ELEMENTS(args); ++i) {
            GObject *obj = args[i];
            if (obj && g_object_is_floating(obj))
                sqgi_gi_object_push_instance(v, g_object_ref_sink(obj));
            else
                sqgi_push_gobject(v, obj);
        }
        sq_call(v, 3, SQTrue, SQTrue);
        sq_settop(v, top);
    }
    sqgi_callback_destroy_notify(d);
}

/* libffi handler for callbacks with other signatures. Unmarshal
 * each declared argument, push Squirrel closure + N values, call it, then
 * write the return value into `ret`. */
static void sqgi_ffi_callback_handler(ffi_cif *cif, void *ret, void **args,
                                     void *user_data)
{
    (void)cif;
    SqgiCallbackData *d = (SqgiCallbackData *)user_data;
    HSQUIRRELVM v = d->v;
    if (!v) {
        if (cif->rtype->type != FFI_TYPE_VOID) memset(ret, 0, cif->rtype->size);
        if (d->free_after_call) sqgi_callback_destroy_notify(d);
        return;
    }
    GICallableInfo *ci = d->cb_info;
    gint n_args = g_callable_info_get_n_args(ci);

    SQInteger top = sq_gettop(v);
    sq_pushobject(v, d->fn);
    sq_pushnull(v); /* `this` */

    /* Find which arg slot carries our user_data (if any) — skip it from the
     * Squirrel-visible argument list since we already have the closure. */
    gint user_data_slot = -1;
    for (gint i = 0; i < n_args; i++) {
        GIArgInfo *ai = g_callable_info_get_arg(ci, i);
        if (g_arg_info_get_closure(ai) == i) {
            user_data_slot = i;
            g_base_info_unref(ai);
            break;
        }
        g_base_info_unref(ai);
    }
    /* If GI did not annotate the closure slot but the trailing parameter is a
     * void* / pointer-shaped value, assume that's the user_data slot — this
     * matches GAsyncReadyCallback, GFunc, etc. Detect by checking whether
     * the last slot has a pointer type and is not annotated as anything
     * structured. */
    if (user_data_slot < 0 && n_args > 0) {
        GIArgInfo *ai = g_callable_info_get_arg(ci, n_args - 1);
        GITypeInfo *ti = g_arg_info_get_type(ai);
        GITypeTag tag = g_type_info_get_tag(ti);
        if (tag == GI_TYPE_TAG_VOID || tag == GI_TYPE_TAG_INTERFACE) {
            /* Treat trailing void/iface pointer as user_data */
            user_data_slot = n_args - 1;
        }
        g_base_info_unref(ti);
        g_base_info_unref(ai);
    }

    gint visible_args = 0;
    for (gint i = 0; i < n_args; i++) {
        if (i == user_data_slot) continue;
        GIArgInfo *ai = g_callable_info_get_arg(ci, i);
        GITypeInfo *ti = g_arg_info_get_type(ai);
        GIArgument ga;
        sqgi_ffi_arg_to_gi(&ga, ti, args[i]);
        sqgi_push_gi_argument(v, &ga, ti, GI_TRANSFER_NOTHING);
        visible_args++;
        g_base_info_unref(ti);
        g_base_info_unref(ai);
    }

    /* Squirrel call: nargs includes 'this' */
    SQRESULT res = sq_call(v, 1 + visible_args, SQTrue, SQTrue);

    /* Marshal return */
    GITypeInfo *ret_ti = g_callable_info_get_return_type(ci);
    GITypeTag ret_tag = g_type_info_get_tag(ret_ti);
    SQBool keep_bool = SQFalse;
    if (SQ_SUCCEEDED(res)) {
        switch (ret_tag) {
        case GI_TYPE_TAG_VOID:
            break;
        case GI_TYPE_TAG_BOOLEAN: {
            if (sq_gettype(v, -1) == OT_BOOL) sq_getbool(v, -1, &keep_bool);
            *(ffi_arg *)ret = keep_bool ? TRUE : FALSE;
            break;
        }
        case GI_TYPE_TAG_INT8: case GI_TYPE_TAG_UINT8:
        case GI_TYPE_TAG_INT16: case GI_TYPE_TAG_UINT16:
        case GI_TYPE_TAG_INT32: case GI_TYPE_TAG_UINT32:
        case GI_TYPE_TAG_INT64: case GI_TYPE_TAG_UINT64: {
            SQInteger iv = 0;
            if (sq_gettype(v, -1) == OT_INTEGER || sq_gettype(v, -1) == OT_BOOL) {
                sq_getinteger(v, -1, &iv);
            }
            if (ret_tag == GI_TYPE_TAG_INT64 || ret_tag == GI_TYPE_TAG_UINT64) {
                *(gint64 *)ret = (gint64)iv;
            } else {
                *(ffi_arg *)ret = (ffi_arg)iv;
            }
            break;
        }
        default:
            /* For everything else default to zero/null. Callers that need
             * richer return values should use scope-CALL synchronous APIs. */
            *(gpointer *)ret = NULL;
            break;
        }
    } else {
        /* Squirrel threw. Best-effort: leave return zeroed and surface an
         * error via stderr. The async runtime can't propagate this further
         * because libffi has no notion of exceptions. */
        memset(ret, 0, cif->rtype->size);
    }
    sq_settop(v, top);
    g_base_info_unref(ret_ti);

    if (d->free_after_call) {
        /* ASYNC scope with no destroy slot: caller-supplied script ran once,
         * now release. NOTE: for GI_TYPE_TAG_BOOLEAN return signatures this
         * matches GSourceFunc — we only free on G_SOURCE_REMOVE — but for
         * void-returning one-shots (GAsyncReadyCallback) we always free,
         * since they're guaranteed to be invoked exactly once. */
        gboolean drop = TRUE;
        if (ret_tag == GI_TYPE_TAG_BOOLEAN) {
            drop = !keep_bool;
        }
        if (drop) sqgi_callback_destroy_notify(d);
    }
}

/* Allocate and prepare a libffi closure that matches `cb_info`'s signature.
 * On success, fills d->ffi_* fields and returns TRUE. Returns FALSE if any
 * parameter has a type we cannot dispatch through libffi (caller should free
 * d and surface an error). */
static gboolean sqgi_prepare_ffi_callback(SqgiCallbackData *d, GICallbackInfo *cb_info)
{
    GICallableInfo *ci = (GICallableInfo *)cb_info;
    gint n = g_callable_info_get_n_args(ci);

    GITypeInfo *ret_ti = g_callable_info_get_return_type(ci);
    ffi_type *ret_ft = sqgi_ffi_type_for_gi(ret_ti, TRUE);
    g_base_info_unref(ret_ti);
    if (!ret_ft) return FALSE;

    ffi_type **arg_fts = NULL;
    if (n > 0) {
        arg_fts = g_new0(ffi_type *, n);
        for (gint i = 0; i < n; i++) {
            GIArgInfo *ai = g_callable_info_get_arg(ci, i);
            GITypeInfo *ti = g_arg_info_get_type(ai);
            ffi_type *ft = sqgi_ffi_type_for_gi(ti, FALSE);
            g_base_info_unref(ti);
            g_base_info_unref(ai);
            if (!ft) { g_free(arg_fts); return FALSE; }
            arg_fts[i] = ft;
        }
    }

    void *exec = NULL;
    ffi_closure *cl = ffi_closure_alloc(sizeof(ffi_closure), &exec);
    if (!cl) { g_free(arg_fts); return FALSE; }

    if (ffi_prep_cif(&d->ffi_cif, FFI_DEFAULT_ABI, (unsigned int)n, ret_ft,
                     arg_fts) != FFI_OK) {
        ffi_closure_free(cl);
        g_free(arg_fts);
        return FALSE;
    }
    if (ffi_prep_closure_loc(cl, &d->ffi_cif, sqgi_ffi_callback_handler,
                             d, exec) != FFI_OK) {
        ffi_closure_free(cl);
        g_free(arg_fts);
        return FALSE;
    }

    d->ffi_closure = cl;
    d->ffi_executable = exec;
    d->ffi_arg_types = arg_fts;
    d->ffi_arg_count = n;
    d->cb_info = (GICallableInfo *)g_base_info_ref((GIBaseInfo *)cb_info);
    return TRUE;
}

static void sqgi_push_registered_instance_for_info(HSQUIRRELVM v, GIBaseInfo *info, gpointer ptr)
{
    if (!ptr) {
        sq_pushnull(v);
        return;
    }

    const char *ns = g_base_info_get_namespace(info);
    const char *name = g_base_info_get_name(info);
    char full_key[256];
    snprintf(full_key, sizeof(full_key), "%s.%s", ns, name);

    if (SQ_SUCCEEDED(sqgi_gi_object_lookup_class(v, full_key))) {
        sq_createinstance(v, -1);
        sq_remove(v, -2);
        sq_setinstanceup(v, -1, ptr);
    } else {
        sq_pushuserpointer(v, ptr);
    }
}

/* Identical to sqgi_push_registered_instance_for_info but additionally
 * installs the boxed-ownership release hook so a transferred-everything
 * record (constructor return, etc.) is freed when the wrapper is GC'd. */
static void sqgi_push_owned_registered_instance(HSQUIRRELVM v, GIBaseInfo *info, gpointer ptr)
{
    sqgi_push_registered_instance_for_info(v, info, ptr);
    if (!ptr) return;
    if (sq_gettype(v, -1) != OT_INSTANCE) return;
    GIInfoType itype = g_base_info_get_type(info);
    if (itype != GI_INFO_TYPE_STRUCT && itype != GI_INFO_TYPE_BOXED &&
        itype != GI_INFO_TYPE_UNION) return;
    GType gtype = g_registered_type_info_get_g_type((GIRegisteredTypeInfo *)info);
    sqgi_boxed_track_ownership(v, -1, ptr, gtype);
}

/* Constructor-return version: handles GIR's floating-ref convention for
 * GVariant. Most GVariant.new_* are annotated transfer-none because they
 * return a *floating* reference. We sink the float and treat the result
 * as owned, so the wrapper's release hook frees it. For everything else,
 * mirror the explicit transfer annotation. */
static void sqgi_push_constructor_record(HSQUIRRELVM v, GIBaseInfo *info,
                                         gpointer ptr, GITransfer transfer)
{
    if (!ptr) { sq_pushnull(v); return; }
    GType gtype = g_registered_type_info_get_g_type((GIRegisteredTypeInfo *)info);

    gboolean own = (transfer == GI_TRANSFER_EVERYTHING);
    if (!own && gtype == G_TYPE_VARIANT && g_variant_is_floating((GVariant *)ptr)) {
        g_variant_ref_sink((GVariant *)ptr);
        own = TRUE;
    }
    if (own) {
        sqgi_push_owned_registered_instance(v, info, ptr);
    } else {
        sqgi_push_registered_instance_for_info(v, info, ptr);
    }
}

/* ── Function data userdata release hook ─────────────────────────────────── */

typedef struct {
    GIFunctionInfo *info;
    SqgiCallPlan *plan;
} SqgiFuncData;

/* Fixed per-invocation storage keeps recursive callbacks independent. Larger
 * signatures retain the heap path, including all existing error cleanup. */
static void sqgi_call_buffer_free(void *buffer, const void *local)
{
    if(buffer != local) g_free(buffer);
}

static SQInteger sqgi_func_data_release(SQUserPointer p, SQInteger size)
{
    (void)size;
    SqgiFuncData *d = (SqgiFuncData *)p;
    sqgi_call_plan_free(d->plan);
    if (d->info) g_base_info_unref((GIBaseInfo *)d->info);
    return 0;
}

/* Script replacements, different arities and nonstandard async signatures
 * continue through the general wrapper. Keep the closure on the stack while
 * borrowing its GI metadata. */
gboolean sqgi_gi_is_task_method(HSQUIRRELVM v, SQInteger index, SQInteger nargs)
{
    if (sq_gettype(v, index) != OT_NATIVECLOSURE ||
        !sq_getfreevariable(v, index, 0)) return FALSE;
    SQUserPointer data = NULL;
    if (sq_getreleasehook(v, -1) == sqgi_func_data_release)
        sq_getuserdata(v, -1, &data, NULL);
    sq_poptop(v);
    if (!data) return FALSE;
    SqgiFuncData *fn = data;
    if (!fn->plan) fn->plan = sqgi_call_plan_new(fn->info);
    const SqgiCallPlan *p = fn->plan;
    return p->task_method && nargs == p->n_visible - 2;
}

/* ── Function call trampoline ────────────────────────────────────────────── */

/*
 * Each GI function closure has one free variable: a userdata containing a
 * SqgiFuncData*.  Free variables are pushed onto the stack after args by the
 * Squirrel VM, so we read it from the top of the current call frame.
 *
 * Stack layout inside call: [this, arg1, ..., argN, freevar1]
 * We retrieve freevar1 with sq_gettop(v) (it is the last item pushed).
 */
/* libsecret 0.21.x annotates async password attributes as transfer-full,
 * but secret-password.c refs them into its closure; its own C convenience
 * wrappers unref the caller's table after submitting the operation. Treat
 * only these exact arguments as borrowed, preserving normal full transfer. */
static GITransfer sqgi_gi_input_transfer(GICallableInfo *callable, GIArgInfo *arg)
{
    GITransfer transfer = g_arg_info_get_ownership_transfer(arg);
    if (transfer != GI_TRANSFER_EVERYTHING ||
        g_base_info_get_type((GIBaseInfo *)callable) != GI_INFO_TYPE_FUNCTION ||
        g_strcmp0(g_base_info_get_namespace((GIBaseInfo *)callable), "Secret") != 0 ||
        g_strcmp0(g_base_info_get_name((GIBaseInfo *)arg), "attributes") != 0)
        return transfer;
    const char *symbol = g_function_info_get_symbol((GIFunctionInfo *)callable);
    const char *borrowed[] = { "secret_password_storev", "secret_password_storev_binary",
        "secret_password_lookupv", "secret_password_clearv", "secret_password_searchv" };
    for (guint i = 0; i < G_N_ELEMENTS(borrowed); i++)
        if (g_strcmp0(symbol, borrowed[i]) == 0) return GI_TRANSFER_NOTHING;
    return transfer;
}

/* Free any in-arg side allocations that sqgi_get_gi_argument made (e.g. the
 * char** strv we built for UTF-8/FILENAME C-arrays sourced from a Squirrel
 * array/table). Safe to call on both error and success paths. */
static void sqgi_gi_free_in_arg_allocs(GICallableInfo *callable, const SqgiCallPlan *plan,
                                      GIArgument *in_args,
                                      const gint *arg_to_in, gint n_args,
                                      gboolean invoked)
{
    for (gint i = 0; i < n_args; i++) {
        if (arg_to_in[i] < 0) continue;
        const SqgiCallArg *arg = &plan->args[i];
        if (arg->tag != GI_TYPE_TAG_GHASH && arg->tag != GI_TYPE_TAG_ARRAY) continue;
        GITypeInfo *ti = arg->type;
        /* Once invoked, the callee owns transferred arrays and may already
         * have reallocated or freed their storage (e.g. environ_setenv). */
        if (invoked && sqgi_gi_input_transfer(callable, arg->info) != GI_TRANSFER_NOTHING) {
            continue;
        }
        if (g_type_info_get_tag(ti) == GI_TYPE_TAG_GHASH && in_args[arg_to_in[i]].v_pointer) {
            g_hash_table_unref(in_args[arg_to_in[i]].v_pointer);
            in_args[arg_to_in[i]].v_pointer = NULL;
        }
        if (g_type_info_get_tag(ti) == GI_TYPE_TAG_ARRAY &&
            g_type_info_get_array_type(ti) == GI_ARRAY_TYPE_C) {
            GITypeInfo *param = g_type_info_get_param_type(ti, 0);
            GITypeTag ptag = g_type_info_get_tag(param);
            if ((ptag == GI_TYPE_TAG_UTF8 || ptag == GI_TYPE_TAG_FILENAME) &&
                in_args[arg_to_in[i]].v_pointer) {
                g_strfreev((char **)in_args[arg_to_in[i]].v_pointer);
                in_args[arg_to_in[i]].v_pointer = NULL;
            } else if (ptag == GI_TYPE_TAG_INTERFACE &&
                       in_args[arg_to_in[i]].v_pointer) {
                /* We only own the spine (gpointer[]); element refs/lifetime
                 * are managed by their Squirrel wrappers. */
                g_free(in_args[arg_to_in[i]].v_pointer);
                in_args[arg_to_in[i]].v_pointer = NULL;
            } else if ((ptag == GI_TYPE_TAG_INT16 || ptag == GI_TYPE_TAG_UINT16 ||
                        ptag == GI_TYPE_TAG_INT32 || ptag == GI_TYPE_TAG_UINT32 ||
                        ptag == GI_TYPE_TAG_INT64 || ptag == GI_TYPE_TAG_UINT64 ||
                        ptag == GI_TYPE_TAG_FLOAT || ptag == GI_TYPE_TAG_DOUBLE) &&
                       in_args[arg_to_in[i]].v_pointer) {
                g_free(in_args[arg_to_in[i]].v_pointer);
                in_args[arg_to_in[i]].v_pointer = NULL;
            }
            g_base_info_unref(param);
        }
    }
}

static void sqgi_gi_ref_transfer_full_object_inputs(const SqgiCallPlan *plan,
                                                    GIArgument *in_args,
                                                    const gint *arg_to_in,
                                                    gint n_args)
{
    for (gint i = 0; i < n_args; i++) {
        if (arg_to_in[i] < 0) continue;

        const SqgiCallArg *arg = &plan->args[i];
        if (arg->transfer == GI_TRANSFER_EVERYTHING &&
            arg->tag == GI_TYPE_TAG_INTERFACE &&
            in_args[arg_to_in[i]].v_pointer) {
            GIBaseInfo *iface = arg->iface;
            GIInfoType itype = g_base_info_get_type(iface);
            if ((itype == GI_INFO_TYPE_OBJECT || itype == GI_INFO_TYPE_INTERFACE) &&
                G_IS_OBJECT(in_args[arg_to_in[i]].v_pointer)) {
                /* The callee consumes this ref. The Squirrel wrapper keeps
                 * owning its original ref, so temporary objects passed to
                 * transfer-full constructors remain valid for the callee. */
                g_object_ref(in_args[arg_to_in[i]].v_pointer);
            }
        }
    }
}

/* Push a single OUT arg `i` onto the Squirrel stack, applying the
 * uint8[]→string special case if `ati` is a byte array whose length-arg has
 * a known value in `out_storage`. Falls back to sqgi_push_gi_argument for
 * everything else. Used by the single-out and multi-out result paths so they
 * stay consistent (otherwise e.g. g_file_load_contents_finish returns a raw
 * int array for `contents` only when combined with another visible out-arg
 * like `etag`). */
static void sqgi_push_out_arg(HSQUIRRELVM v, const SqgiCallPlan *plan,
                              gint i, GITypeInfo *ati, GITransfer atransfer,
                              GIArgument *out_storage, const gint *arg_to_out,
                              gint n_args, const GType *owned_out_gtypes)
{
    if (g_type_info_get_tag(ati) == GI_TYPE_TAG_ARRAY) {
        GITypeInfo *elem = g_type_info_get_param_type(ati, 0);
        GITypeTag et = g_type_info_get_tag(elem);
        if (et == GI_TYPE_TAG_UINT8 || et == GI_TYPE_TAG_INT8) {
            gssize blen = -1;
            gint la = g_type_info_get_array_length(ati);
            if (la >= 0 && la < n_args) {
                gint lp = arg_to_out[la];
                if (lp >= 0) {
                    GITypeInfo *lti = plan->args[la].type;
                    blen = sqgi_gi_argument_to_length(&out_storage[lp], lti);
                }
            }
            if (blen >= 0 && out_storage[arg_to_out[i]].v_pointer) {
                sq_pushstring(v, (const SQChar *)out_storage[arg_to_out[i]].v_pointer,
                              (SQInteger)blen);
                if (atransfer == GI_TRANSFER_EVERYTHING) {
                    g_free(out_storage[arg_to_out[i]].v_pointer);
                    out_storage[arg_to_out[i]].v_pointer = NULL;
                }
                g_base_info_unref(elem);
                return;
            }
            /* Zero-terminated guint8* OUT arg (e.g.
             * g_spawn_command_line_sync's standard_output / standard_error):
             * no length companion, so walk until NUL. */
            if (blen < 0 && g_type_info_is_zero_terminated(ati) &&
                out_storage[arg_to_out[i]].v_pointer) {
                const char *bp = (const char *)out_storage[arg_to_out[i]].v_pointer;
                sq_pushstring(v, (const SQChar *)bp, (SQInteger)strlen(bp));
                if (atransfer == GI_TRANSFER_EVERYTHING) {
                    g_free(out_storage[arg_to_out[i]].v_pointer);
                    out_storage[arg_to_out[i]].v_pointer = NULL;
                }
                g_base_info_unref(elem);
                return;
            }
        }
        g_base_info_unref(elem);
        gint la = g_type_info_get_array_length(ati);
        if (la >= 0 && la < n_args && arg_to_out[la] >= 0) {
            GITypeInfo *lti = plan->args[la].type;
            gssize len = sqgi_gi_argument_to_length(&out_storage[arg_to_out[la]], lti);
            sqgi_push_gi_argument_with_length(v, &out_storage[arg_to_out[i]],
                                             ati, atransfer, len);
            return;
        }
    }
    if (owned_out_gtypes && arg_to_out[i] >= 0) {
        GType owned_gtype = owned_out_gtypes[arg_to_out[i]];
        if (owned_gtype != G_TYPE_INVALID && owned_gtype != G_TYPE_NONE &&
            g_type_info_get_tag(ati) == GI_TYPE_TAG_INTERFACE &&
            out_storage[arg_to_out[i]].v_pointer) {
            GIBaseInfo *iface = plan->args[i].iface;
            sqgi_push_owned_registered_instance(v, iface,
                                                out_storage[arg_to_out[i]].v_pointer);
            return;
        }
    }
    sqgi_push_gi_value(v, &out_storage[arg_to_out[i]], ati, plan->args[i].tag,
                       plan->args[i].iface, atransfer, -1);
}

static gsize sqgi_caller_allocated_size(GIBaseInfo *info)
{
    GIInfoType itype = g_base_info_get_type(info);
    if (itype == GI_INFO_TYPE_STRUCT || itype == GI_INFO_TYPE_BOXED) {
        return (gsize)g_struct_info_get_size((GIStructInfo *)info);
    }
    if (itype == GI_INFO_TYPE_UNION) {
        return (gsize)g_union_info_get_size((GIUnionInfo *)info);
    }
    return 0;
}

static void sqgi_free_caller_allocated_out(gpointer *caller_allocated_out, gint n_out_args)
{
    if (!caller_allocated_out) return;
    for (gint i = 0; i < n_out_args; i++) {
        g_free(caller_allocated_out[i]);
        caller_allocated_out[i] = NULL;
    }
}

/* Both call paths enforce the same nullability and conversion rules.
 * Byte arrays accept null as an empty buffer. */
static SQRESULT sqgi_read_input(HSQUIRRELVM v, SQInteger slot, const SqgiCallArg *arg,
                                gboolean visible, GIArgument *out)
{
    if (visible && !arg->nullable && arg->tag != GI_TYPE_TAG_ARRAY &&
        sq_gettype(v, slot) == OT_NULL) {
        char msg[256];
        g_snprintf(msg, sizeof(msg), "sqgi: argument '%s' is not nullable",
                   g_base_info_get_name((GIBaseInfo *)arg->info));
        return sq_throwerror(v, msg);
    }
    if (arg->tag == GI_TYPE_TAG_GHASH &&
        (arg->direction != GI_DIRECTION_IN || arg->transfer == GI_TRANSFER_CONTAINER))
        return sq_throwerror(v, "sqgi: hash-table inputs require direction in and transfer none/full");
    return sqgi_get_gi_value(v, slot, out, arg->type, arg->tag, arg->iface);
}

static SqgiCallbackData *sqgi_callback_new(HSQUIRRELVM v, SQInteger slot)
{
    SqgiCallbackData *cb = g_new0(SqgiCallbackData, 1);
    cb->v = sqgi_root_vm(v);
    sq_getstackobj(v, slot, &cb->fn);
    sq_addref(cb->v, &cb->fn);
    return cb;
}

/* Prepared calls need no index maps or binding list. The only direct
 * OUT parameter is a byte getter's hidden length. */
static SQInteger sqgi_invoke_direct(HSQUIRRELVM v, const SqgiFuncData *fn)
{
    const SqgiCallPlan *p = fn->plan;
    GIArgument inputs[SQGI_CALL_INLINE_ARGS], result = {0};
    gint n = 0;
    if (p->flags & GI_FUNCTION_IS_METHOD) {
        SQUserPointer receiver = NULL;
        if (SQ_FAILED(sq_getinstanceup(v, 1, &receiver, NULL, SQFalse)) || !receiver)
            return sq_throwerror(v, "sqgi: method called on non-instance");
        inputs[n++].v_pointer = receiver;
    }
    if (p->byte_getter) {
        /* Copy borrowed bytes while the receiver is still on the stack.
         * A null data pointer and a non-null empty string remain distinct. */
        GIArgument length = {0}, out = {.v_pointer = &length};
        if (!sqgi_call_plan_invoke(p, fn->info, inputs, n, &out, &result, NULL))
            return sq_throwerror(v, "sqgi: failed to read byte array");
        guint64 size = p->args[0].tag == GI_TYPE_TAG_UINT64 ? length.v_uint64 : length.v_uint32;
        if (size > G_MAXSSIZE || (SQInteger)size < 0 || (guint64)(SQInteger)size != size)
            return sq_throwerror(v, "sqgi: byte array too large");
        sq_pushstring(v, (const SQChar *)result.v_pointer, (SQInteger)size);
        return 1;
    }
    for (gint i = 0; i < p->direct_inputs; ++i) {
        if (SQ_FAILED(sqgi_read_input(v, i + 2, &p->args[i], TRUE, &inputs[n++])))
            return SQ_ERROR;
    }
    if (p->n_out) {
        GIArgument value = {0}, output = {.v_pointer = &value};
        GError *error = NULL;
        if (!sqgi_call_plan_invoke(p, fn->info, inputs, n, &output, &result, &error))
            return sqgi_gerror_throw(v, error, "unknown GI invocation error");
        const SqgiCallArg *arg = &p->args[p->n_in];
        sqgi_push_gi_value(v, &value, arg->type, arg->tag, NULL, arg->transfer, -1);
        return 1;
    }
    if (p->direct_inputs != p->n_args) {
        /* No failures after registration. Only non-throwing, prepared calls
         * with a closure in the final visible slot take this route. */
        SqgiCallbackData *cb = sqgi_callback_new(v, p->direct_inputs + 2);
        sqgi_callback_register(cb);
        inputs[n++].v_pointer = (gpointer)sqgi_async_ready;
        inputs[n++].v_pointer = cb;
    }
    GError *error = NULL;
    if (!sqgi_call_plan_invoke(p, fn->info, inputs, n, NULL, &result, &error))
        return sqgi_gerror_throw(v, error, "unknown GI invocation error");
    sqgi_push_gi_value(v, &result, p->return_type, p->return_tag, p->return_iface,
                       p->return_transfer, -1);
    return 1;
}

static SQInteger gi_function_call(HSQUIRRELVM v)
{
    SQUserPointer p;
    /* Free variable is the topmost item on the stack */
    sq_getuserdata(v, sq_gettop(v), &p, NULL);
    SqgiFuncData *fdata = (SqgiFuncData *)p;
    GIFunctionInfo *info = fdata->info;
    GICallableInfo *callable = (GICallableInfo *)info;

    if(!fdata->plan) fdata->plan = sqgi_call_plan_new(info);
    /* The executing closure roots fdata, even through reentrant callbacks.
     * Borrow its immutable metadata. Only invocation buffers are per call. */
    const SqgiCallPlan *plan = fdata->plan;
    const gint n_args = plan->n_args, n_in_args = plan->n_in, n_out_args = plan->n_out;
    const gint required_user_args = plan->n_visible;
    gboolean is_method = (plan->flags & GI_FUNCTION_IS_METHOD) != 0;
    gboolean is_constructor = (plan->flags & GI_FUNCTION_IS_CONSTRUCTOR) != 0;
    const gboolean *user_visible = plan->visible;
    SQInteger sq_nargs = sq_gettop(v);

    SQInteger user_args_passed = sq_nargs - 2; /* subtract 'this' and free var */
    /* Accept either the user-visible count (preferred, with array lengths
     * computed automatically) or the total IN-arg count (back-compat for
     * callers that explicitly pass length arguments). */
    if (user_args_passed != (SQInteger)required_user_args &&
        user_args_passed != (SQInteger)n_in_args) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "%s: wrong number of arguments (got %d, expected %d or %d)",
                 g_base_info_get_name((GIBaseInfo *)info),
                 (int)user_args_passed,
                 (int)required_user_args, (int)n_in_args);

        return sq_throwerror(v, msg);
    }

    if (plan->byte_getter) return sqgi_invoke_direct(v, fdata);
    if (plan->direct_inputs >= 0 && user_args_passed == required_user_args) {
        if (plan->direct_inputs == n_args - n_out_args) return sqgi_invoke_direct(v, fdata);
        SQObjectType callback = sq_gettype(v, plan->direct_inputs + 2);
        if (callback == OT_CLOSURE || callback == OT_NATIVECLOSURE)
            return sqgi_invoke_direct(v, fdata);
        /* Preserve general callback diagnostics and nullable callbacks. */
    }

    /* Map each GI arg index → Squirrel stack slot the user supplied for it
     * (or -1 for hidden args we synthesise: length, closure, destroy). The
     * marshal/auto-fill loops below index Squirrel through this table so a
     * hidden length arg between two user-visible args doesn't consume a
     * stack slot. */
    const gint *arg_sq_idx = user_args_passed == required_user_args ?
        plan->compact_slots : plan->legacy_slots;

    /* Build in/out arrays */
    gint total_in = n_in_args + (is_method ? 1 : 0);
    GIArgument in_args_local[SQGI_CALL_INLINE_ARGS] = {0};
    GIArgument *in_args = total_in <= SQGI_CALL_INLINE_ARGS ? in_args_local : g_new0(GIArgument, total_in);
    GIArgument out_args_local[SQGI_CALL_INLINE_ARGS] = {0};
    GIArgument *out_args = n_out_args <= SQGI_CALL_INLINE_ARGS ? out_args_local : g_new0(GIArgument, n_out_args);

    /* Storage for out-arg destinations: GI requires out-args be pointers to
     * memory we own.  We allocate one slot per out-arg and place its address
     * in out_args[].v_pointer. */
    GIArgument out_storage_local[SQGI_CALL_INLINE_ARGS] = {0};
    GIArgument *out_storage = n_out_args <= SQGI_CALL_INLINE_ARGS ? out_storage_local : g_new0(GIArgument, n_out_args);
    gpointer caller_allocated_out_local[SQGI_CALL_INLINE_ARGS] = {0};
    gpointer *caller_allocated_out = n_out_args <= SQGI_CALL_INLINE_ARGS ? caller_allocated_out_local : g_new0(gpointer, n_out_args);
    GType owned_out_gtypes_local[SQGI_CALL_INLINE_ARGS] = {0};
    GType *owned_out_gtypes = n_out_args <= SQGI_CALL_INLINE_ARGS ? owned_out_gtypes_local : g_new0(GType, n_out_args);
    for (gint i = 0; i < n_out_args; i++) {
        owned_out_gtypes[i] = G_TYPE_INVALID;
    }

    gint arg_to_in_local[SQGI_CALL_INLINE_ARGS] = {0};
    gint *arg_to_in = n_args <= SQGI_CALL_INLINE_ARGS ? arg_to_in_local : g_new0(gint, n_args);
    gint arg_to_out_local[SQGI_CALL_INLINE_ARGS] = {0};
    gint *arg_to_out = n_args <= SQGI_CALL_INLINE_ARGS ? arg_to_out_local : g_new0(gint, n_args);
    for (gint i = 0; i < n_args; i++) {
        arg_to_in[i] = -1;
        arg_to_out[i] = -1;
    }
    GPtrArray *callback_bindings = NULL;
    GIArgument  return_arg;
    memset(&return_arg, 0, sizeof(return_arg));

    gint in_idx = 0;
    gint out_idx = 0;

    /* If method: first in_arg is the instance */
    if (is_method) {
        SQUserPointer instance_ptr = NULL;
        if (SQ_FAILED(sq_getinstanceup(v, 1, &instance_ptr, NULL, SQFalse)) || !instance_ptr) {
            sqgi_call_buffer_free(in_args, in_args_local);
            sqgi_call_buffer_free(out_args, out_args_local);
            sqgi_call_buffer_free(out_storage, out_storage_local);
            sqgi_call_buffer_free(caller_allocated_out, caller_allocated_out_local);
            sqgi_call_buffer_free(owned_out_gtypes, owned_out_gtypes_local);
            sqgi_call_buffer_free(arg_to_in, arg_to_in_local);
            sqgi_call_buffer_free(arg_to_out, arg_to_out_local);

            if(callback_bindings) g_ptr_array_free(callback_bindings, TRUE);
            return sq_throwerror(v, "sqgi: method called on non-instance");
        }
        in_args[in_idx++].v_pointer = instance_ptr;
    }

    /* Marshal input arguments from Squirrel stack */
    for (gint i = 0; i < n_args; i++) {
        GIArgInfo *arg_info = plan->args[i].info;
        GIDirection dir = plan->args[i].direction;
        if (dir == GI_DIRECTION_OUT || dir == GI_DIRECTION_INOUT) {
            /* Provide caller-allocated storage and pass its address. For
             * caller-allocated records (GtkTextIter, etc.), the destination
             * must be large enough for the full struct, not just GIArgument. */
            gboolean allocated_record = FALSE;
            if (plan->args[i].tag == GI_TYPE_TAG_INTERFACE) {
                GIBaseInfo *iface = plan->args[i].iface;
                GIInfoType itype = g_base_info_get_type(iface);
                if (g_arg_info_is_caller_allocates(arg_info) &&
                    (itype == GI_INFO_TYPE_STRUCT || itype == GI_INFO_TYPE_BOXED ||
                     itype == GI_INFO_TYPE_UNION)) {
                    gsize size = sqgi_caller_allocated_size(iface);
                    if (size > 0) {
                        caller_allocated_out[out_idx] = g_malloc0(size);
                        out_storage[out_idx].v_pointer = caller_allocated_out[out_idx];
                        out_args[out_idx].v_pointer = caller_allocated_out[out_idx];
                        allocated_record = TRUE;
                    }
                }
            }
            if (!allocated_record) {
                out_args[out_idx].v_pointer = &out_storage[out_idx];
            }
            arg_to_out[i] = out_idx;
            out_idx++;
        }

        if (dir == GI_DIRECTION_IN || dir == GI_DIRECTION_INOUT) {
            SQInteger sq_idx = (arg_sq_idx[i] >= 0)
                ? (SQInteger)arg_sq_idx[i]
                : (sq_nargs + 1); /* synthesised: triggers "missing arg" path */
            arg_to_in[i] = in_idx;

            gboolean handled = FALSE;
            GITypeTag ttag = plan->args[i].tag;
            if (ttag == GI_TYPE_TAG_INTERFACE && sq_idx <= sq_nargs) {
                GIBaseInfo *iface = plan->args[i].iface;
                if (g_base_info_get_type(iface) == GI_INFO_TYPE_CALLBACK) {
                    SQObjectType st = sq_gettype(v, sq_idx);
                    if (st == OT_CLOSURE || st == OT_NATIVECLOSURE) {
                        SqgiCallbackData *cb = sqgi_callback_new(v, sq_idx);
                        if (plan->args[i].async_ready) {
                            cb->ffi_executable = (gpointer)sqgi_async_ready;
                        } else if (!sqgi_prepare_ffi_callback(cb, (GICallbackInfo *)iface)) {
                            sq_release(v, &cb->fn);
                            g_free(cb);
                            sqgi_gi_free_in_arg_allocs(callable, plan, in_args, arg_to_in, n_args, FALSE);
                            sqgi_call_buffer_free(in_args, in_args_local);
                            sqgi_call_buffer_free(out_args, out_args_local);
                            sqgi_free_caller_allocated_out(caller_allocated_out, n_out_args);
                            sqgi_call_buffer_free(out_storage, out_storage_local);
                            sqgi_call_buffer_free(caller_allocated_out, caller_allocated_out_local);
                            sqgi_call_buffer_free(owned_out_gtypes, owned_out_gtypes_local);
                            sqgi_call_buffer_free(arg_to_in, arg_to_in_local);
                            sqgi_call_buffer_free(arg_to_out, arg_to_out_local);

                            for (guint bi = 0; callback_bindings && bi < callback_bindings->len; bi++) {
                                SqgiCallbackBinding *b = g_ptr_array_index(callback_bindings, bi);
                                sqgi_callback_destroy_notify(b->cb_data);
                                g_free(b);
                            }
                            if(callback_bindings) g_ptr_array_free(callback_bindings, TRUE);
                            return sq_throwerror(v,
                                "sqgi: failed to prepare FFI closure for "
                                "callback (unsupported parameter type)");
                        }

                        in_args[in_idx].v_pointer = cb->ffi_executable;
                        sqgi_callback_register(cb);

                        SqgiCallbackBinding *binding = g_new0(SqgiCallbackBinding, 1);
                        binding->arg_index = i;
                        binding->closure_index = g_arg_info_get_closure(arg_info);
                        binding->destroy_index = g_arg_info_get_destroy(arg_info);
                        binding->scope = g_arg_info_get_scope(arg_info);
                        binding->cb_data = cb;
                        /* ASYNC scope = one-shot callback, no destroy slot
                         * declared → trampoline must release itself after
                         * dispatch. NOTIFIED scope = destroy slot will be
                         * invoked by callee. CALL scope = freed at end of
                         * function invocation below. */
                        if (binding->scope == GI_SCOPE_TYPE_ASYNC &&
                            binding->destroy_index < 0) {
                            cb->free_after_call = TRUE;
                        }
                        if(!callback_bindings) callback_bindings = g_ptr_array_new();
                        g_ptr_array_add(callback_bindings, binding);
                        handled = TRUE;
                    } else if (st == OT_NULL && plan->args[i].nullable) {
                        /* Nullable callback slot: leave NULL pointer. */
                        in_args[in_idx].v_pointer = NULL;
                        handled = TRUE;
                    } else {
                        /* Wrong type in a callback slot would otherwise be
                         * silently passed through as an opaque pointer and
                         * later invoked by the callee as a function pointer
                         * — guaranteed segfault. Reject loudly. */
                        char msg[256];
                        const char *tname;
                        switch (st) {
                            case OT_NULL: tname = "null"; break;
                            case OT_INTEGER: tname = "integer"; break;
                            case OT_FLOAT: tname = "float"; break;
                            case OT_BOOL: tname = "bool"; break;
                            case OT_STRING: tname = "string"; break;
                            case OT_TABLE: tname = "table"; break;
                            case OT_ARRAY: tname = "array"; break;
                            case OT_INSTANCE: tname = "instance"; break;
                            case OT_CLASS: tname = "class"; break;
                            default: tname = "value"; break;
                        }
                        g_snprintf(msg, sizeof(msg),
                            "sqgi: argument '%s' expects a callback "
                            "(closure), got %s",
                            g_base_info_get_name((GIBaseInfo *)arg_info),
                            tname);
                        sqgi_gi_free_in_arg_allocs(callable, plan, in_args, arg_to_in, n_args, FALSE);
                        sqgi_call_buffer_free(in_args, in_args_local);
                        sqgi_call_buffer_free(out_args, out_args_local);
                        sqgi_free_caller_allocated_out(caller_allocated_out, n_out_args);
                        sqgi_call_buffer_free(out_storage, out_storage_local);
                        sqgi_call_buffer_free(caller_allocated_out, caller_allocated_out_local);
                        sqgi_call_buffer_free(owned_out_gtypes, owned_out_gtypes_local);
                        sqgi_call_buffer_free(arg_to_in, arg_to_in_local);
                        sqgi_call_buffer_free(arg_to_out, arg_to_out_local);

                        for (guint bi = 0; callback_bindings && bi < callback_bindings->len; bi++) {
                            SqgiCallbackBinding *b = g_ptr_array_index(callback_bindings, bi);
                            sqgi_callback_destroy_notify(b->cb_data);
                            g_free(b);
                        }
                        if(callback_bindings) g_ptr_array_free(callback_bindings, TRUE);
                        return sq_throwerror(v, msg);
                    }
                }
            }

            if (!handled) {
                if (sq_idx > sq_nargs) {
                    /* Missing arg: for some boxed/struct APIs metadata omits
                     * GI_FUNCTION_IS_METHOD but still expects receiver as first arg. */
                    if (!is_method && i == 0 && sq_gettype(v, 1) == OT_INSTANCE) {
                        SQUserPointer receiver_ptr = NULL;
                        if (SQ_SUCCEEDED(sq_getinstanceup(v, 1, &receiver_ptr, NULL, SQFalse)) && receiver_ptr) {
                            in_args[in_idx].v_pointer = receiver_ptr;
                        } else {
                            memset(&in_args[in_idx], 0, sizeof(GIArgument));
                        }
                    } else {
                        memset(&in_args[in_idx], 0, sizeof(GIArgument));
                    }
                } else {
                    if (SQ_FAILED(sqgi_read_input(v, sq_idx, &plan->args[i],
                                                  user_visible[i], &in_args[in_idx]))) {
                        sqgi_gi_free_in_arg_allocs(callable, plan, in_args, arg_to_in, n_args, FALSE);
                        sqgi_call_buffer_free(in_args, in_args_local);
                        sqgi_call_buffer_free(out_args, out_args_local);
                        sqgi_free_caller_allocated_out(caller_allocated_out, n_out_args);
                        sqgi_call_buffer_free(out_storage, out_storage_local);
                        sqgi_call_buffer_free(caller_allocated_out, caller_allocated_out_local);
                        sqgi_call_buffer_free(owned_out_gtypes, owned_out_gtypes_local);
                        sqgi_call_buffer_free(arg_to_in, arg_to_in_local);
                        sqgi_call_buffer_free(arg_to_out, arg_to_out_local);

                        for (guint bi = 0; callback_bindings && bi < callback_bindings->len; bi++) {
                            SqgiCallbackBinding *b = g_ptr_array_index(callback_bindings, bi);
                            sqgi_callback_destroy_notify(b->cb_data);
                            g_free(b);
                        }
                        if(callback_bindings) g_ptr_array_free(callback_bindings, TRUE);
                        return SQ_ERROR;
                    }
                }
            }
            in_idx++;
        }

    }

    /* Auto-fill array length in-args from the actual array size when the
     * caller passed a Squirrel string/array/GBytes for the corresponding
     * array param. This mirrors PyGObject convention so callers can write
     *   stream.write_all("hello", null)
     * without manually computing the length. */
    for (gint i = 0; i < n_args; i++) {
        GITypeInfo *ati = plan->args[i].type;
        if (plan->args[i].tag == GI_TYPE_TAG_ARRAY &&
            g_type_info_get_array_type(ati) == GI_ARRAY_TYPE_C) {
            gint len_arg_idx = g_type_info_get_array_length(ati);
            if (len_arg_idx >= 0 && len_arg_idx < n_args &&
                arg_to_in[i] >= 0 && arg_to_in[len_arg_idx] >= 0 &&
                arg_sq_idx[i] >= 0) {
                SQInteger sq_idx = arg_sq_idx[i];
                SQInteger slen = -1;
                if (sq_idx <= sq_nargs) {
                    SQObjectType st = sq_gettype(v, sq_idx);
                    if (st == OT_STRING || st == OT_ARRAY) {
                        slen = sq_getsize(v, sq_idx);
                    } else if (st == OT_INSTANCE) {
                        /* GBytes-like instance: use g_bytes_get_size if it
                         * happens to be a GBytes; otherwise leave the
                         * explicit length the caller provided alone. */
                        SQUserPointer p = NULL;
                        if (SQ_SUCCEEDED(sq_getinstanceup(v, sq_idx, &p, NULL, SQFalse)) && p) {
                            /* Best-effort: only treat as GBytes when the
                             * element type is byte-sized; safer than poking
                             * arbitrary boxed instances. */
                            GITypeInfo *elem = g_type_info_get_param_type(ati, 0);
                            GITypeTag et = g_type_info_get_tag(elem);
                            if (et == GI_TYPE_TAG_UINT8 || et == GI_TYPE_TAG_INT8) {
                                gsize n = 0;
                                (void)g_bytes_get_data((GBytes *)p, &n);
                                slen = (SQInteger)n;
                            }
                            g_base_info_unref(elem);
                        }
                    }
                }
                if (slen >= 0) {
                    gint lp = arg_to_in[len_arg_idx];
                    GITypeInfo *lti = plan->args[len_arg_idx].type;
                    GITypeTag ltag = g_type_info_get_tag(lti);
                    switch (ltag) {
                    case GI_TYPE_TAG_INT8:   in_args[lp].v_int8   = (gint8)slen;   break;
                    case GI_TYPE_TAG_UINT8:  in_args[lp].v_uint8  = (guint8)slen;  break;
                    case GI_TYPE_TAG_INT16:  in_args[lp].v_int16  = (gint16)slen;  break;
                    case GI_TYPE_TAG_UINT16: in_args[lp].v_uint16 = (guint16)slen; break;
                    case GI_TYPE_TAG_INT32:  in_args[lp].v_int32  = (gint32)slen;  break;
                    case GI_TYPE_TAG_UINT32: in_args[lp].v_uint32 = (guint32)slen; break;
                    case GI_TYPE_TAG_INT64:  in_args[lp].v_int64  = (gint64)slen;  break;
                    case GI_TYPE_TAG_UINT64: in_args[lp].v_uint64 = (guint64)slen; break;
                    default: break;
                    }
                }
            }
        }
    }

    for (guint bi = 0; callback_bindings && bi < callback_bindings->len; bi++) {
        SqgiCallbackBinding *b = g_ptr_array_index(callback_bindings, bi);
        if (b->closure_index >= 0 && b->closure_index < n_args) {
            gint pos = arg_to_in[b->closure_index];
            if (pos >= 0) in_args[pos].v_pointer = b->cb_data;
        }
        if (b->destroy_index >= 0 && b->destroy_index < n_args) {
            gint pos = arg_to_in[b->destroy_index];
            if (pos >= 0) {
                in_args[pos].v_pointer = (gpointer)sqgi_callback_destroy_notify;
                /* Legacy calls can explicitly supply the hidden destroy
                 * callback. Our notifier replaces it, so its FFI wrapper is
                 * never handed to the callee and must be freed after this
                 * call instead of waiting for an async notification. */
                for (guint other = 0; other < callback_bindings->len; ++other) {
                    SqgiCallbackBinding *unused = g_ptr_array_index(callback_bindings, other);
                    if (unused->arg_index == b->destroy_index)
                        unused->scope = GI_SCOPE_TYPE_CALL;
                }
            }
        }
    }

    sqgi_gi_ref_transfer_full_object_inputs(plan, in_args, arg_to_in, n_args);

    /* Invoke */
    GError *error = NULL;
    gboolean ok = sqgi_call_plan_invoke(plan, info, in_args, total_in,
                                        out_args, &return_arg, &error);

    if (!ok) {
        /* A callee-reported GError still means native code ran and consumed
         * transfer-full arguments. Only GI invocation errors precede dispatch. */
        gboolean invoked = error && error->domain != G_INVOKE_ERROR;
        sqgi_gi_free_in_arg_allocs(callable, plan, in_args, arg_to_in, n_args, invoked);
        for (guint bi = 0; callback_bindings && bi < callback_bindings->len; bi++) {
            SqgiCallbackBinding *b = g_ptr_array_index(callback_bindings, bi);
            sqgi_callback_destroy_notify(b->cb_data);
            g_free(b);
        }
        if(callback_bindings) g_ptr_array_free(callback_bindings, TRUE);
        sqgi_call_buffer_free(in_args, in_args_local);
        sqgi_call_buffer_free(out_args, out_args_local);
        sqgi_free_caller_allocated_out(caller_allocated_out, n_out_args);
        sqgi_call_buffer_free(out_storage, out_storage_local);
        sqgi_call_buffer_free(caller_allocated_out, caller_allocated_out_local);
        sqgi_call_buffer_free(owned_out_gtypes, owned_out_gtypes_local);
        sqgi_call_buffer_free(arg_to_in, arg_to_in_local);
        sqgi_call_buffer_free(arg_to_out, arg_to_out_local);

        SQRESULT res = sqgi_gerror_throw(v, error, "unknown GI invocation error");
        return res;
    }

    for (gint i = 0; i < n_args; i++) {
        gint out_pos = arg_to_out[i];
        if (out_pos < 0 || !caller_allocated_out[out_pos]) continue;

        GITypeInfo *ti = plan->args[i].type;
        if (g_type_info_get_tag(ti) == GI_TYPE_TAG_INTERFACE) {
            GIBaseInfo *iface = plan->args[i].iface;
            GType gtype = g_registered_type_info_get_g_type((GIRegisteredTypeInfo *)iface);
            if (gtype != G_TYPE_INVALID && gtype != G_TYPE_NONE &&
                g_type_is_a(gtype, G_TYPE_BOXED)) {
                gpointer boxed = g_boxed_copy(gtype, caller_allocated_out[out_pos]);
                g_free(caller_allocated_out[out_pos]);
                caller_allocated_out[out_pos] = NULL;
                out_storage[out_pos].v_pointer = boxed;
                owned_out_gtypes[out_pos] = gtype;
            } else {
                /* Keep the caller-allocated record alive for the wrapper.
                 * Plain non-boxed records have no generic destroy hook. */
                caller_allocated_out[out_pos] = NULL;
            }
        }
    }

    /* Marshal return value */
    GITypeInfo *ret_type = plan->return_type;
    GITransfer  ret_transfer = plan->return_transfer;

    gboolean pushed_return = FALSE;
    GITypeTag ret_tag = plan->return_tag;

    /* NULL byte-array return (e.g. read_line_finish at EOF) → Squirrel null,
     * not an empty array. The default ARRAY push path would call
     * sq_newarray(v, 0) which masquerades EOF as an empty result. */
    if (ret_tag == GI_TYPE_TAG_ARRAY && !return_arg.v_pointer) {
        GITypeInfo *elem_type = g_type_info_get_param_type(ret_type, 0);
        GITypeTag elem_tag = g_type_info_get_tag(elem_type);
        if (elem_tag == GI_TYPE_TAG_UINT8 || elem_tag == GI_TYPE_TAG_INT8) {
            sq_pushnull(v);
            pushed_return = TRUE;
        }
        g_base_info_unref(elem_type);
    }

    /* Special-case: byte arrays returned with an out-length argument (e.g. GBytes.get_data).
     * Convert them into Squirrel strings so scripts can write/download binary payloads. */
    if (!pushed_return && ret_tag == GI_TYPE_TAG_ARRAY && return_arg.v_pointer) {
        GITypeInfo *elem_type = g_type_info_get_param_type(ret_type, 0);
        GITypeTag elem_tag = g_type_info_get_tag(elem_type);
        gint len_arg_idx = g_type_info_get_array_length(ret_type);
        gssize len = -1;

        if (len_arg_idx >= 0 && len_arg_idx < n_args) {
            gint out_pos = arg_to_out[len_arg_idx];
            if (out_pos >= 0 && out_pos < n_out_args) {
                GITypeInfo *len_arg_type = plan->args[len_arg_idx].type;
                len = sqgi_gi_argument_to_length(&out_storage[out_pos], len_arg_type);
            }
        }

        if (len <= 0) {
            const char *fn_name = g_base_info_get_name((GIBaseInfo *)info);
            GIBaseInfo *container = g_base_info_get_container((GIBaseInfo *)info);
            const char *container_name = container ? g_base_info_get_name(container) : NULL;
            const char *container_ns = container ? g_base_info_get_namespace(container) : NULL;
            if (fn_name && container_name && container_ns &&
                strcmp(fn_name, "get_data") == 0 &&
                strcmp(container_name, "Bytes") == 0 &&
                strcmp(container_ns, "GLib") == 0) {
                SQUserPointer receiver_ptr = NULL;
                if (SQ_SUCCEEDED(sq_getinstanceup(v, 1, &receiver_ptr, NULL, SQFalse)) && receiver_ptr) {
                    len = (gssize)g_bytes_get_size((GBytes *)receiver_ptr);
                }
            }
        }

        /* Zero-terminated guint8* return (e.g. read_line_finish): no length
         * arg, just walk until NUL. The default array-push path treats this
         * as a pointer array, which corrupts the data. */
        if (len < 0 && g_type_info_is_zero_terminated(ret_type) &&
            (elem_tag == GI_TYPE_TAG_UINT8 || elem_tag == GI_TYPE_TAG_INT8)) {
            len = (gssize)strlen((const char *)return_arg.v_pointer);
        }

        if (len >= 0 && (elem_tag == GI_TYPE_TAG_UINT8 || elem_tag == GI_TYPE_TAG_INT8)) {
            sq_pushstring(v, (const SQChar *)return_arg.v_pointer, (SQInteger)len);
            pushed_return = TRUE;
            /* Release the GLib-allocated buffer if the callee transferred it
             * (e.g. g_base64_decode returns a guint8* with transfer-full). */
            if (ret_transfer == GI_TRANSFER_EVERYTHING) {
                g_free(return_arg.v_pointer);
                return_arg.v_pointer = NULL;
            }
        } else if (len >= 0) {
            sqgi_push_gi_argument_with_length(v, &return_arg, ret_type, ret_transfer, len);
            pushed_return = TRUE;
        }

        g_base_info_unref(elem_type);
    }

    if (!pushed_return) {
        GIBaseInfo *iface = plan->return_iface;
        if (is_constructor && return_arg.v_pointer && iface &&
            g_base_info_get_type(iface) != GI_INFO_TYPE_OBJECT &&
            g_base_info_get_type(iface) != GI_INFO_TYPE_INTERFACE) {
            /* Boxed constructors keep the record wrapper and release hook. */
            sqgi_push_constructor_record(v, iface, return_arg.v_pointer, ret_transfer);
        } else {
            sqgi_push_gi_value(v, &return_arg, ret_type, ret_tag, iface, ret_transfer, -1);
        }
    }

    /* Squirrel native calls only surface the topmost stack value as the
     * return. So we adapt multi-value semantics into a single result:
     *  - If return is void/bool AND there is at least one user-visible
     *    out-arg, we drop the return value and push the out-arg(s) instead.
     *  - If exactly one user-visible out-arg results, return it directly.
     *  - If multiple, pack them into an array (with the original return
     *    value prepended unless it was void/bool).
     * Array-length args (for the return value or any out-arg array) are
     * skipped — they are only metadata. */
    const gint *skip_as_length = plan->skip_length;
    gint visible_out_args = plan->n_visible_out;

    gboolean drop_return =
        visible_out_args > 0 &&
        (ret_tag == GI_TYPE_TAG_VOID || ret_tag == GI_TYPE_TAG_BOOLEAN);

    SQInteger n_returned;
    if (drop_return) {
        /* Replace the pushed return with the first out-arg, then push the rest;
         * if 1 out-arg → single value, else build an array. */
        sq_poptop(v); /* discard return value we previously pushed */
        if (visible_out_args == 1) {
            for (gint i = 0; i < n_args; i++) {
                GIDirection dir = plan->args[i].direction;
                if ((dir == GI_DIRECTION_OUT || dir == GI_DIRECTION_INOUT) && !skip_as_length[i]) {
                    GITypeInfo *ati = plan->args[i].type;
                    GITransfer  atransfer = plan->args[i].transfer;
                    sqgi_push_out_arg(v, plan, i, ati, atransfer,
                                      out_storage, arg_to_out, n_args,
                                      owned_out_gtypes);
                    break;
                }
            }
            n_returned = 1;
        } else {
            sq_newarray(v, 0);
            for (gint i = 0; i < n_args; i++) {
                GIDirection dir = plan->args[i].direction;
                if ((dir == GI_DIRECTION_OUT || dir == GI_DIRECTION_INOUT) && !skip_as_length[i]) {
                    GITypeInfo *ati = plan->args[i].type;
                    GITransfer  atransfer = plan->args[i].transfer;
                    sqgi_push_out_arg(v, plan, i, ati, atransfer,
                                      out_storage, arg_to_out, n_args,
                                      owned_out_gtypes);
                    sq_arrayappend(v, -2);
                }
            }
            n_returned = 1;
        }
    } else if (visible_out_args > 0) {
        /* Keep return value and prepend it to an array of out-args */
        /* Take the return value already on top, build an array containing it
         * plus all out-args, replace top with array. */
        sq_newarray(v, 0);
        sq_push(v, -2);       /* push the return value */
        sq_arrayappend(v, -2);
        for (gint i = 0; i < n_args; i++) {
            GIDirection dir = plan->args[i].direction;
            if ((dir == GI_DIRECTION_OUT || dir == GI_DIRECTION_INOUT) && !skip_as_length[i]) {
                GITypeInfo *ati = plan->args[i].type;
                GITransfer  atransfer = plan->args[i].transfer;
                sqgi_push_out_arg(v, plan, i, ati, atransfer,
                                  out_storage, arg_to_out, n_args,
                                  owned_out_gtypes);
                sq_arrayappend(v, -2);
            }
        }
        sq_remove(v, -2); /* remove original return value */
        n_returned = 1;
    } else {
        n_returned = 1;
    }



    for (guint bi = 0; callback_bindings && bi < callback_bindings->len; bi++) {
        SqgiCallbackBinding *b = g_ptr_array_index(callback_bindings, bi);
        if (b->scope == GI_SCOPE_TYPE_CALL) {
            sqgi_callback_destroy_notify(b->cb_data);
        }
        g_free(b);
    }
    if(callback_bindings) g_ptr_array_free(callback_bindings, TRUE);

    sqgi_gi_free_in_arg_allocs(callable, plan, in_args, arg_to_in, n_args, TRUE);
    sqgi_call_buffer_free(in_args, in_args_local);
    sqgi_call_buffer_free(out_args, out_args_local);
    sqgi_free_caller_allocated_out(caller_allocated_out, n_out_args);
    sqgi_call_buffer_free(out_storage, out_storage_local);
    sqgi_call_buffer_free(caller_allocated_out, caller_allocated_out_local);
    sqgi_call_buffer_free(owned_out_gtypes, owned_out_gtypes_local);
    sqgi_call_buffer_free(arg_to_in, arg_to_in_local);
    sqgi_call_buffer_free(arg_to_out, arg_to_out_local);

    return n_returned;
}

/* ── Public: wrap a GI function as a closure ─────────────────────────────── */

/* Both paths read the clock afresh. The ordinary wrapper handles argument
 * diagnostics and calls that need a visible native frame. */
static SQInteger monotonic_us(void) { return (SQInteger)g_get_monotonic_time(); }
static SQInteger real_us(void) { return (SQInteger)g_get_real_time(); }

static SQInteger gi_monotonic_time(HSQUIRRELVM v)
{
    if (sq_gettop(v) != 2) return gi_function_call(v);
    sq_pushinteger(v, monotonic_us());
    return 1;
}

static SQInteger gi_real_time(HSQUIRRELVM v)
{
    if (sq_gettop(v) != 2) return gi_function_call(v);
    sq_pushinteger(v, real_us());
    return 1;
}

/* A pool can keep the socket, but its state changes between every two
 * calls. Use the same signed 32-bit flags conversion as the GI bridge. */
static SQInteger gi_socket_condition_check(HSQUIRRELVM v)
{
    if (sq_gettop(v) != 3) return gi_function_call(v);
    GObject *obj = sqgi_gi_object_get_instance(v, 1);
    if (!G_IS_SOCKET(obj))
        return sq_throwerror(v, "condition_check: expected a GSocket");
    if (sq_gettype(v, 2) != OT_INTEGER) return gi_function_call(v);
    SQInteger flags;
    if (SQ_FAILED(sq_getinteger(v, 2, &flags))) return SQ_ERROR;
    GIOCondition state = g_socket_condition_check(G_SOCKET(obj), (GIOCondition)(gint32)flags);
    sq_pushinteger(v, (SQInteger)(gint32)state);
    return 1;
}

static gboolean io_condition_type(GIBaseInfo *iface)
{
    return iface && g_base_info_get_type(iface) == GI_INFO_TYPE_FLAGS &&
        g_registered_type_info_get_g_type((GIRegisteredTypeInfo *)iface) == G_TYPE_IO_CONDITION;
}

/* The string stays rooted until GLib has taken its own binary copy. A
 * suspended write can keep that GBytes alive after the source is gone. */
static SQInteger gi_bytes_new(HSQUIRRELVM v)
{
    SQInteger top = sq_gettop(v);
    if (top != 3 && top != 4) return gi_function_call(v);
    SQObjectType kind = sq_gettype(v, 2);
    if (kind != OT_STRING && kind != OT_NULL)
        return sq_throwerror(v, "Bytes.new: expected a binary string or null");
    if (top == 4) {
        /* Legacy calls use the actual string size in the GI bridge. Null
         * has no such inferred length and is only valid with size zero. */
        SQInteger size;
        if (sq_gettype(v, 3) != OT_INTEGER || SQ_FAILED(sq_getinteger(v, 3, &size)) ||
            (kind == OT_NULL && size != 0))
            return sq_throwerror(v, "Bytes.new: invalid size");
        return gi_function_call(v);
    }
    if (kind == OT_NULL) return gi_function_call(v);
    const SQChar *data;
    SQInteger length;
    if (SQ_FAILED(sq_getstringandsize(v, 2, &data, &length)) ||
        length < 0 || (SQInteger)(gsize)length != length)
        return sq_throwerror(v, "Bytes.new: invalid byte string");
    if (SQ_FAILED(sqgi_gi_object_lookup_class(v, "GLib.Bytes")))
        return gi_function_call(v);
    if (SQ_FAILED(sq_createinstance(v, -1)))
        return sq_throwerror(v, "Bytes.new: cannot create wrapper");
    sq_remove(v, -2);
    GBytes *bytes = g_bytes_new(data, (gsize)length);
    sq_setinstanceup(v, -1, bytes);
    sqgi_boxed_track_ownership(v, -1, bytes, G_TYPE_BYTES);
    return 1;
}

static gboolean bytes_constructor(const SqgiCallPlan *p, GIBaseInfo *owner)
{
    if (p->flags != GI_FUNCTION_IS_CONSTRUCTOR || p->n_args != 2 ||
        !p->invoker || p->invoker->native_address != (gpointer)g_bytes_new ||
        p->return_transfer != GI_TRANSFER_EVERYTHING || !p->return_iface ||
        !g_type_info_is_pointer(p->return_type) || !g_base_info_equal(p->return_iface, owner))
        return FALSE;
    const SqgiCallArg *data = &p->args[0], *size = &p->args[1];
    if (data->direction != GI_DIRECTION_IN || data->transfer != GI_TRANSFER_NOTHING ||
        data->tag != GI_TYPE_TAG_ARRAY || !g_type_info_is_pointer(data->type) ||
        g_type_info_get_array_type(data->type) != GI_ARRAY_TYPE_C ||
        g_type_info_get_array_length(data->type) != 1 || g_type_info_is_zero_terminated(data->type) ||
        size->direction != GI_DIRECTION_IN || size->transfer != GI_TRANSFER_NOTHING ||
        size->tag != (sizeof(gsize) == 8 ? GI_TYPE_TAG_UINT64 : GI_TYPE_TAG_UINT32) ||
        g_type_info_is_pointer(size->type))
        return FALSE;
    GITypeInfo *element = g_type_info_get_param_type(data->type, 0);
    if (!element) return FALSE;
    gboolean match = g_type_info_get_tag(element) == GI_TYPE_TAG_UINT8 &&
        !g_type_info_is_pointer(element);
    g_base_info_unref(element);
    return match;
}

static SQFUNCTION gi_call_entry(SqgiFuncData *fn, const char *name)
{
    /* Names only filter candidates. Require the exact linked GLib function
     * and signature before bypassing libffi. Other plans stay lazy. */
    GIBaseInfo *info = (GIBaseInfo *)fn->info;
    if (name && !strcmp(name, "new") && !g_strcmp0(g_base_info_get_namespace(info), "GLib")) {
        GIBaseInfo *owner = g_base_info_get_container(info);
        if (owner && g_base_info_get_type(owner) == GI_INFO_TYPE_STRUCT &&
            !g_strcmp0(g_base_info_get_name(owner), "Bytes") &&
            g_registered_type_info_get_g_type((GIRegisteredTypeInfo *)owner) == G_TYPE_BYTES) {
            fn->plan = sqgi_call_plan_new(fn->info);
            if (bytes_constructor(fn->plan, owner)) return gi_bytes_new;
        }
        return gi_function_call;
    }
    if (name && !strcmp(name, "condition_check") &&
        !g_strcmp0(g_base_info_get_namespace(info), "Gio")) {
        GIBaseInfo *owner = g_base_info_get_container(info);
        if (!owner || g_base_info_get_type(owner) != GI_INFO_TYPE_OBJECT ||
            g_registered_type_info_get_g_type((GIRegisteredTypeInfo *)owner) != G_TYPE_SOCKET)
            return gi_function_call;
        const SqgiCallPlan *p = fn->plan = sqgi_call_plan_new(fn->info);
        if (p->flags == GI_FUNCTION_IS_METHOD && p->n_args == 1 && p->direct_inputs == 1 &&
            p->invoker && p->invoker->native_address == (gpointer)g_socket_condition_check &&
            p->args[0].direction == GI_DIRECTION_IN && !p->args[0].nullable &&
            !g_type_info_is_pointer(p->args[0].type) && io_condition_type(p->args[0].iface) &&
            !g_type_info_is_pointer(p->return_type) && io_condition_type(p->return_iface))
            return gi_socket_condition_check;
        return gi_function_call;
    }
    if (!name || (strcmp(name, "get_monotonic_time") && strcmp(name, "get_real_time")) ||
        g_base_info_get_container(info) || g_strcmp0(g_base_info_get_namespace(info), "GLib"))
        return gi_function_call;

    const SqgiCallPlan *plan = fn->plan = sqgi_call_plan_new(fn->info);
    if (plan->flags || plan->n_args || !plan->invoker ||
        plan->return_tag != GI_TYPE_TAG_INT64 || g_type_info_is_pointer(plan->return_type))
        return gi_function_call;
    if (plan->invoker->native_address == (gpointer)g_get_monotonic_time) return gi_monotonic_time;
    if (plan->invoker->native_address == (gpointer)g_get_real_time) return gi_real_time;
    return gi_function_call;
}

void sqgi_gi_wrap_function(HSQUIRRELVM v, GIFunctionInfo *info)
{
    /* Allocate userdata to hold the GIFunctionInfo* with a release hook */
    SqgiFuncData *d = (SqgiFuncData *)sq_newuserdata(v, sizeof(SqgiFuncData));
    d->info = (GIFunctionInfo *)g_base_info_ref((GIBaseInfo *)info);
    d->plan = NULL;
    sq_setreleasehook(v, -1, sqgi_func_data_release);

    /* Create closure capturing the userdata as its one free variable */
    const char *sym = g_base_info_get_name((GIBaseInfo *)info);
    SQFUNCTION entry = gi_call_entry(d, sym);
    sq_newclosure(v, entry, 1);
    static SqgiIntegerGetter monotonic = monotonic_us, real = real_us;
    if (entry == gi_monotonic_time) sqgi_set_integer_getter(v, &monotonic);
    if (entry == gi_real_time) sqgi_set_integer_getter(v, &real);
    if (sym) sq_setnativeclosurename(v, -1, sym);
}

/* ── Public: build enum/flags table ─────────────────────────────────────────*/

void sqgi_gi_push_enum_table(HSQUIRRELVM v, GIEnumInfo *info)
{
    sq_newtable(v);
    gint n = g_enum_info_get_n_values(info);
    for (gint i = 0; i < n; i++) {
        GIValueInfo *vinfo = g_enum_info_get_value(info, i);
        const char *name = g_base_info_get_name((GIBaseInfo *)vinfo);
        gint64 val = g_value_info_get_value(vinfo);

        sq_pushstring(v, name, -1);
        sq_pushinteger(v, (SQInteger)val);
        sq_rawset(v, -3);

        g_base_info_unref(vinfo);
    }
}

/* ── Namespace loader ────────────────────────────────────────────────────── */

SQRESULT sqgi_gi_load_namespace(HSQUIRRELVM v, const char *namespace_name,
                                const char *version)
{
    SQGI_STACK_CHECK_BEGIN(v);
    GError *error = NULL;
    GIRepository *repo = g_irepository_get_default();

    /* Check if already loaded — if root table already has this key, return.
     * sq_get pops the key on both success and failure; on success it pushes
     * the value, on failure it pushes nothing. */
    sq_pushroottable(v);
    sq_pushstring(v, namespace_name, -1);
    if (SQ_SUCCEEDED(sq_get(v, -2))) {
        /* Already loaded; leave it on stack as return value */
        sq_remove(v, -2); /* remove root table */
        SQGI_STACK_CHECK_END(v, 1);
        return SQ_OK;
    }
    sq_pop(v, 1); /* pop root table */

    GITypelib *typelib = g_irepository_require(repo, namespace_name, version,
                                               (GIRepositoryLoadFlags)0, &error);
    if (!typelib) {
        char *fallback = sqgi_gi_namespace_error_message(namespace_name, version);
        SQRESULT res = sqgi_gerror_throw(v, error, fallback);
        g_free(fallback);
        SQGI_STACK_CHECK_END(v, 0);
        return res;
    }

    /* Preload immediate dependencies first so parent classes across
     * namespaces (e.g. Gtk.Application -> Gio.Application) are registered
     * before class construction in this namespace. */
    gchar **deps = g_irepository_get_immediate_dependencies(repo, namespace_name);
    if (deps) {
        for (gint di = 0; deps[di] != NULL; di++) {
            const char *dep = deps[di];
            const char *dash = strrchr(dep, '-');
            char dep_ns[128] = {0};
            const char *dep_ver = NULL;

            if (dash && dash > dep) {
                gsize ns_len = (gsize)(dash - dep);
                if (ns_len >= sizeof(dep_ns)) ns_len = sizeof(dep_ns) - 1;
                memcpy(dep_ns, dep, ns_len);
                dep_ns[ns_len] = '\0';
                dep_ver = dash + 1;
            } else {
                snprintf(dep_ns, sizeof(dep_ns), "%s", dep);
            }

            if (dep_ns[0] != '\0') {
                SQInteger top_before = sq_gettop(v);
                SQRESULT dep_res = sqgi_gi_load_namespace(v, dep_ns, dep_ver);
                sq_settop(v, top_before);
                if (SQ_FAILED(dep_res)) {
                    g_strfreev(deps);
                    SQGI_STACK_CHECK_END(v, 0);
                    return dep_res;
                }
            }
        }
        g_strfreev(deps);
    }

    /* Build namespace table */
    sq_newtable(v); /* ns_table */

    gint n = g_irepository_get_n_infos(repo, namespace_name);
    for (gint i = 0; i < n; i++) {
        GIBaseInfo *info = g_irepository_get_info(repo, namespace_name, i);
        if (!info) {
            if (sqgi_trace_gi_import_enabled()) {
                fprintf(stderr, "[sqgi] skipping null GI info ns=%s i=%d\n",
                        sqgi_safe_str(namespace_name), (int)i);
                fflush(stderr);
            }
            continue;
        }

        GIInfoType type = g_base_info_get_type(info);
        const char *name = g_base_info_get_name(info);

        sqgi_trace_gi_import(namespace_name, i, type, name);

        if (!name || name[0] == '\0') {
            if (sqgi_trace_gi_import_enabled()) {
                fprintf(stderr, "[sqgi] skipping unnamed GI info ns=%s i=%d type=%d\n",
                        sqgi_safe_str(namespace_name), (int)i, (int)type);
                fflush(stderr);
            }
            g_base_info_unref(info);
            continue;
        }

        switch (type) {
        case GI_INFO_TYPE_FUNCTION:
            sq_pushstring(v, name, -1);
            sqgi_gi_wrap_function(v, (GIFunctionInfo *)info);
            sq_rawset(v, -3);
            break;

        case GI_INFO_TYPE_OBJECT:
            if (sqgi_trace_gi_import_enabled()) {
                const char *type_name =
                    g_registered_type_info_get_type_name((GIRegisteredTypeInfo *)info);
                fprintf(stderr, "[sqgi] build object class ns=%s name=%s gtype=%s\n",
                        sqgi_safe_str(namespace_name), sqgi_safe_str(name),
                        sqgi_safe_str(type_name));
                fflush(stderr);
            }
            sq_pushstring(v, name, -1);
            sqgi_gi_object_build_class(v, (GIObjectInfo *)info);
            sq_rawset(v, -3);
            break;

        case GI_INFO_TYPE_INTERFACE:
            if (sqgi_trace_gi_import_enabled()) {
                const char *type_name =
                    g_registered_type_info_get_type_name((GIRegisteredTypeInfo *)info);
                fprintf(stderr, "[sqgi] build interface class ns=%s name=%s gtype=%s\n",
                        sqgi_safe_str(namespace_name), sqgi_safe_str(name),
                        sqgi_safe_str(type_name));
                fflush(stderr);
            }
            sq_pushstring(v, name, -1);
            sqgi_gi_object_build_interface_class(v, (GIInterfaceInfo *)info);
            sq_rawset(v, -3);
            break;

        case GI_INFO_TYPE_ENUM:
        case GI_INFO_TYPE_FLAGS:
            sq_pushstring(v, name, -1);
            sqgi_gi_push_enum_table(v, (GIEnumInfo *)info);
            sq_rawset(v, -3);
            break;

        case GI_INFO_TYPE_CONSTANT: {
            GIArgument cval;
            GITypeInfo *ctype = g_constant_info_get_type((GIConstantInfo *)info);
            g_constant_info_get_value((GIConstantInfo *)info, &cval);
            sq_pushstring(v, name, -1);
            sqgi_push_gi_argument(v, &cval, ctype, GI_TRANSFER_NOTHING);
            sq_rawset(v, -3);
            /* The constant value memory (typically a heap-duped string) is
             * owned by GLib's GI machinery via g_memdup2 — release it here
             * since sqgi_push_gi_argument copied/converted whatever it
             * needed. */
            g_constant_info_free_value((GIConstantInfo *)info, &cval);
            g_base_info_unref(ctype);
            break;
        }

        case GI_INFO_TYPE_STRUCT:
            sq_pushstring(v, name, -1);
            /* Foreign records (e.g. cairo_t, cairo_surface_t) have no
             * GI-marshallable layout; build the class through their native
             * binding when one is registered. */
            if (g_struct_info_is_foreign((GIStructInfo *)info)) {
                char fkey[256];
                snprintf(fkey, sizeof(fkey), "%s.%s",
                         sqgi_safe_str(g_base_info_get_namespace(info)), name);
                if (SQ_SUCCEEDED(sqgi_gi_object_lookup_class(v, fkey))) {
                    sq_rawset(v, -3);
                    break;
                }
            }
            sqgi_gi_object_build_struct_class(v, (GIStructInfo *)info);
            sq_rawset(v, -3);
            break;

        case GI_INFO_TYPE_UNION:
            /* Do not feed GIUnionInfo into the struct builder. Some GLib
             * records, notably GLib.Mutex on Windows/MSYS2, are exposed as
             * unions. Treating them as GIStructInfo corrupts the GI access
             * path and can crash during import. Proper union wrapping can be
             * added later; for now, skip these low-level C ABI records. */
            if (sqgi_trace_gi_import_enabled()) {
                fprintf(stderr, "[sqgi] skipping union ns=%s name=%s\n",
                        sqgi_safe_str(namespace_name), sqgi_safe_str(name));
                fflush(stderr);
            }
            break;

        default:
            break;
        }

        g_base_info_unref(info);
    }

    /* Per-namespace overlays: splice native bindings into the GI table for
     * libraries whose GIR declares its records as `foreign` (cairo). */
    if (strcmp(namespace_name, "cairo") == 0) {
        sqgi_cairo_overlay_namespace(v);
    }

    /* Register namespace table in root table */
    sq_pushroottable(v);
    sq_pushstring(v, namespace_name, -1);
    sq_push(v, -3);     /* push ns_table again */
    sq_rawset(v, -3);   /* root[namespace_name] = ns_table */
    sq_pop(v, 1);       /* pop root table */

    /* ns_table is still on top as return value */
    SQGI_STACK_CHECK_END(v, 1);
    return SQ_OK;
}

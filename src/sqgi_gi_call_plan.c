#include "sqgi_gi_call_plan.h"

static gboolean is_input(GIDirection d) { return d == GI_DIRECTION_IN || d == GI_DIRECTION_INOUT; }
static gboolean is_output(GIDirection d) { return d == GI_DIRECTION_OUT || d == GI_DIRECTION_INOUT; }

/* A single visible integer OUT after plain inputs can use the caller's
 * GIArgument directly. The existing Squirrel convention returns this value
 * alone for void and boolean functions. Reject INOUT and hidden lengths. */
static gboolean trailing_integer(const SqgiCallPlan *p)
{
    if (p->n_out != 1 || p->n_visible_out != 1 || p->n_args != p->n_in + 1 ||
        p->n_visible != p->n_in || p->flags & ~(GI_FUNCTION_IS_METHOD | GI_FUNCTION_THROWS) ||
        (p->return_tag != GI_TYPE_TAG_BOOLEAN && p->return_tag != GI_TYPE_TAG_VOID) ||
        g_type_info_is_pointer(p->return_type))
        return FALSE;
    const SqgiCallArg *out = &p->args[p->n_in];
    if (out->direction != GI_DIRECTION_OUT || out->tag < GI_TYPE_TAG_INT8 ||
        out->tag > GI_TYPE_TAG_UINT64 || g_type_info_is_pointer(out->type) ||
        g_arg_info_is_caller_allocates(out->info))
        return FALSE;
    for (gint i = 0; i < p->n_in; ++i) {
        const SqgiCallArg *arg = &p->args[i];
        if (arg->transfer != GI_TRANSFER_NOTHING ||
            (arg->tag != GI_TYPE_TAG_UTF8 && arg->tag != GI_TYPE_TAG_FILENAME &&
             (arg->tag < GI_TYPE_TAG_BOOLEAN || arg->tag > GI_TYPE_TAG_DOUBLE ||
              g_type_info_is_pointer(arg->type))))
            return FALSE;
    }
    return TRUE;
}

SqgiCallPlan *sqgi_call_plan_new(GIFunctionInfo *info)
{
    GICallableInfo *callable = (GICallableInfo *)info;
    SqgiCallPlan *p = g_new0(SqgiCallPlan, 1);
    p->n_args = g_callable_info_get_n_args(callable);
    p->flags = g_function_info_get_flags(info);
    p->return_type = g_callable_info_get_return_type(callable);
    p->return_tag = g_type_info_get_tag(p->return_type);
    if(p->return_tag == GI_TYPE_TAG_INTERFACE)
        p->return_iface = g_type_info_get_interface(p->return_type);
    p->return_transfer = g_callable_info_get_caller_owns(callable);
    gint count = MAX(p->n_args, 1);
    p->args = g_new0(SqgiCallArg, count);
    p->visible = g_new0(gboolean, count);
    p->compact_slots = g_new(gint, count);
    p->legacy_slots = g_new(gint, count);
    p->skip_length = g_new0(gint, count);
    for(gint i=0; i<p->n_args; ++i) {
        SqgiCallArg *a = &p->args[i];
        a->info = g_callable_info_get_arg(callable, i);
        a->type = g_arg_info_get_type(a->info);
        a->direction = g_arg_info_get_direction(a->info);
        a->tag = g_type_info_get_tag(a->type);
        a->nullable = g_arg_info_may_be_null(a->info);
        a->transfer = g_arg_info_get_ownership_transfer(a->info);
        p->visible[i] = is_input(a->direction);
        p->n_in += is_input(a->direction);
        p->n_out += is_output(a->direction);
    }
    for(gint i=0; i<p->n_args; ++i) {
        SqgiCallArg *a = &p->args[i];
        if(a->tag == GI_TYPE_TAG_ARRAY) {
            gint length = g_type_info_get_array_length(a->type);
            if(length >= 0 && length < p->n_args) {
                p->visible[length] = FALSE;
                if(is_output(a->direction)) p->skip_length[length] = 1;
            }
        }
        if(a->tag == GI_TYPE_TAG_INTERFACE) {
            a->iface = g_type_info_get_interface(a->type);
            if(g_base_info_get_type(a->iface) == GI_INFO_TYPE_CALLBACK) {
                gint closure = g_arg_info_get_closure(a->info);
                gint destroy = g_arg_info_get_destroy(a->info);
                /* Only use the fixed GIO callback when SQGI owns the
                 * trailing user_data and there is no destroy notifier. */
                a->async_ready = i + 2 == p->n_args && closure == i + 1 &&
                    destroy < 0 && g_arg_info_get_scope(a->info) == GI_SCOPE_TYPE_ASYNC &&
                    a->direction == GI_DIRECTION_IN &&
                    p->args[closure].direction == GI_DIRECTION_IN &&
                    p->args[closure].tag == GI_TYPE_TAG_VOID &&
                    g_type_info_is_pointer(p->args[closure].type) &&
                    g_strcmp0(g_base_info_get_namespace(a->iface), "Gio") == 0 &&
                    g_strcmp0(g_base_info_get_name(a->iface), "AsyncReadyCallback") == 0;
                if(closure >= 0 && closure < p->n_args) p->visible[closure] = FALSE;
                if(destroy >= 0 && destroy < p->n_args) p->visible[destroy] = FALSE;
            }
        }
    }
    gint compact = 2, legacy = 2; // Squirrel slot 1 is the receiver.
    for(gint i=0; i<p->n_args; ++i) {
        p->compact_slots[i] = p->visible[i] ? compact++ : -1;
        p->legacy_slots[i] = is_input(p->args[i].direction) ? legacy++ : -1;
        p->n_visible += p->visible[i];
    }
    if ((p->flags & GI_FUNCTION_IS_METHOD) && p->n_args >= 3 &&
        p->args[p->n_args - 2].async_ready) {
        const SqgiCallArg *cancel = &p->args[p->n_args - 3];
        p->task_method = cancel->direction == GI_DIRECTION_IN && cancel->iface &&
            p->visible[p->n_args - 3] && p->visible[p->n_args - 2] &&
            g_strcmp0(g_base_info_get_namespace(cancel->iface), "Gio") == 0 &&
            g_strcmp0(g_base_info_get_name(cancel->iface), "Cancellable") == 0;
    }
    gint length = g_type_info_get_array_length(p->return_type);
    if(length >= 0 && length < p->n_args) p->skip_length[length] = 1;
    GITypeTag tag = p->return_tag;
    gboolean bytes = FALSE, byte_elements = FALSE;
    if(tag == GI_TYPE_TAG_ARRAY) {
        GITypeInfo *element = g_type_info_get_param_type(p->return_type, 0);
        GITypeTag e = g_type_info_get_tag(element);
        bytes = e == GI_TYPE_TAG_INT8 || e == GI_TYPE_TAG_UINT8;
        byte_elements = bytes && !g_type_info_is_pointer(element);
        g_base_info_unref(element);
    }
    // Preserve the existing byte/string return-length convention.
    if(bytes || tag == GI_TYPE_TAG_UTF8 || tag == GI_TYPE_TAG_FILENAME) {
        gint integers = 0, index = -1;
        for(gint i=0; i<p->n_args; ++i) {
            if(p->skip_length[i] || !is_output(p->args[i].direction)) continue;
            GITypeTag t = p->args[i].tag;
            if(t >= GI_TYPE_TAG_INT8 && t <= GI_TYPE_TAG_UINT64) { ++integers; index = i; }
        }
        if(integers == 1) p->skip_length[index] = 1;
    }
    for(gint i=0; i<p->n_args; ++i)
        p->n_visible_out += is_output(p->args[i].direction) && !p->skip_length[i];
    /* A borrowed byte buffer with one hidden OUT length needs only
     * caller-owned scalar storage. */
    gboolean buffer = byte_elements && p->flags == GI_FUNCTION_IS_METHOD &&
        p->return_transfer == GI_TRANSFER_NOTHING && p->n_args == 1 &&
        length == 0 && p->args[0].direction == GI_DIRECTION_OUT &&
        (p->args[0].tag == GI_TYPE_TAG_UINT32 || p->args[0].tag == GI_TYPE_TAG_UINT64) &&
        !g_arg_info_is_caller_allocates(p->args[0].info) &&
        !g_type_info_is_pointer(p->args[0].type) &&
        g_type_info_get_array_type(p->return_type) == GI_ARRAY_TYPE_C;
    gint inputs = p->n_in + !!(p->flags & GI_FUNCTION_IS_METHOD);
    if (inputs + p->n_out <= SQGI_CALL_INLINE_ARGS &&
        (!p->n_out || buffer || trailing_integer(p))) {
        GIFunctionInvoker invoker = {0};
        if (g_function_info_prep_invoker(info, &invoker, NULL)) {
            guint expected = inputs + p->n_out + !!(p->flags & GI_FUNCTION_THROWS);
            if (invoker.cif.nargs == expected &&
                (!p->n_out || invoker.cif.arg_types[inputs]->type == FFI_TYPE_POINTER) &&
                (!buffer || invoker.cif.rtype->type == FFI_TYPE_POINTER) &&
                invoker.cif.rtype->size <= sizeof(GIFFIReturnValue)) {
                p->byte_getter = buffer;
                p->invoker = g_new(GIFunctionInvoker, 1);
                *p->invoker = invoker;
            } else {
                g_function_invoker_destroy(&invoker);
            }
        }
    }
    /* No ownership transfers, side allocations or length fixups. A single
     * trailing GIO callback can be bound after all fallible conversions. */
    p->direct_inputs = -1;
    if (p->invoker && !(p->flags & GI_FUNCTION_IS_CONSTRUCTOR) &&
        tag != GI_TYPE_TAG_ARRAY) {
        gint n = p->n_args - p->n_out;
        if (n >= 2 && p->args[n-2].async_ready && !(p->flags & GI_FUNCTION_THROWS))
            n -= 2;
        for (gint i = 0; i < n; ++i) {
            const SqgiCallArg *a = &p->args[i];
            if (!p->visible[i] || a->transfer != GI_TRANSFER_NOTHING ||
                a->tag == GI_TYPE_TAG_ARRAY || a->tag == GI_TYPE_TAG_GHASH ||
                (a->iface && g_base_info_get_type(a->iface) == GI_INFO_TYPE_CALLBACK))
                return p;
        }
        p->direct_inputs = n;
    }
    return p;
}

gboolean sqgi_call_plan_invoke(const SqgiCallPlan *plan, GIFunctionInfo *info,
                               GIArgument *in_args, gint n_in, GIArgument *out_args,
                               GIArgument *result, GError **error)
{
    GIFunctionInvoker *invoker = plan->invoker;
    if (!invoker || n_in != plan->n_in + !!(plan->flags & GI_FUNCTION_IS_METHOD))
        return g_function_info_invoke(info, in_args, n_in, out_args, plan->n_out, result, error);

    /* A nested callback can invoke this same closure. Only the CIF and
     * symbol are shared. ffi_call wants the address of each argument,
     * including the GError** value passed to a throwing function. */
    gpointer values[SQGI_CALL_INLINE_ARGS + 1];
    for (gint i = 0; i < n_in; ++i) values[i] = &in_args[i];
    if (plan->n_out) values[n_in++] = &out_args[0].v_pointer;
    if (plan->flags & GI_FUNCTION_THROWS) values[n_in] = &error;
    GIFFIReturnValue raw = {0};
    ffi_call(&invoker->cif, FFI_FN(invoker->native_address), &raw, values);
    if (error && *error) return FALSE;
    gi_type_info_extract_ffi_return_value(plan->return_type, &raw, result);
    return TRUE;
}

void sqgi_call_plan_free(SqgiCallPlan *p)
{
    if(!p) return;
    if (p->invoker) {
        g_function_invoker_destroy(p->invoker);
        g_free(p->invoker);
    }
    for(gint i=0; i<p->n_args; ++i) {
        if(p->args[i].iface) g_base_info_unref(p->args[i].iface);
        g_base_info_unref(p->args[i].type);
        g_base_info_unref(p->args[i].info);
    }
    if(p->return_iface) g_base_info_unref(p->return_iface);
    g_base_info_unref(p->return_type);
    g_free(p->args); g_free(p->visible); g_free(p->compact_slots);
    g_free(p->legacy_slots); g_free(p->skip_length); g_free(p);
}

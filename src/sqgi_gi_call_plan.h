#ifndef SQGI_GI_CALL_PLAN_H
#define SQGI_GI_CALL_PLAN_H
#include <girepository.h>
#include <girffi.h>

enum { SQGI_CALL_INLINE_ARGS = 8 };

/* Immutable signature metadata owned by one GI function closure. Argument
 * values and partially marshalled ownership always remain per invocation. */
typedef struct {
    GIArgInfo *info;
    GITypeInfo *type;
    GIBaseInfo *iface;
    GIDirection direction;
    GITypeTag tag;
    GITransfer transfer;
    gboolean nullable, async_ready;
} SqgiCallArg;

typedef struct {
    gint n_args, n_in, n_out, n_visible, n_visible_out;
    GIFunctionInfoFlags flags;
    gboolean task_method, byte_getter;
    gint direct_inputs; /* -1 for general marshalling, excludes trailing callback/data */
    GIFunctionInvoker *invoker;
    SqgiCallArg *args;
    GITypeInfo *return_type;
    GITypeTag return_tag;
    GIBaseInfo *return_iface;
    GITransfer return_transfer;
    gboolean *visible;
    gint *compact_slots, *legacy_slots, *skip_length;
} SqgiCallPlan;

SqgiCallPlan *sqgi_call_plan_new(GIFunctionInfo *info);
gboolean sqgi_call_plan_invoke(const SqgiCallPlan *plan, GIFunctionInfo *info,
                               GIArgument *in_args, gint n_in, GIArgument *out_args,
                               GIArgument *result, GError **error);
void sqgi_call_plan_free(SqgiCallPlan *plan);
#endif

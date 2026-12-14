#include "sqgi_gi_call_plan.h"
#include "sqgi_vm.h"
#include "sqgi_vm_tables.h"
#include "sqgi_gi_object.h"
#include <gio/gio.h>
#include <stdio.h>
#include <string.h>

#define CHECK(c, msg) do { if(!(c)) { fprintf(stderr,"FAIL: %s\n",msg); ++failures; } } while(0)
static void register_type(HSQUIRRELVM v, GType type, void *tag)
{
    sq_newclass(v, SQFalse);
    sq_settypetag(v, -1, tag);
    sqgi_gi_object_register_class(v, g_type_name(type), -1);
    sq_pop(v, 1);
}

static gboolean wraps_as(HSQUIRRELVM v, void *expected)
{
    SQInteger top = sq_gettop(v);
    SQUserPointer tag = NULL;
    GInputStream *stream = g_memory_input_stream_new();
    GInputStream *alive = stream;
    g_object_add_weak_pointer(G_OBJECT(stream), (gpointer *)&alive);
    sqgi_gi_object_push_instance(v, G_OBJECT(stream));
    SQRESULT rc = sq_gettypetag(v, -1, &tag);
    sq_pop(v, 1);
    gboolean released = alive == NULL;
    if (alive) g_object_remove_weak_pointer(G_OBJECT(alive), (gpointer *)&alive);
    return released && SQ_SUCCEEDED(rc) && tag == expected && sq_gettop(v) == top;
}

static int byte_getter(GIRepository *repo)
{
    int failures = 0;
    GIBaseInfo *type = g_irepository_find_by_name(repo, "GLib", "Bytes");
    GIFunctionInfo *getter = g_struct_info_find_method((GIStructInfo *)type, "get_data");
    SqgiCallPlan *plan = sqgi_call_plan_new(getter);
    CHECK(plan->byte_getter && plan->invoker && plan->n_visible == 0 &&
          plan->n_out == 1 && plan->n_visible_out == 0, "prepare borrowed buffer and size");
    const char data[] = "a\0b\xff";
    GBytes *samples[] = {g_bytes_new_static(data, 4), g_bytes_new(NULL, 0),
                         g_bytes_new_static(data, 0), g_bytes_new_static(data + 1, 2)};
    for (guint i = 0; i < G_N_ELEMENTS(samples); ++i) {
        gsize size;
        gconstpointer ptr = g_bytes_get_data(samples[i], &size);
        GIArgument input = {.v_pointer = samples[i]}, result = {0}, length = {0};
        GIArgument output = {.v_pointer = &length};
        CHECK(sqgi_call_plan_invoke(plan, getter, &input, 1, &output, &result, NULL),
              "invoke byte getter");
        guint64 actual = plan->args[0].tag == GI_TYPE_TAG_UINT64 ? length.v_uint64 : length.v_uint32;
        CHECK(result.v_pointer == ptr && actual == size, "keep pointer and exact length together");
        g_bytes_unref(samples[i]);
    }
    sqgi_call_plan_free(plan);
    g_base_info_unref(getter);
    g_base_info_unref(type);
    return failures;
}

static int integer_output(GIRepository *repo)
{
    int failures = 0;
    for (int uns = 0; uns <= 1; ++uns) {
        const char *name = uns ? "ascii_string_to_unsigned" : "ascii_string_to_signed";
        GIFunctionInfo *fn = (GIFunctionInfo *)g_irepository_find_by_name(repo, "GLib", name);
        CHECK(fn, "find GLib integer conversion");
        if (!fn) continue;
        SqgiCallPlan *p = sqgi_call_plan_new(fn);
        CHECK(p->invoker && !p->byte_getter && p->direct_inputs == 4 && p->n_out == 1 &&
              p->n_visible_out == 1 && (p->flags & GI_FUNCTION_THROWS),
              "prepare trailing integer before GError**");
        GIArgument args[4] = {{0}, {.v_uint32 = 10}, {0}, {0}};
        if (uns) args[3].v_uint64 = G_MAXUINT64;
        else {
            args[2].v_int64 = G_MININT64;
            args[3].v_int64 = G_MAXINT64;
        }
        for (int i = 0; i < 3; ++i) {
            GIArgument value = {0}, out = {.v_pointer = &value}, result = {0};
            GError *error = NULL;
            args[0].v_string = i == 1 ? "1x" :
                (uns ? "18446744073709551615" : "-9223372036854775808");
            gboolean ok = sqgi_call_plan_invoke(p, fn, args, 4, &out, &result, &error);
            if (i == 1) {
                CHECK(!ok && g_error_matches(error, G_NUMBER_PARSER_ERROR,
                      G_NUMBER_PARSER_ERROR_INVALID), "invalid digit preserves GLib error");
            } else {
                CHECK(ok && !error && result.v_boolean &&
                      (uns ? value.v_uint64 == G_MAXUINT64 : value.v_int64 == G_MININT64),
                      "full width integer before and after error");
            }
            g_clear_error(&error);
        }
        sqgi_call_plan_free(p);
        g_base_info_unref(fn);
    }
    return failures;
}

static int class_cache(void)
{
    int failures = 0;
    HSQUIRRELVM a = sqgi_vm_new(), b = sqgi_vm_new();
    int parent, specific, alt, other;
    register_type(a, G_TYPE_INPUT_STREAM, &parent);
    register_type(b, G_TYPE_MEMORY_INPUT_STREAM, &other);
    CHECK(wraps_as(a, &parent), "inherited class on first use");
    CHECK(wraps_as(b, &other), "independent VM class mapping");
    CHECK(sqgi_push_resolved_type(a, G_TYPE_MEMORY_INPUT_STREAM), "remember inherited mapping");
    sq_settop(a, 0);
    register_type(a, G_TYPE_MEMORY_INPUT_STREAM, &specific);
    CHECK(!sqgi_push_resolved_type(a, G_TYPE_MEMORY_INPUT_STREAM), "late import invalidates fallback");
    CHECK(wraps_as(a, &specific), "specific class after late import");
    HSQUIRRELVM thread = sq_newthread(a, 128);
    CHECK(wraps_as(thread, &specific), "coroutine shares the class registry");
    register_type(thread, G_TYPE_MEMORY_INPUT_STREAM, &alt);
    sq_pop(a, 1);
    sq_collectgarbage(a);
    CHECK(wraps_as(a, &alt) && wraps_as(a, &alt), "class replacement survives thread and GC");
    sqgi_vm_free(a);
    CHECK(wraps_as(b, &other), "freeing another VM preserves cached class");
    sqgi_vm_free(b);
    return failures;
}

int main(void)
{
    int failures = 0;
    GIRepository *repo = g_irepository_get_default();
    CHECK(g_irepository_require(repo,"GLib","2.0",0,NULL),"load GLib metadata");
    failures += byte_getter(repo);
    failures += integer_output(repo);
    // Windows GLib omits spawn_sync. uri_split exercises nine parameters
    // and seven visible outputs on both platforms.
    const char *names[] = {"get_monotonic_time","file_get_contents","base64_decode","uri_split","ascii_tolower","base64_encode"};
    const gint visible[] = {0,1,1,2,1,1};
    const gint outputs[] = {0,1,0,7,0,0};
    for(guint i=0; i<G_N_ELEMENTS(names); ++i) {
        GIBaseInfo *info = g_irepository_find_by_name(repo,"GLib",names[i]);
        CHECK(info && g_base_info_get_type(info)==GI_INFO_TYPE_FUNCTION,names[i]);
        if(!info) continue;
        SqgiCallPlan *p = sqgi_call_plan_new((GIFunctionInfo *)info);
        CHECK(p->return_tag == g_type_info_get_tag(p->return_type), "cached return type");
        CHECK((p->return_iface != NULL) == (p->return_tag == GI_TYPE_TAG_INTERFACE), "cached return interface");
        CHECK(p->n_visible==visible[i],"hidden input arguments excluded");
        CHECK(p->n_visible_out==outputs[i],"output lengths hidden and values preserved");
        if(i==0 || i>=4) CHECK(p->invoker, "prepare small input-only signatures");
        if(i==0 || i==4) CHECK(p->direct_inputs==p->n_in, "direct scalar inputs");
        else CHECK(p->direct_inputs<0, "arrays and out parameters take the general path");
        if(i==1 || i==3) CHECK(!p->invoker, "keep out parameters on GI invocation path");
        if(i==2) CHECK(p->n_out==1 && !p->invoker && !p->byte_getter,
                       "owned base64 result still requires general OUT handling");
        if(i==3) CHECK(p->n_args>8,"large signature exceeds inline storage");
        gint compact=2, legacy=2;
        for(gint j=0; j<p->n_args; ++j) {
            SqgiCallArg *arg = &p->args[j];
            CHECK(arg->tag == g_type_info_get_tag(arg->type), "cached argument tag");
            CHECK(arg->nullable == g_arg_info_may_be_null(arg->info), "cached nullability");
            CHECK(arg->transfer == g_arg_info_get_ownership_transfer(arg->info), "cached transfer");
            CHECK((arg->iface != NULL) == (arg->tag == GI_TYPE_TAG_INTERFACE), "cached interface");
            gboolean in=p->args[j].direction!=GI_DIRECTION_OUT;
            CHECK(p->compact_slots[j]==(p->visible[j]?compact++:-1),"compact argument positions");
            CHECK(p->legacy_slots[j]==(in?legacy++:-1),"legacy argument positions");
        }
        sqgi_call_plan_free(p); g_base_info_unref(info);
    }
    CHECK(g_irepository_require(repo,"Gio","2.0",0,NULL),"load GIO metadata");
    GIBaseInfo *stream = g_irepository_find_by_name(repo, "Gio", "InputStream");
    GIFunctionInfo *read = g_object_info_find_method((GIObjectInfo *)stream, "read_bytes_async");
    SqgiCallPlan *plan = sqgi_call_plan_new(read);
    CHECK(plan->n_args == 5 && plan->args[3].async_ready, "recognize GAsyncReadyCallback and data");
    CHECK(plan->direct_inputs == 3, "read_bytes_async binds trailing callback and data directly");
    CHECK(plan->invoker, "prepare async method including receiver");
    CHECK(plan->task_method && plan->n_visible == 4, "two inputs plus cancellable and callback");
    sqgi_call_plan_free(plan);
    g_base_info_unref(read);
    GIFunctionInfo *finish = g_object_info_find_method((GIObjectInfo *)stream, "read_bytes_finish");
    plan = sqgi_call_plan_new(finish);
    CHECK(plan->return_iface && !strcmp(g_base_info_get_name(plan->return_iface), "Bytes"),
          "cached boxed result for read_bytes_finish");
    sqgi_call_plan_free(plan);
    g_base_info_unref(finish);
    g_base_info_unref(stream);
    failures += class_cache();
    GIBaseInfo *task = g_irepository_find_by_name(repo, "Gio", "Task");
    GIFunctionInfo *give = g_object_info_find_method((GIObjectInfo *)task, "return_error");
    plan = sqgi_call_plan_new(give);
    CHECK(plan->invoker && plan->args[0].transfer == GI_TRANSFER_EVERYTHING &&
          plan->direct_inputs < 0, "ownership transfer keeps the general marshaller");
    sqgi_call_plan_free(plan);
    g_base_info_unref(give);
    g_base_info_unref(task);
    // Exercise a cached signature repeatedly, including both argument layouts,
    // marshalling failure, callback reentry and independently owned VM teardown.
    const char *script =
        "local G=import(\"GLib\");\n"
        "local parts=G.uri_split(\"https://example.org:8443/books?id=42\",0);\n"
        "if(parts.len()!=7 || parts[0]!=\"https\" || parts[2]!=\"example.org\" || parts[3]!=8443 || parts[5]!=\"id=42\") throw \"URI outputs\";\n"
        "for(local i=0;i<30;i++) {\n"
        " if(G.ascii_tolower(65)!=97) throw \"scalar call\";\n"
        " if(G.base64_encode(\"hello\")!=\"aGVsbG8=\" || G.base64_encode(\"hello\",5)!=\"aGVsbG8=\") throw \"argument layouts\";\n"
        " local caught=false; try { G.ascii_tolower(\"bad\") } catch(e) { caught=true };\n"
        " if(!caught || G.ascii_tolower(66)!=98) throw \"failed call polluted plan\";\n"
        "}\n"
        "local Gio=import(\"Gio\"); local c=Gio.Cancellable.new();\n"
        "for(local n=0;n<3;n++) {\n"
        " c.cancel(); local caught=false;\n"
        " try { c.set_error_if_cancelled() } catch(e) { caught=e instanceof sqgi.GError && e.code==Gio.IOErrorEnum.cancelled };\n"
        " if(!caught) throw \"missing native error\"; c.reset(); if(c.set_error_if_cancelled()) throw \"stale native error\";\n"
        "}\n"
        "local context=G.MainContext.default(); local calls=0;\n"
        "local recursive=null; recursive=function(n) { context.invoke_full(0,function() { calls++; if(n>0) recursive(n-1); return false }); };\n"
        "if(!context.acquire()) throw \"context acquire\"; recursive(5); context.release();\n"
        "if(calls!=6) throw \"recursive callback arguments\"; recursive=null;\n";
    for(int i=0; i<3; ++i) {
        HSQUIRRELVM v=sqgi_vm_new();
        CHECK(v,"create VM");
        if(!v) continue;
        CHECK(SQ_SUCCEEDED(sqgi_vm_dobuffer(v,script,strlen(script),"GI call plans")),"repeat calls and callback reentry");
#ifndef _WIN32
        const char *large="local G=import(\"GLib\"); for(local i=0;i<3;i++) { local r=G.spawn_sync(null,[\"/bin/true\"],null,0,null); if(r.len()!=3 || r[2]!=0) throw \"large signature output\"; }";
        CHECK(SQ_SUCCEEDED(sqgi_vm_dobuffer(v,large,strlen(large),"GI large signature")),"large signature heap storage");
#endif
        sqgi_vm_free(v);
    }
    return failures ? 1 : 0;
}

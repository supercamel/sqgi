/* A pollable read can spin a nested main loop before returning its bytes. */
#include "sqgi_vm.h"
#include "sqgi_async.h"
#include <gio/gio.h>
#include <string.h>

typedef struct {
    GInputStream parent;
    GInputStream *nested;
    guint calls;
} TestInput;
typedef GInputStreamClass TestInputClass;

static GSource *watch(GPollableInputStream *stream, GCancellable *cancel)
{
    GSource *ready = g_idle_source_new();
    GSource *source = g_pollable_source_new_full(stream, ready, cancel);
    g_source_unref(ready);
    return source;
}

static gssize read_bytes(GPollableInputStream *stream, void *buffer, gsize size, GError **error)
{
    TestInput *input = (TestInput *)stream;
    input->calls++;
    if (input->nested) {
        g_assert_cmpuint(size, ==, 65536);
        memcpy(buffer, "a\0b", 3);
        while (g_input_stream_has_pending(input->nested))
            g_assert_true(g_main_context_iteration(NULL, FALSE));
    } else {
        g_assert_cmpuint(size, ==, 3);
        if (input->calls == 1) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK, "retry");
            return -1;
        }
        memcpy(buffer, "xyz", 3);
    }
    return 3;
}

static void pollable_init(GPollableInputStreamInterface *iface)
{
    iface->create_source = watch;
    iface->read_nonblocking = read_bytes;
}

G_DEFINE_TYPE_WITH_CODE(TestInput, test_input, G_TYPE_INPUT_STREAM,
                        G_IMPLEMENT_INTERFACE(G_TYPE_POLLABLE_INPUT_STREAM, pollable_init))
static void test_input_init(TestInput *self) { (void)self; }
static void test_input_class_init(TestInputClass *klass) { (void)klass; }

static void check_result(HSQUIRRELVM v, const char *want)
{
    const SQChar *bytes;
    sq_pushstring(v, "__result", -1);
    g_assert_cmpint(sq_rawget(v, -2), ==, SQ_OK);
    g_assert_cmpint(sq_getstring(v, -1, &bytes), ==, SQ_OK);
    g_assert_cmpint(sq_getsize(v, -1), ==, 3);
    g_assert_cmpmem(bytes, 3, want, 3);
    sq_pop(v, 2);
}

int main(void)
{
    HSQUIRRELVM v = sqgi_vm_new();
    const char init[] = "local Gio = import(\"Gio\");";
    g_assert_cmpint(sqgi_vm_dobuffer(v, init, sizeof(init) - 1, "read-test"), ==, SQ_OK);
    TestInput *outer = g_object_new(test_input_get_type(), NULL);
    TestInput *inner = g_object_new(test_input_get_type(), NULL);
    outer->nested = G_INPUT_STREAM(inner);
    g_assert_cmpint(sqgi_async_read_string(v, G_INPUT_STREAM(outer), 65536, G_PRIORITY_HIGH), ==, 1);
    g_assert_cmpint(sqgi_async_read_string(v, G_INPUT_STREAM(inner), 3, G_PRIORITY_DEFAULT), ==, 1);
    while (g_input_stream_has_pending(G_INPUT_STREAM(outer)))
        g_assert_true(g_main_context_iteration(NULL, FALSE));
    g_assert_cmpuint(outer->calls, ==, 1);
    g_assert_cmpuint(inner->calls, ==, 2);
    check_result(v, "xyz");
    check_result(v, "a\0b");
    g_object_unref(outer);
    g_object_unref(inner);
    sqgi_vm_free(v);
    return 0;
}

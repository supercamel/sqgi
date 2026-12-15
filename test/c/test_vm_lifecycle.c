#include "sqgi_vm.h"
#include "sqgi_signal.h"
#include <glib.h>
#include <gio/gio.h>
#include <string.h>

static void run(HSQUIRRELVM v, const char *source)
{
    g_assert_cmpint(sqgi_vm_dobuffer(v, source, (SQInteger)strlen(source),
                                   "vm-lifecycle-test"), ==, SQ_OK);
}

int main(int argc, char **argv)
{
    g_assert_cmpint(argc, ==, 2);
    HSQUIRRELVM v = sqgi_vm_new();
    g_assert_nonnull(v);
    if (strcmp(argv[1], "pending") == 0) {
        /* Cancel the middle, tail and head of a pending list. Leave jobs
         * on both sides of an unlinked node for shutdown to destroy. */
        run(v, "local ids = [];"
               "for (local i = 0; i < 7; ++i)"
               "  ids.append(sqgi.timeout_add(60000, function() { return true }));"
               "foreach (i in [3, 0, 6, 4]) sqgi.source_remove(ids[i]);");
        run(v, "sqgi.sleep(0); sqgi.timeout_add(0, function() { return false });"
               "local t = sqgi.Task(); t.then(function(x) {}); t.resolve(1);"
               "async function f() { await 0; } f();"
               "async function g() { await sqgi.sleep(0); } g();"
               "local Gio = import(\"Gio\");"
               "local stream = Gio.MemoryInputStream.new();"
               "stream.read_bytes_async(8, 0, null, function(src, res) { throw \"completion after close\"; });"
               "Gio.MemoryInputStream.new().read_bytes_async(8, 0); collectgarbage();"
               "local read = Gio.MemoryInputStream.new().read_string_async(32);"
               "read.__cancellable.connect(\"cancelled\", function() { throw \"shutdown callback\"; });"
               "read.then(function(_) { throw \"completion after close\"; });"
               "Gio.MemoryInputStream.new().read_string_async(32).cancel();"
               "local GLib = import(\"GLib\");"
               "GLib.idle_add(0, function() { throw \"callback after close\"; });");
        /* Keep the connection alive outside the VM. Its socket has no
         * data, so only shutdown can remove the outstanding read watch. */
        run(v, "local Gio = import(\"Gio\");"
               "local listener = Gio.SocketListener.new();"
               "local ip = Gio.InetAddress.new_from_string(\"127.0.0.1\");"
               "local addr = listener.add_address(Gio.InetSocketAddress.new(ip, 0),"
               "    Gio.SocketType.stream, Gio.SocketProtocol.tcp, null);"
               "local client = Gio.SocketClient.new(); client.set_enable_proxy(false);"
               "client.set_timeout(3);"
               "::sender <- client.connect_to_host(\"127.0.0.1\", addr.get_port(), null);"
               "::peer <- listener.accept(null)[0]; listener.close();"
               "peer.get_input_stream().read_string_async(8192);"
               "::watch <- sqgi.socket_add_watch(peer.get_socket(), import(\"GLib\").IOCondition.in,"
               "    function(socket, flags) { throw \"socket callback after close\"; });");
        sq_pushroottable(v);
        sq_pushstring(v, "watch", -1);
        g_assert_cmpint(sq_get(v, -2), ==, SQ_OK);
        SQInteger watch;
        g_assert_cmpint(sq_getinteger(v, -1, &watch), ==, SQ_OK);
        sq_pop(v, 2);
        GMainContext *context = g_main_context_default();
        g_assert_nonnull(g_main_context_find_source_by_id(context, (guint)watch));
        sq_pushroottable(v);
        sq_pushstring(v, "peer", -1);
        g_assert_cmpint(sq_get(v, -2), ==, SQ_OK);
        SQUserPointer ptr = NULL;
        g_assert_cmpint(sq_getinstanceup(v, -1, &ptr, NULL, SQFalse), ==, SQ_OK);
        GIOStream *peer = g_object_ref(G_IO_STREAM(ptr));
        sq_pop(v, 2);
        GInputStream *input = g_io_stream_get_input_stream(peer);
        g_assert_true(g_input_stream_has_pending(input));
        sqgi_vm_free(v);
        while (g_main_context_iteration(NULL, FALSE)) {}
        g_assert_null(g_main_context_find_source_by_id(context, (guint)watch));
        g_assert_false(g_input_stream_has_pending(input));
        g_object_unref(peer);
    } else if (strcmp(argv[1], "subclass") == 0) {
        run(v, "local Gio = import(\"Gio\");"
               "async function install() {"
               "  sqgi.register_class({name = \"SqgiLifetimeApplication\","
               "    parent = Gio.Application, overrides = {"
               "      handle_local_options = function(self, options) { return 19; }"
               "    }});"
               "} install(); collectgarbage(); collectgarbage();");
        GType type = g_type_from_name("SqgiLifetimeApplication");
        g_assert_cmpuint(type, !=, G_TYPE_INVALID);
        GApplication *app = g_object_new(type, NULL);
        GVariantDict options;
        g_variant_dict_init(&options, NULL);
        GApplicationClass *klass = G_APPLICATION_GET_CLASS(app);
        g_assert_cmpint(klass->handle_local_options(app, &options), ==, 19);
        sqgi_vm_free(v);
        /* The permanent GType and native instances outlive the VM. The
         * override must fall back to its native parent after shutdown. */
        GApplicationClass *parent = g_type_class_peek_parent(klass);
        gint expected = parent->handle_local_options(app, &options);
        g_assert_cmpint(klass->handle_local_options(app, &options), ==, expected);
        g_variant_dict_clear(&options);
        g_object_unref(app);
    } else {
        GCancellable *survivor = g_cancellable_new();
        const char *callback = "return function() { throw \"old VM callback\"; }";
        g_assert_cmpint(sq_compilebuffer(v, callback, (SQInteger)strlen(callback),
                                       "old-callback", SQTrue), ==, SQ_OK);
        sq_pushroottable(v);
        g_assert_cmpint(sq_call(v, 1, SQTrue, SQTrue), ==, SQ_OK);
        sqgi_signal_connect(v, G_OBJECT(survivor), "cancelled", -1);
        sq_pop(v, 2);
        run(v, "local t = sqgi.Task(); t.resolve(42);");
        sqgi_vm_free(v);
        for (int i = 0; i < 3; i++) {
            v = sqgi_vm_new();
            g_cancellable_cancel(survivor);
            run(v, "local t = sqgi.Task(); t.resolve(42);"
                   "if (t.__result != 42) throw \"wrong task result\";"
                   "local Gio = import(\"Gio\"); local c = Gio.Cancellable.new();"
                   "local fired = 0; c.connect(\"cancelled\", function() { fired++ });"
                   "c.cancel(); if (fired != 1) throw \"new VM signal dropped\";");
            sqgi_vm_free(v);
        }
        g_object_unref(survivor);
    }
    return 0;
}

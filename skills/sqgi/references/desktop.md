# GTK 4 and Gio

A complete desktop entry file follows.

```squirrel
local Gtk = import("Gtk", "4.0"), Gio = import("Gio")
local app = Gtk.Application.new("org.example.Counter", Gio.ApplicationFlags.non_unique)
local win = null
app.connect("activate", function() {
    if (win != null) { win.present(); return }
    win = Gtk.ApplicationWindow.new(app)
    win.set_default_size(320, 180)
    local button = Gtk.Button.new_with_label("Count 0")
    local count = 0
    button.connect("clicked", function() {
        count += 1
        button.set_label("Count " + count)
    })
    win.set_child(button)
    win.present()
})
app.run(0, null)
```

GTK drives the GLib context. Attach a Squeeze listener once with `server.listen(0)` and stop it on shutdown. Keep long operations asynchronous. Ignore stale results if the user has switched selections or closed the window. Prevent duplicate writes while a task is pending.

Use `GLib.build_filenamev([GLib.get_user_data_dir(), "app-name"])` for a per-user data directory. Create it before opening a database. Reserve the package directory for read-only resources.

For automated checks on Linux, run a bounded smoke mode under `xvfb-run -a` and test the data model separately. Include an explicit exit condition. Check a second activation and close while work is pending.

[GTK recipes](https://sqgi.readthedocs.io/en/latest/recipes/gtk4/) · [Async I/O](https://sqgi.readthedocs.io/en/latest/recipes/gio/)

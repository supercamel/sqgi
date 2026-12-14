local Gtk = import("Gtk", "4.0")
local app = Gtk.Application.new("org.example.window", 0)

app.connect("activate", function() {
    local window = Gtk.ApplicationWindow.new(app)
    window.title = "Window"
    window.set_default_size(360, 180)
    local button = Gtk.Button.new_with_label("Close")
    button.connect("clicked", function() { window.close() })
    window.set_child(button)
    window.present()
})

app.run(0, null)

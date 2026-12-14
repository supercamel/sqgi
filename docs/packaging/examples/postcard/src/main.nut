local GLib = import("GLib")
local Gtk = import("Gtk", "4.0")

local root = import("system").paths.app_share
if (!root) root = GLib.get_current_dir()

local function asset(folder, name) {
    return GLib.build_filenamev([root, folder, name])
}

local labels = sqgi.json.parse(GLib.file_get_contents(asset("i18n", "labels.json")))
local text = labels.en
foreach (lang in GLib.get_language_names()) {
    if (lang in labels) {
        text = labels[lang]
        break
    }
}

local app = Gtk.Application.new("org.example.postcard", 0)
app.connect("activate", function() {
    local window = Gtk.ApplicationWindow.new(app)
    window.add_css_class("postcard-window")
    window.title = text.greeting
    window.set_default_size(360, 320)

    local css = Gtk.CssProvider.new()
    css.load_from_path(asset("styles", "postcard.css"))
    Gtk.StyleContext.add_provider_for_display(window.get_display(), css,
        Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)

    local card = Gtk.Box.new(Gtk.Orientation.vertical, 12)
    card.add_css_class("postcard")
    local picture = Gtk.Picture.new_for_filename(asset("images", "sunrise.svg"))
    picture.set_vexpand(true)
    card.append(picture)
    card.append(Gtk.Label.new(text.greeting))
    window.set_child(card)
    window.present()
})

app.run(0, null)

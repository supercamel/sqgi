// C-EDIT: author manifests; C-PKG-06: inspect exclusively through sqgipkg / sqgipkg3.
local Gtk = import("Gtk", "4.0")
local Gdk = import("Gdk", "4.0")
local Gio = import("Gio")
local GLib = import("GLib")
local W = import("widgets.nut")
local D = import("document.nut")
local C = import("catalog.nut")
local F = import("fields.nut")
local B = import("backend.nut")
local J = import("jobs.nut")
local Artifacts = import("artifacts.nut")
local G = import("guidance.nut")
local O = import("outputs.nut")
local N = import("native_application.nut")
local L = import("native_library.nut")
local Common = import("common.nut")

local SECTION_META = {
    ["Application"]          = { label = "Application",            icon = "applications-system-symbolic",              subtitle = "App identity, entry point, and declared capabilities" },
    ["Files"]                = { label = "Files & Assets",         icon = "folder-documents-symbolic",                 subtitle = "Extra resources, script directories, and file rules" },
    ["Targets"]              = { label = "Targets",                icon = "computer-symbolic",                         subtitle = "Linux AppImage, Windows installer, and Android APK/AAB" },
    ["Runtime/native code"]  = { label = "Runtime & Native",       icon = "system-run-symbolic",                       subtitle = "SQGI runtime choice, native libraries, and Ooblerg packages" },
    ["Appearance/installer"] = { label = "Appearance & Languages", icon = "preferences-desktop-appearance-symbolic",   subtitle = "GTK theme, translations, and installer metadata" },
    ["Review"]               = { label = "Review & Build",         icon = "emblem-ok-symbolic",                        subtitle = "Validate manifest, inspect plan, and build packages" },
    ["Manifest"]             = { label = "Manifest JSON",          icon = "text-x-generic-symbolic",                   subtitle = "Direct JSON editor with live syntax checking and undo" }
}

class Application {
    app = null
    window = null
    document = null
    base_dir = null
    fields = null
    inspection = null
    build_job = null
    build_dialog = null
    capabilities = null
    widgets = null
    section = "Application"
    content = null
    status = null
    header_title = null
    header_subtitle = null
    schema_badge = null
    dirty_badge = null
    sidebar_box = null
    nav_buttons = null
    search = null
    advanced = null
    json_view = null
    rendering = false
    last_result = null
    results = null
    welcome = false
    closing = false
    constructor(application, filename = null) {
        app = application; widgets = {}; nav_buttons = {}; inspection = B.Inspection(); build_job = J.Build()
        document = filename == null ? D.Document() : D.open_document(filename)
        welcome = filename == null
        base_dir = filename == null ? GLib.get_current_dir() : GLib.path_get_dirname(document.path)
        W.load_css()
        this.build_window()
        this.attach_document()
        local self = this
        inspection.run("describe", "", base_dir).then(function(result) {
            self.capabilities = result
            self.render_content()
            self.update_status("Ready. Create a manifest or open an existing project.")
        }).catch(function(e) { self.update_status("Error: " + e) })
    }
    function is_v3() {
        return document != null && document.valid && document.get(["schema_version"]) == 3
    }
    function build_window() {
        local self = this
        window = Gtk.ApplicationWindow.new(app)
        window.set_title("SQGI Manifest Studio")
        window.add_css_class("manifest-studio")
        window.set_default_size(1120, 780)

        // Modern HeaderBar
        local header = Gtk.HeaderBar.new()
        header.add_css_class("studio-header")
        local left_bar = W.box(false, 4)
        foreach (action in [
            ["New", "document-new-symbolic", "New project manifest", function() { self.guard(function() { self.new_project() }) }],
            ["Open…", "document-open-symbolic", "Open an existing sqgipkg.json", function() { self.guard(function() { self.open_dialog() }) }],
            ["Undo", "edit-undo-symbolic", "Undo last change", function() { self.document.undo(); self.refresh() }],
            ["Redo", "edit-redo-symbolic", "Redo change", function() { self.document.redo(); self.refresh() }]
        ]) {
            local name = action[0], tip = action[2], callback = action[3]
            local btn = W.button(name, function() { self.safe(callback) })
            btn.set_tooltip_text(tip)
            widgets[name] <- btn
            left_bar.append(btn)
        }
        header.pack_start(left_bar)
        widgets.toolbar <- left_bar

        local title_box = W.box(true, 0)
        title_box.set_valign(Gtk.Align.center)
        local title_row = W.box(false, 8)
        title_row.set_halign(Gtk.Align.center)
        header_title = Gtk.Label.new("SQGI Manifest Studio")
        header_title.add_css_class("studio-title")
        schema_badge = W.badge("v2", "muted")
        dirty_badge = W.badge("Saved", "ok")
        title_row.append(header_title)
        title_row.append(schema_badge)
        title_row.append(dirty_badge)
        header_subtitle = Gtk.Label.new("")
        header_subtitle.add_css_class("studio-subtitle")
        header_subtitle.set_halign(Gtk.Align.center)
        title_box.append(title_row)
        title_box.append(header_subtitle)
        header.set_title_widget(title_box)

        local right_bar = W.box(false, 4)
        local quick_check = W.button("Check", function() { self.safe(function() { self.navigate("Review"); self.inspect("check") }) })
        quick_check.set_tooltip_text("Validate manifest and check project prerequisites")
        widgets["header.check"] <- quick_check
        right_bar.append(quick_check)
        foreach (action in [
            ["Save", "Save manifest (Ctrl+S)", true, function() { self.save() }],
            ["Save As…", "Save manifest to a new location", false, function() { self.save(true) }]
        ]) {
            local name = action[0], tip = action[1], primary = action[2], callback = action[3]
            local btn = W.button(name, function() { self.safe(callback) })
            btn.set_tooltip_text(tip)
            if (primary) btn.add_css_class("suggested-action")
            widgets[name] <- btn
            right_bar.append(btn)
        }
        header.pack_end(right_bar)
        widgets.right_bar <- right_bar
        window.set_titlebar(header)

        local root = W.box(true, 0)
        window.set_child(root)

        // Split layout: styled sidebar + scrollable content column
        local layout = Gtk.Paned.new(Gtk.Orientation.horizontal)
        layout.set_vexpand(true)

        sidebar_box = W.box(true, 6)
        sidebar_box.add_css_class("studio-sidebar")
        local searchbar = W.box(false, 4)
        search = W.entry()
        search.set_placeholder_text("Search settings…")
        searchbar.append(search)
        sidebar_box.append(searchbar)
        widgets.searchbar <- searchbar
        search.connect("changed", function() { self.render_content() })

        local nav_list = W.box(true, 3)
        foreach (name in C.sections) {
            local section_name = name
            local meta = section_name in SECTION_META ? SECTION_META[section_name] : { label = section_name, icon = "preferences-system-symbolic" }
            local btn = W.nav_button(meta.icon, meta.label, section_name == section, function() { self.navigate(section_name) })
            nav_buttons[section_name] <- btn
            nav_list.append(btn)
        }
        sidebar_box.append(nav_list)
        widgets.navigation <- sidebar_box
        layout.set_start_child(sidebar_box)
        layout.set_resize_start_child(false)
        layout.set_shrink_start_child(false)

        content = W.box(true, 14)
        content.add_css_class("studio-content")
        layout.set_end_child(W.scroll(content))
        root.append(layout)

        // Compact bottom status bar
        local statusbar = W.box(false, 8)
        statusbar.add_css_class("studio-statusbar")
        status = W.label("")
        status.set_selectable(true)
        status.set_hexpand(true)
        statusbar.append(status)
        root.append(statusbar)

        window.connect("close-request", function() {
            if (self.closing) return false
            self.guard(function() {
                self.closing = true
                GLib.idle_add(GLib.PRIORITY_DEFAULT_IDLE, function() { self.window.close(); return false })
            })
            return true
        })
        window.present()
    }
    function update_nav_highlight() {
        foreach (name, btn in nav_buttons) {
            if (name == section) btn.add_css_class("active")
            else btn.remove_css_class("active")
        }
    }
    function safe(action) { try { action() } catch (e) { this.update_status("Error: " + e) } }
    function attach_document() {
        local self = this
        fields = F.FieldEditor(document, window, base_dir, function() { self.refresh() })
        last_result = null; results = { check = null, explain = null }; this.refresh()
    }
    function update_status(message = null) {
        local name = document.path == null ? "Unsaved manifest" : document.path
        local app_name = (document.valid && typeof(document.get(["name"])) == "string" && document.get(["name"]) != "") ? document.get(["name"]) : "SQGI Manifest Studio"
        header_title.set_text(welcome ? "SQGI Manifest Studio" : app_name)
        header_subtitle.set_text(welcome ? "Package SQGI & GTK 4 apps for Linux, Windows, and Android" : name)
        local v3 = this.is_v3()
        schema_badge.set_visible(!welcome)
        schema_badge.set_text(v3 ? "v3" : "v2")
        schema_badge.remove_css_class("badge-accent"); schema_badge.remove_css_class("badge-muted")
        schema_badge.add_css_class(v3 ? "badge-accent" : "badge-muted")

        dirty_badge.set_visible(!welcome)
        foreach (cls in ["badge-ok", "badge-warn", "badge-error"]) dirty_badge.remove_css_class(cls)
        if (!document.valid) { dirty_badge.set_text("JSON Error"); dirty_badge.add_css_class("badge-error") }
        else if (document.dirty) { dirty_badge.set_text("Modified"); dirty_badge.add_css_class("badge-warn") }
        else { dirty_badge.set_text("Saved"); dirty_badge.add_css_class("badge-ok") }

        status.set_text((document.dirty ? "Modified • " : "Saved • ") + name + "  —  " +
            (!document.valid ? "JSON error: " + document.error : message == null ? "Base: " + base_dir : message))
        if (welcome) status.set_text(message == null ? "Choose a project to begin." : message)
        widgets.Save.set_sensitive(document.valid)
        widgets["Save As…"].set_sensitive(document.valid)
        widgets.Undo.set_sensitive(document.history.len() > 0)
        widgets.Redo.set_sensitive(document.future.len() > 0)
        widgets["header.check"].set_visible(!welcome)
        widgets["header.check"].set_sensitive(document.valid && !inspection.busy)
    }
    function refresh() { this.render_content(); this.update_status() }
    function navigate(name) { welcome = false; section = name; search.set_text(""); this.update_nav_highlight(); this.render_content() }
    function migrate_to_v3() {
        if (!B.has_cli3) { this.update_status("sqgipkg3 is not available in this installation."); return }
        if (!document.valid || inspection.busy) return
        local self = this, snapshot = document.text, directory = base_dir
        this.update_status("Migrating manifest to Schema v3 with sqgipkg3…")
        inspection.run("migrate", snapshot, directory, false, null, document.path).then(function(res) {
            self.document.edit_json(res.text)
            self.results = { check = null, explain = null }
            self.refresh()
            self.update_status("Migrated to Schema v3. Review changes and click Save to write sqgipkg.json.")
        }).catch(function(e) {
            self.update_status("Migration failed: " + e)
        })
    }
    function fix_setting(path) {
        if (path.len() >= 2 && path[0] == "native" && typeof(path[1]) == "integer") {
            local value = document.get([]), recipes = document.get(["native"]), index = path[1]
            local common_field = path.len() == 2 ||
                (path.len() == 3 && ["name", "dir", "repo", "ref", "build_system", "windows_package", "gi"].find(path[2]) != null) ||
                (path.len() == 4 && path[2] == "gi" && ["namespace", "version", "library"].find(path[3]) != null)
            if (common_field && typeof(recipes) == "array" && index >= 0 && index < recipes.len() &&
                    L.read(recipes[index]) != null && !L.application_recipe(value, recipes[index])) {
                this.navigate("Runtime/native code")
                Common.Common(this).library_dialog(index)
                return
            }
        }
        fields.edit(path)
    }
    function guard(action) {
        if (build_job.busy) {
            this.update_status("A build is running. Cancel it in the build window before continuing.")
            if (build_dialog != null) build_dialog.present()
            return
        }
        local self = this
        if (inspection.busy) {
            W.question(window, "Inspection in progress", "Cancel local inspection before continuing?", ["Stay", "Cancel inspection"], function(choice) {
                if (choice == 1) { self.inspection.cancel(); self.update_status("Cancelling inspection; retry after it finishes.") }
            }); return
        }
        if (!document.dirty || (document.path == null && document.history.len() == 0 && document.text == "{}")) { action(); return }
        W.question(window, "Unsaved manifest", "Save your changes before continuing?", ["Cancel", "Discard", "Save"], function(choice) {
            if (choice == 1) action()
            else if (choice == 2) self.save(false, action)
        })
    }
    function open_dialog() {
        local self = this
        W.choose(window, Gtk.FileChooserAction.open, base_dir, function(path) { self.safe(function() { self.open_path(path) }) })
    }
    function open_path(path) {
        local opened = D.open_document(path)
        document = opened; base_dir = GLib.path_get_dirname(document.path); section = "Application"; welcome = false
        this.update_nav_highlight()
        this.attach_document()
    }
    function save(as_copy = false, after = null) {
        local self = this
        if (!document.valid) { this.update_status("Fix JSON syntax before saving."); return }
        if (!as_copy && document.path != null) {
            this.safe(function() { self.document.save(); self.refresh(); if (after != null) after() }); return
        }
        local suggested = document.path == null ? GLib.build_filenamev([base_dir, "sqgipkg.json"]) : document.path
        W.choose(window, Gtk.FileChooserAction.save, suggested, function(path) {
            local write = function(policy) { self.safe(function() {
                self.document.save(path, policy); self.base_dir = GLib.path_get_dirname(path); self.attach_document()
                if (after != null) after()
            }) }
            if (GLib.path_get_dirname(path) != self.base_dir) {
                local preview = null, explanation = ""
                try { preview = self.document.relocation_preview(path); explanation = "Proposed path changes:\n" + D.pretty(preview.changes) }
                catch (e) { explanation = e.tostring() }
                local choices = ["Cancel", "Save literal copy"]
                if (preview != null) choices.push("Rebase paths and save")
                W.question(self.window, "Save in another directory", "Relative paths will start at:\n" + GLib.path_get_dirname(path) +
                    "\nA literal copy keeps all authored values and may change their meaning.\n\n" + explanation, choices, function(choice) {
                    if (choice == 1) write("literal")
                    if (choice == 2) { self.document.edit_json(preview.text); write("literal") }
                })
            } else write(null)
        })
    }
    function render_welcome() {
        local self = this
        local wrap = W.box(true, 16)
        wrap.add_css_class("welcome-hero")
        wrap.set_halign(Gtk.Align.center)
        wrap.set_valign(Gtk.Align.center)
        wrap.set_vexpand(true)

        local card = W.box(true, 16)
        card.add_css_class("welcome-card")
        card.set_size_request(560, -1)

        local icon_path = GLib.build_filenamev([GLib.path_get_dirname(GLib.path_get_dirname(GLib.canonicalize_filename(__FILE__, null))), "assets", "org.sqgi.ManifestStudio.svg"])
        if (GLib.file_test(icon_path, GLib.FileTest.exists)) {
            local icon = Gtk.Image.new_from_file(icon_path)
            icon.set_pixel_size(64)
            icon.set_halign(Gtk.Align.start)
            card.append(icon)
        }

        local title = W.label("Make your project ready to package")
        title.add_css_class("welcome-title")
        card.append(title)

        local sub = W.label("Configure Squirrel or native GTK 4 apps for Linux AppImage, Windows installer, and Android APK/AAB in one sqgipkg.json manifest.")
        sub.add_css_class("welcome-subtitle")
        card.append(sub)

        local badges = W.box(false, 6)
        badges.append(W.badge("Linux AppImage", "muted"))
        badges.append(W.badge("Windows NSIS / Dir", "muted"))
        badges.append(W.badge("Android APK / AAB", "muted"))
        if (B.has_cli3) badges.append(W.badge("sqgipkg3 v3 ready", "accent"))
        card.append(badges)

        local actions = W.box(false, 10)
        actions.set_margin_top(8)
        local start = W.button("Set up a project", function() { self.safe(function() { self.new_project() }) })
        start.add_css_class("suggested-action")
        start.set_sensitive(capabilities != null)
        widgets["welcome.new"] <- start
        actions.append(start)
        actions.append(W.button("Open a manifest…", function() { self.safe(function() { self.open_dialog() }) }))
        card.append(actions)

        wrap.append(card)
        content.append(wrap)
    }
    function render_manifest_json() {
        local self = this
        local meta = SECTION_META["Manifest"]
        content.append(W.section_header(meta.label, meta.subtitle))

        local bar = W.box(false, 8)
        bar.append(W.badge(document.valid ? "Valid JSON" : "Syntax error", document.valid ? "ok" : "error"))
        if (this.is_v3()) bar.append(W.badge("Schema v3 (sqgipkg3)", "accent"))
        else bar.append(W.badge("Schema v2 (sqgipkg)", "muted"))
        local spacer = W.box(false, 0); spacer.set_hexpand(true); bar.append(spacer)
        local fmt = W.button("Format JSON", function() { self.safe(function() {
            if (!self.document.valid) throw "Fix JSON syntax before formatting."
            self.document.edit_json(D.pretty(self.document.get([])))
            self.refresh()
        }) })
        fmt.set_sensitive(document.valid)
        bar.append(fmt)
        if (!this.is_v3() && B.has_cli3) {
            local mig = W.button("Migrate to v3", function() { self.safe(function() { self.migrate_to_v3() }) })
            mig.set_sensitive(document.valid && !inspection.busy)
            bar.append(mig)
        }
        content.append(bar)

        json_view = W.textview(document.text, true)
        json_view.set_vexpand(true)
        local view = json_view
        local frame = W.scroll(view)
        frame.add_css_class("code-frame")
        frame.set_min_content_height(420)
        content.append(frame)

        local edit_depth = 0
        local apply_draft = function() {
            if (!self.rendering) { self.document.edit_json(W.contents(view)); self.update_status() }
        }
        view.get_buffer().connect("begin-user-action", function() { edit_depth++ })
        view.get_buffer().connect("end-user-action", function() { edit_depth--; if (edit_depth == 0) apply_draft() })
        view.get_buffer().connect("changed", function() { if (edit_depth == 0) apply_draft() })

        local diff_exp = Gtk.Expander.new("Changes since last save")
        local changes = ""
        try { changes = D.pretty(document.changes()) } catch (_) { changes = "The original file contains invalid JSON; save a corrected document to establish a baseline." }
        local diff_lbl = W.label(changes); diff_lbl.add_css_class("command-box")
        diff_exp.set_child(diff_lbl)
        content.append(diff_exp)
    }
    function render_content() {
        if (rendering) return
        rendering = true
        W.clear(content); json_view = null
        local self = this, query = search.get_text().tolower()
        foreach (key in ["toolbar", "searchbar", "navigation", "right_bar"]) {
            if (key in widgets) widgets[key].set_visible(!welcome)
        }
        this.update_nav_highlight()
        if (welcome && query == "") {
            this.render_welcome()
        } else if (section == "Manifest" && query == "") {
            this.render_manifest_json()
        } else if (section == "Review" && query == "") {
            this.render_review()
        } else {
            local meta = section in SECTION_META ? SECTION_META[section] : { label = section, subtitle = "" }
            content.append(W.section_header(query == "" ? meta.label : "Matching settings", query == "" ? meta.subtitle : "Filtering all manifest fields matching '" + query + "'"))
            if (!document.valid) {
                local warn = W.box(false, 8); warn.add_css_class("diag-row"); warn.add_css_class("diag-error")
                warn.append(W.label("Invalid JSON in Manifest tab — fix or undo before editing settings."))
                content.append(warn)
            }
            if (query == "" && document.valid) Common.Common(this).render(section)
            local rows = W.box(true, 4), count = 0, configured = 0
            local properties = C.schema["$defs"].manifest.properties
            local ordered = []
            foreach (key, _ in properties) ordered.push(key)
            ordered.sort()
            foreach (key in ordered) {
                local field = key, field_spec = properties[key], fmeta = C.info("manifest", field)
                local matches = query != "" && (field.tolower().find(query) != null || fmeta.label.tolower().find(query) != null || fmeta.help.tolower().find(query) != null)
                if (query != "" && !matches) matches = sqgi.json.stringify(C.resolve(field_spec)).tolower().find(query) != null
                if (query != "" && !matches) foreach (id, nested in C.metadata.fields) {
                    if ((id.tolower().find(query) != null || nested.label.tolower().find(query) != null || nested.help.tolower().find(query) != null) &&
                        C.contains_definition(field_spec, id.slice(0, id.find(".")))) matches = true
                }
                if (query != "" ? !matches : fmeta.section != section) continue
                count++; if (document.has([field])) configured++
                local preview = document.has([field]) ? sqgi.json.stringify(document.get([field])) : "Default"
                if (GLib.utf8_strlen(preview, -1) > 90) preview = GLib.utf8_substring(preview, 0, 90) + "…"
                local row = W.box(false, 10); row.add_css_class("setting-row")
                local text_col = W.box(true, 2); text_col.set_hexpand(true)
                local title = W.heading(fmeta.label + "  (" + field + ")")
                title.set_tooltip_text(fmeta.help)
                local val = W.dim_label(preview)
                text_col.append(title); text_col.append(val)
                row.append(text_col)
                local edit = W.button(document.has([field]) ? "Edit…" : "Set…", function() { self.safe(function() { self.fields.edit([field], field_spec) }) })
                edit.set_valign(Gtk.Align.center); edit.set_sensitive(document.valid); widgets["field." + field] <- edit; row.append(edit)
                local reset = W.button("Reset", function() { self.safe(function() { self.document.unset([field]); self.refresh() }) })
                reset.set_valign(Gtk.Align.center); reset.set_sensitive(document.valid && document.has([field])); row.append(reset)
                rows.append(row)
            }
            if (query != "") {
                local card = W.card(null, null)
                card.append(rows)
                if (!count) card.append(W.dim_label("No matching settings. Try a keyword such as installer, files, or runtime."))
                content.append(card)
            } else {
                local details = Gtk.Expander.new("Advanced configuration (" + configured + " configured, " + count + " available)")
                local body = W.card(null, "All schema overrides for this section. Reset removes an override.")
                body.append(rows)
                details.set_child(body); content.append(details); widgets["advanced"] <- details
            }
        }
        rendering = false
    }
    function render_review() {
        local self = this, v3 = this.is_v3()
        local native_app = document.get(["entry", "type"]) == "native"
        local meta = SECTION_META["Review"]
        content.append(W.section_header(meta.label, meta.subtitle))

        // Action card
        local action_card = W.card("Actions", "Check validates local inputs; Resolve plan previews every output target.")
        local buttons = W.box(false, 8)
        foreach (action in ["check", "explain"]) {
            local command = action
            local button = W.button(action == "check" ? "Check project" : "Resolve plan", function() { self.inspect(command) })
            if (action == "check") button.add_css_class("suggested-action")
            button.set_sensitive(document.valid && !inspection.busy); widgets[action] <- button; buttons.append(button)
        }
        local cancel = W.button("Cancel", function() { self.inspection.cancel() })
        cancel.set_sensitive(inspection.busy); cancel.set_visible(inspection.busy)
        widgets["inspection.cancel"] <- cancel; buttons.append(cancel)
        local runtime = W.button(native_app ? "Native build…" : "Runtime…", function() { self.navigate("Runtime/native code") })
        runtime.set_sensitive(document.valid); widgets["review.runtime"] <- runtime; buttons.append(runtime)
        if (!v3 && B.has_cli3) {
            local mig = W.button("Migrate to v3", function() { self.safe(function() { self.migrate_to_v3() }) })
            mig.set_sensitive(document.valid && !inspection.busy)
            buttons.append(mig)
        }
        action_card.append(buttons)

        // Build & CLI command card
        local ready = document.valid && document.path != null && !document.dirty
        local build_card = W.card("Build & CLI", ready ? "Manifest saved and ready to package." : "Save this draft before building or copying the CLI command.")
        local build_row = W.box(false, 8)
        local build = W.button("Build selected packages…", function() { self.safe(function() { self.start_build() }) })
        build.add_css_class("suggested-action")
        build.set_sensitive(ready && !inspection.busy && !build_job.busy && build_job.available())
        widgets["review.build"] <- build; build_row.append(build)
        if (!ready) {
            local save = W.button("Save manifest", function() { self.save() }); save.set_sensitive(document.valid); build_row.append(save)
        }
        local copy = W.button("Copy command", function() { self.safe(function() {
            local revision = self.document.build_revision()
            local command = B.printable(B.command("build", revision.path, self.is_v3()))
            local provider = Gdk.ContentProvider.new_for_bytes("text/plain;charset=utf-8", GLib.Bytes.new(command))
            if (!self.window.get_clipboard().set_content(provider)) throw "The clipboard could not accept the packaging command"
            self.update_status("Copied the command for the saved manifest.")
        }) }); copy.set_sensitive(ready); widgets["review.copy"] <- copy; build_row.append(copy)
        if (build_job.revision != null) {
            build_row.append(W.button("Show last build log…", function() { self.show_build(self.build_job.revision, false) }))
        }
        build_card.append(build_row)
        if (ready) {
            local cmd_lbl = W.label(B.printable(B.command("build", document.path, v3)))
            cmd_lbl.set_selectable(true); cmd_lbl.add_css_class("command-box")
            build_card.append(cmd_lbl)
        }
        if (build_job.revision != null) {
            build_card.append(W.dim_label("Last build: " + build_job.state + " (" + build_job.revision.path + ")"))
        }
        if (!build_job.available()) build_card.append(W.dim_label("Build supervision is unavailable here. Run the copied command in a terminal."))
        content.append(action_card)
        content.append(build_card)

        // Diagnostics & Status
        local diag_card = W.card("Validation & Plan")
        local plan_record = null
        foreach (action in ["check", "explain"]) {
            local record = results[action], state = G.state(action, record, document, base_dir)
            local state_row = W.box(false, 8)
            local pill_variant = state.find("Passed") != null || state.find("Ready") != null ? "ok" :
                state.find("Not ") != null ? "muted" : state.find("failed") != null || state.find("issue") != null ? "error" : "warn"
            state_row.append(W.badge(action == "check" ? "CHECK" : "PLAN", pill_variant))
            local label = W.label((action == "check" ? "Validation: " : "Plan: ") + state)
            label.set_hexpand(true)
            widgets["review." + action + ".state"] <- label
            state_row.append(label)
            diag_card.append(state_row)
            if (record == null || record.pending || record.error != null) continue
            local current = G.current(record, document, base_dir)
            local info = W.box(true, 4), info_count = 0
            if ("diagnostics" in record.result) foreach (diagnostic in record.result.diagnostics) {
                local item = diagnostic
                local sev = item.severity.tolower()
                local row = W.box(false, 10)
                row.add_css_class("diag-row")
                row.add_css_class(sev == "error" ? "diag-error" : sev == "warning" ? "diag-warning" : "diag-info")
                local message = W.label(item.severity.toupper() + ": " + item.message)
                message.set_hexpand(true); row.append(message)
                if ("path" in item && item.path.len()) {
                    local edit = W.button("Fix setting…", function() { self.safe(function() { self.fix_setting(item.path) }) })
                    edit.set_valign(Gtk.Align.center); edit.set_sensitive(document.valid && current); row.append(edit)
                }
                if (sev == "info") { info.append(row); info_count++ } else diag_card.append(row)
            }
            if (info_count) { local details = Gtk.Expander.new("Checks performed (" + info_count + ")"); details.set_child(info); diag_card.append(details) }
            if (current && "configurations" in record.result && record.result.configurations.len()) plan_record = record
        }
        content.append(diag_card)

        // Resolved Output Cards
        local suggested_features = {}, output_index = 0
        if (plan_record != null) foreach (plan in plan_record.result.configurations) {
            local out_card = W.card(null, null)
            local top = W.box(false, 8)
            top.append(W.badge(plan.architecture, "accent"))
            local summary = W.label(G.target_label(plan.target) + " · " + plan.architecture + "\nPackages go in: " + plan.output)
            summary.set_hexpand(true)
            top.append(summary)
            out_card.append(top)
            widgets["review.output." + output_index] <- summary

            local output_details = W.box(true, 6)
            local android = "android" in plan
            local entry = android && plan.entry_type == "native" ? plan.entry.library + " → " + plan.entry.symbol : plan.entry
            output_details.append(W.label(plan.name + "\nStarts: " + entry))
            output_details.append(W.dim_label(android ? "Android SDK: " + plan.android.sdk + " · API " + plan.android.min_sdk + " · " + plan.android.variant :
                native_app ? "Native executable — no SQGI runtime needed." :
                (plan.runtime.recipe ? "Runtime: SQGI source build (" + plan.runtime.revision + ")" :
                ("package" in plan.runtime && plan.runtime.package != null ? "Runtime: prebuilt SQGI from Ooblerg." :
                "Runtime: local/installed SQGI."))))
            if ("ooblerg_packages" in plan && plan.ooblerg_packages.len())
                output_details.append(W.dim_label("Linux deps: Ubuntu " + plan.linux_suite + " + Ooblerg: " + G.list_text(plan.ooblerg_packages)))
            foreach (project in plan.native) if ("package" in project && project.package != "")
                output_details.append(W.dim_label(project.name + ": Ooblerg " + project.package))
            output_details.append(W.dim_label("Features: " + G.list_text(plan.features) + "  •  Assets: " + G.list_text(plan.resources) + "  •  Scripts: " + G.list_text(plan.script_dirs)))
            if ("import_evidence" in plan.discovery) foreach (item in plan.discovery.import_evidence) {
                output_details.append(W.dim_label("Import: " + item.namespace + " in " + item.file))
                local names = { Gtk = "gtk4", Gst = "gstreamer", GdkPixbuf = "gdk-pixbuf", Soup = "soup3" }
                if (!(item.namespace in names)) continue
                local feature = names[item.namespace], declared = document.get(["features"])
                if ((declared == null || typeof(declared) == "array" && declared.find(feature) == null) && !(feature in suggested_features)) {
                    suggested_features[feature] <- true
                    output_details.append(W.button("Also declare " + feature + " explicitly", function() { self.safe(function() {
                        local values = self.document.get(["features"]); if (values == null) values = []
                        if (typeof(values) != "array") throw "Correct features in the advanced editor first"
                        if (values.find(feature) == null) values.push(feature)
                        self.document.set(["features"], values); self.refresh()
                    }) }))
                }
            }
            local evidence = Gtk.Expander.new("Complete resolved JSON")
            local details = W.box(true, 6)
            details.append(W.dim_label(plan.generated_outputs))
            local plan_lbl = W.label(D.pretty(plan)); plan_lbl.add_css_class("command-box")
            details.append(plan_lbl)
            evidence.set_child(details); output_details.append(evidence)
            local expanded = Gtk.Expander.new("Launch, files and dependency details")
            expanded.set_child(output_details); out_card.append(expanded)
            widgets["review.output.details." + output_index] <- expanded
            content.append(out_card)
            output_index++
        } else {
            content.append(W.dim_label("Run Check project or Resolve plan to preview output architectures, runtime, and detected imports."))
        }

        local reference = Gtk.Expander.new("Technical details and CLI reference"), listing = W.card(null, null)
        if (capabilities != null) listing.append(W.dim_label("Editor runtime: SQGI " + capabilities.runtime.sqgi_version +
            ", JIT " + (capabilities.runtime.jit ? "enabled" : "disabled") + ", kernels " + capabilities.runtime.kernel_backend))
        local keys = []; foreach (key, _ in C.metadata.cli) keys.push(key); keys.sort()
        foreach (key in keys) listing.append(W.dim_label("--" + key + " (" + C.metadata.cli[key].classification + "): " + C.metadata.cli[key].description))
        reference.set_child(listing); content.append(reference)
    }
    function start_build() {
        if (inspection.busy || build_job.busy) throw "Wait for the current operation to finish"
        this.show_build(document.build_revision(), true)
    }
    function show_build(revision, launch) {
        local self = this
        if (build_dialog != null) { build_dialog.present(); return }
        local dialog = Gtk.Window.new()
        build_dialog = dialog
        dialog.set_title("Build Packages")
        dialog.set_transient_for(window); dialog.set_modal(true)
        dialog.set_default_size(880, 620)
        local body = W.padded(W.box(true, 10))
        local header_card = W.card(null, null)
        local label = W.heading("Starting build…")
        local details = W.dim_label("Manifest: " + revision.path)
        header_card.append(label); header_card.append(details)

        local view = W.textview(""), location = W.dim_label("")
        local output_list = W.box(true, 6), action_error = W.label("")
        action_error.add_css_class("diag-row"); action_error.add_css_class("diag-error")
        local error_details = Gtk.Expander.new("Technical details"), raw_error = W.dim_label("")
        error_details.set_child(raw_error); error_details.set_visible(false); action_error.set_visible(false)
        local show_error = function(message, error) {
            action_error.set_text(message); action_error.set_visible(true)
            raw_error.set_text(error.tostring()); error_details.set_expanded(false); error_details.set_visible(true)
        }
        local follow = Gtk.CheckButton.new_with_label("Follow new output")
        follow.set_active(true)
        local log_scroll = W.scroll(view)
        log_scroll.add_css_class("code-frame")
        local adjustment = log_scroll.get_vadjustment()
        local follow_end = function() {
            if (follow.get_active()) adjustment.set_value(adjustment.get_upper() - adjustment.get_page_size())
        }
        adjustment.connect("changed", follow_end)
        local cancel = W.button("Cancel build", function() { self.safe(function() { self.build_job.cancel() }) })
        cancel.add_css_class("destructive-action")
        local close = W.button("Close", function() { if (!self.build_job.busy) dialog.close() })
        local actions = W.box(false, 8)
        actions.append(follow)
        local sp = W.box(false, 0); sp.set_hexpand(true); actions.append(sp)
        actions.append(cancel); actions.append(close)

        body.append(header_card); body.append(output_list); body.append(action_error); body.append(error_details)
        body.append(log_scroll); body.append(location); body.append(actions)
        dialog.set_child(body)
        widgets["build.state"] <- label; widgets["build.log"] <- view
        widgets["build.action.error"] <- action_error; widgets["build.action.details"] <- error_details
        widgets["build.follow"] <- follow; widgets["build.scroll"] <- log_scroll
        widgets["build.cancel"] <- cancel; widgets["build.close"] <- close
        local close_after = false
        dialog.connect("close-request", function() {
            if (!self.build_job.busy) { self.build_dialog = null; self.render_content(); return false }
            W.question(dialog, "Build in progress", "Stop the build and all its child processes before closing?", ["Stay", "Cancel build and close"], function(choice) {
                if (choice == 1) { close_after = true; self.safe(function() { self.build_job.cancel() }) }
            })
            return true
        })
        local update = function() {
            label.set_text(self.build_job.state)
            local text = self.build_job.tail
            if (follow.get_active()) {
                local buffer = view.get_buffer()
                buffer.set_text(GLib.utf8_make_valid(text, text.len()), -1)
                follow_end()
            }
            location.set_text(self.build_job.log_path == null ? "" : "Complete log: " + self.build_job.log_path)
            cancel.set_sensitive(self.build_job.busy && !self.build_job.cancelled)
            close.set_sensitive(!self.build_job.busy)
            W.clear(output_list)
            if (!self.build_job.busy) {
                if (self.build_job.result_error != null) {
                    local err = W.label(self.build_job.result_error)
                    err.add_css_class("diag-row"); err.add_css_class("diag-error")
                    output_list.append(err)
                }
                if (self.build_job.outputs != null) foreach (index, item in self.build_job.outputs) {
                    local output = item, row = W.box(false, 10)
                    row.add_css_class("studio-card")
                    local name = W.label(item.label + "\n" + item.path)
                    name.set_hexpand(true); name.set_selectable(true); row.append(name)
                    local reveal = W.button("Open folder", function() {
                        action_error.set_visible(false); error_details.set_visible(false)
                        local checked = null
                        try { checked = Artifacts.inspect_output(output) }
                        catch (error) {
                            show_error("This output is no longer available as built. It may have been moved, deleted or changed. Build again to recreate it.", error)
                            return
                        }
                        try {
                            if (!Gio.AppInfo.launch_default_for_uri(Gio.File.new_for_path(checked.folder).get_uri(), null))
                                throw "No application accepted the folder"
                        } catch (error) { show_error("Could not open the folder. Copy the path above and open it in your file manager.", error) }
                    })
                    reveal.set_valign(Gtk.Align.center)
                    row.append(reveal)
                    self.widgets["build.output." + index] <- name; self.widgets["build.reveal." + index] <- reveal
                    output_list.append(row)
                }
            }
            if (close_after && !self.build_job.busy) dialog.close()
        }
        follow.connect("toggled", function() { if (follow.get_active()) update() })
        dialog.present()
        if (launch) build_job.run(revision, base_dir, update).then(function(_) { self.update_status(self.build_job.state) })
            .catch(function(error) { self.update_status("Build failed: " + error) })
        else update()
    }
    function inspect(action) {
        if (!document.valid || inspection.busy) return
        local self = this, snapshot = document.text, directory = base_dir
        local record = { action = action, text = snapshot, base_dir = directory, pending = true, error = null, result = null }
        results[action] = record
        inspection.run(action, snapshot, directory).then(function(result) {
            record.pending = false; record.result = result; self.last_result = record
            self.render_content(); self.update_status(G.state(action, record, self.document, self.base_dir))
        }).catch(function(e) {
            record.pending = false; record.error = e.tostring()
            self.render_content(); self.update_status("Inspection did not finish: " + e)
        })
        this.render_content(); this.update_status("Inspecting locally. No application or build hooks are executed.")
    }
    function new_project() {
        if (capabilities == null) { this.update_status("Wait for capabilities, or fix the reported startup error."); return }
        local self = this, step = 0, candidate = null
        local dialog = Gtk.Dialog.new(); dialog.set_title("Set up your application"); dialog.set_transient_for(window); dialog.set_modal(true); dialog.set_default_size(720, 640)
        dialog.add_button("Cancel", Gtk.ResponseType.cancel)
        local body = W.padded(W.box(true, 12)), controls = W.box(false, 8), error = W.label("")
        controls.set_margin_start(12); controls.set_margin_end(12); controls.set_margin_bottom(12)
        error.set_margin_start(12); error.set_margin_end(12)
        dialog.get_content_area().append(W.scroll(body)); dialog.get_content_area().append(error); dialog.get_content_area().append(controls)
        local directory = W.entry(base_dir), names = [], labels = []
        foreach (item in G.templates) { names.push(item.key); labels.push(item.label) }
        local template = W.dropdown(labels), template_help = W.dim_label(G.templates[0].help)
        template.connect("notify::selected", function(_, ...) { template_help.set_text(G.templates[template.get_selected()].help) })
        local name_control = Common.text_control(dialog, "Application name", "Display name for your application.", "My application")
        local entry_control = Common.text_control(dialog, "Main script", "Squirrel entry script relative to the project folder.", "main.nut", "file", function() { return directory.get_text() })
        local executable_control = Common.text_control(dialog, "Built executable", "Path inside the build folder (e.g. src/my-app).", "my-app")
        local build_system = W.dropdown(["Meson", "CMake"])
        local native_app = function() { return names[template.get_selected()] == "native-application" }
        local output_control = Common.text_control(dialog, "Save packages in", "Destination directory for built packages.", "dist", "folder", function() { return directory.get_text() })
        local name = name_control.input, entry = entry_control.input, output = output_control.input
        local target_control = Common.target_control(capabilities, O.defaults(capabilities))
        local redraw = null
        local next = W.button("Next", function() {
            try {
                if (step == 0) {
                    if (!GLib.path_is_absolute(directory.get_text()) || Gio.File.new_for_path(directory.get_text()).query_file_type(Gio.FileQueryInfoFlags.none, null) != Gio.FileType.directory)
                        throw "Choose an existing absolute project directory"
                    candidate = D.Document(D.pretty(self.capabilities.templates[names[template.get_selected()]]))
                    local android_template = names[template.get_selected()] == "android-gtk4"
                    if (android_template) {
                        entry.set_text("src/main.nut")
                        foreach (key in ["x86_64", "aarch64", "windows"]) target_control.checks[key].set_active(false)
                        foreach (key in ["android_arm64", "android_x86_64"]) target_control.checks[key].set_active(true)
                    }
                }
                if (step == 1) {
                    if (name.get_text() == "") throw "Enter an application name"
                    candidate.set(["name"], name.get_text())
                    if (native_app()) candidate.set([], N.write(candidate.get([]), executable_control.input.get_text(), ".", build_system.get_selected() == 0 ? "meson" : "cmake"))
                    else {
                        if (entry.get_text() == "") throw "Enter a main script"
                        if (candidate.has(["entry", "source_root"])) candidate.set(["entry", "script"], entry.get_text())
                        else candidate.set(["entry"], entry.get_text())
                    }
                }
                if (step == 2) {
                    if (output.get_text() == "") throw "Choose an output folder or enter its path"
                    candidate.set([], O.write(candidate.get([]), target_control.selection(), self.capabilities))
                    candidate.set(["output"], output.get_text())
                    if (target_control.selection().windows) {
                        candidate.set(["windows", "package_source"], "ooblerg")
                        if (!native_app()) candidate.set(["windows", "runtime"], "package")
                    }
                }
                if (step == 3) {
                    candidate.save(GLib.build_filenamev([directory.get_text(), "sqgipkg.json"]))
                    self.document = candidate; self.base_dir = directory.get_text(); self.section = "Review"; self.welcome = false
                    self.search.set_text(""); self.attach_document(); dialog.destroy(); return
                }
                step++; error.set_text(""); redraw()
            } catch (e) { error.set_text("Error: " + e) }
        })
        local back = W.button("Back", function() { if (step > 0) { step--; redraw() } })
        next.add_css_class("suggested-action")
        local sp = W.box(false, 0); sp.set_hexpand(true)
        controls.append(back); controls.append(sp); controls.append(next)
        widgets["wizard.error"] <- error; widgets["wizard.next"] <- next; widgets["wizard.back"] <- back
        widgets["wizard.directory"] <- directory; widgets["wizard.name"] <- name; widgets["wizard.entry"] <- entry
        widgets["wizard.template"] <- template
        widgets["wizard.executable"] <- executable_control.input; widgets["wizard.build_system"] <- build_system
        foreach (key, check in target_control.checks) widgets["wizard.output." + key] <- check
        widgets["wizard.output.format"] <- target_control.format
        redraw = function() {
            W.clear(body); back.set_sensitive(step > 0); next.set_label(step == 3 ? "Save manifest" : "Next")
            local hdr = W.box(false, 8); hdr.add_css_class("wizard-step-bar")
            hdr.append(W.badge("Step " + (step + 1) + " / 4", "accent"))
            hdr.append(W.heading(["Choose your project", "Describe your app", "Choose your outputs", "Review your choices"][step]))
            body.append(hdr)
            if (step == 0) {
                local c = W.card("Project folder", "Directory containing your source and new sqgipkg.json")
                local drow = W.box(false, 8); drow.append(directory)
                drow.append(W.button("Browse…", function() { W.choose(dialog, Gtk.FileChooserAction.select_folder, directory.get_text(), function(path) { directory.set_text(path) }) }))
                c.append(drow); body.append(c)
                local tc = W.card("Application template", "Pick a starting point; you can customize everything later.")
                tc.append(template); tc.append(template_help); body.append(tc)
            } else if (step == 1) {
                local c = W.card("Application details")
                c.append(name_control.body)
                if (native_app()) {
                    c.append(executable_control.body)
                    local label = W.heading("Build system"); label.set_mnemonic_widget(build_system)
                    c.append(label); c.append(build_system)
                    c.append(W.dim_label("Requires meson.build or CMakeLists.txt in the project folder."))
                } else c.append(entry_control.body)
                body.append(c)
            } else if (step == 2) {
                local c = W.card(null, null)
                c.append(target_control.body)
                body.append(c)
                local oc = W.card(null, null)
                oc.append(output_control.body)
                body.append(oc)
            } else {
                local sc = W.card("Summary")
                local summary = W.label(name.get_text() + "\nStarts: " + (native_app() ? executable_control.input.get_text() + " (built native executable)" : entry.get_text()) + "\nProject: " + directory.get_text() +
                    "\nApplication type: " + G.templates[template.get_selected()].label + "\nOutputs:\n" + O.summary(target_control.selection()) +
                    "\nPackages go in: " + output.get_text())
                sc.append(summary); self.widgets["wizard.summary"] <- summary
                sc.append(W.dim_label("Save to " + GLib.build_filenamev([directory.get_text(), "sqgipkg.json"])))
                body.append(sc)
                local details = Gtk.Expander.new("Preview Manifest JSON")
                local pv = W.label(candidate.text); pv.add_css_class("command-box")
                details.set_child(pv); body.append(details)
            }
        }
        dialog.connect("response", function(_) { dialog.destroy() })
        redraw(); dialog.present()
    }
}
return { Application = Application }

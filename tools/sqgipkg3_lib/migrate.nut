// Converts a v1 or v2 sqgipkg.json manifest into a clean v3 manifest.
local Schema = import("schema.nut")
local M = {}

local function strip_app_prefix(dest) {
    local d = dest.replace("\\", "/").strip("/")
    foreach (prefix in ["usr/share/sqgi/app/", "share/sqgi/app/"]) {
        if (d.starts_with(prefix)) return d.slice(prefix.len())
    }
    if (d == "usr/share/sqgi/app" || d == "share/sqgi/app") return ""
    return d
}

M.convert <- function(old) {
    if (typeof(old) != "table") throw "manifest must be a JSON object"
    if (old.get("schema_version", 1) == 3) {
        Schema.validate(old)
        return { manifest = old, warnings = [] }
    }

    local warnings = []
    local out = {
        schema_version = 3,
        name = old.get("name", "My App"),
        id = old.get("app_id", "org.example.myapp"),
        version = "0.1.0",
    }

    local icon = old.get("icon", old.get("desktop_icon", null))
    if (icon != null && icon != "") out.icon <- icon

    // Entry
    if ("entry" in old) {
        if (typeof(old.entry) == "string") {
            out.entry <- old.entry
        } else if (typeof(old.entry) == "table") {
            if (old.entry.get("type", "sqgi") == "native") {
                local ne = {
                    type = "native",
                    project = old.entry.get("project", "app"),
                    executable = old.entry.get("executable", "app"),
                }
                if ("android" in old.entry && typeof(old.entry.android) == "table") {
                    local ae = {
                        library = old.entry.android.get("library", ""),
                        symbol = old.entry.android.get("symbol", ""),
                    }
                    if ("shutdown" in old.entry.android) ae.shutdown <- old.entry.android.shutdown
                    ne.android <- ae
                }
                out.entry <- ne
            } else {
                out.entry <- old.entry.get("path", old.entry.get("script", old.get("script", "main.nut")))
                if ("source_root" in old.entry) out.source_root <- old.entry.source_root
            }
        }
    } else {
        out.entry <- old.get("script", "main.nut")
    }

    // Features
    if ("features" in old && typeof(old.features) == "array" && old.features.len() > 0)
        out.features <- old.features.slice()

    // GTK theming
    local gtk = {}
    if ("gtk_theme" in old) gtk.theme <- old.gtk_theme
    if ("gtk_icon_theme" in old) gtk.icon_theme <- old.gtk_icon_theme
    if ("gtk_font_name" in old) gtk.font <- old.gtk_font_name
    if ("gtk_prefer_dark" in old) gtk.dark <- old.gtk_prefer_dark
    if ("gdk_backend" in old) gtk.backend <- old.gdk_backend
    if (gtk.len() > 0) out.gtk <- gtk

    // Assets from files / resources
    local assets = []
    foreach (f in (typeof(old.get("files", null)) == "array" ? old.files : [])) {
        if (typeof(f) == "string") {
            assets.push(f)
        } else if (typeof(f) == "table") {
            local from = f.get("from", f.get("dir", f.get("path", f.get("src", ""))))
            if (from == "") continue
            local a = { from = from }
            local to = f.get("to", f.get("dest", null))
            if (to != null) {
                local stripped = strip_app_prefix(to)
                if (stripped != "" && stripped != from) a.to <- stripped
            }
            local inc = f.get("include", f.get("includes", f.get("glob", f.get("globs", null))))
            if (inc != null) a.include <- typeof(inc) == "array" ? inc.slice() : [inc]
            local exc = f.get("exclude", f.get("excludes", null))
            if (exc != null) a.exclude <- typeof(exc) == "array" ? exc.slice() : [exc]
            if (f.get("optional", false)) a.optional <- true
            assets.push(a.len() == 1 ? from : a)
        }
    }
    foreach (r in (typeof(old.get("resources", null)) == "array" ? old.resources : [])) {
        if (typeof(r) == "string" && r != "") assets.push(r)
    }
    if (assets.len() > 0) out.assets <- assets

    // Runtime
    if ("runtime" in old && typeof(old.runtime) == "table") {
        local rt = {}
        if ("source" in old.runtime) rt.source <- old.runtime.source
        if ("sqgi" in old.runtime) rt.sqgi <- old.runtime.sqgi
        if ("jit" in old.runtime) rt.jit <- old.runtime.jit
        if (rt.len() > 0) out.runtime <- rt
    } else if ("sqgi_source" in old) {
        if (typeof(old.sqgi_source) == "string") out.runtime <- { source = old.sqgi_source }
        else if (typeof(old.sqgi_source) == "table") {
            local rt = {}
            local dir = old.sqgi_source.get("dir", old.sqgi_source.get("path", null))
            local ref = old.sqgi_source.get("ref", old.sqgi_source.get("tag", old.sqgi_source.get("commit", null)))
            if (dir != null) rt.source <- dir
            if (ref != null) rt.sqgi <- ref
            if (rt.len() > 0) out.runtime <- rt
        }
    }

    // Native projects
    local raw_native = []
    foreach (k in ["native", "native_projects"]) {
        if (k in old) {
            if (typeof(old[k]) == "array") raw_native.extend(old[k])
            else if (typeof(old[k]) == "table") raw_native.push(old[k])
        }
    }
    if (raw_native.len() > 0) {
        local nat = []
        foreach (p in raw_native) {
            local np = { name = p.get("name", "native") }
            if ("dir" in p) np.dir <- p.dir
            local repo = p.get("repo", p.get("git", null))
            if (repo != null) np.repo <- repo
            local ref = p.get("ref", p.get("tag", p.get("commit", null)))
            if (ref != null) np.ref <- ref
            if ("build_system" in p) np.build_system <- p.build_system
            if ("options" in p) np.options <- clone p.options
            if ("targets" in p) np.targets <- p.targets.slice()
            if ("depends_on" in p) np.depends_on <- p.depends_on.slice()
            if ("stage" in p) np.stage <- p.stage
            if ("gi" in p) np.gi <- clone p.gi
            local pkgs = {}
            if ("linux_package" in p) pkgs.linux <- p.linux_package
            if ("windows_package" in p) pkgs.windows <- p.windows_package
            if ("android_package" in p) pkgs.android <- p.android_package
            if (pkgs.len() > 0) np.packages <- pkgs
            nat.push(np)
        }
        out.native <- nat
    }

    // Merge platforms.android.native overrides & Android-only native entries
    local plat_and_pre = old.get("platforms", {}).get("android", {})
    if ("native" in plat_and_pre && typeof(plat_and_pre.native) == "array") {
        if (!("native" in out)) out.native <- []
        foreach (ap in plat_and_pre.native) {
            local aname = ap.get("name", "")
            local existing = null
            foreach (np in out.native) {
                if (np.name == aname) { existing = np; break }
            }
            if (existing != null) {
                if ("android_package" in ap) {
                    if (!("packages" in existing)) existing.packages <- {}
                    existing.packages.android <- ap.android_package
                }
                if ("gi" in ap && !("gi" in existing)) existing.gi <- clone ap.gi
            } else {
                local np = { name = aname != "" ? aname : "android-native", platforms = ["android"] }
                if ("dir" in ap) np.dir <- ap.dir
                if ("build_system" in ap) np.build_system <- ap.build_system
                if ("gi" in ap) np.gi <- clone ap.gi
                if ("android_package" in ap) np.packages <- { android = ap.android_package }
                out.native.push(np)
            }
        }
    }

    // Targets
    local targets = {}
    local platforms = old.get("platforms", {})
    local old_linux = old.get("linux", {})
    local plat_linux = platforms.get("linux", {})
    if (old_linux.len() > 0 || plat_linux.len() > 0 || "desktop_categories" in old || "desktop_comment" in old || "desktop_terminal" in old) {
        local lt = {}
        local arches = []
        if ("architectures" in plat_linux) arches.extend(plat_linux.architectures)
        else if ("arches" in old_linux) {
            foreach (a in old_linux.arches) arches.push(typeof(a) == "string" ? a : a.get("arch", "x86_64"))
        }
        if (arches.len() > 0) lt.arches <- arches
        if ("baseline" in plat_linux) lt.baseline <- plat_linux.baseline
        else {
            local suite = old_linux.get("suite", old_linux.get("deb_suite", old_linux.get("deb", {}).get("suite", null)))
            if (suite == "jammy") lt.baseline <- "ubuntu-22.04"
            else if (suite == "noble") lt.baseline <- "ubuntu-24.04"
        }
        if ("ooblerg_packages" in old_linux && old_linux.ooblerg_packages.len() > 0)
            lt.packages <- old_linux.ooblerg_packages.slice()
        local deb_pkgs = old_linux.get("packages", old_linux.get("deb_packages", old_linux.get("deb", {}).get("packages", [])))
        if (typeof(deb_pkgs) == "array" && deb_pkgs.len() > 0) lt.deb_packages <- deb_pkgs.slice()
        local desktop = {}
        if ("desktop_comment" in old) desktop.comment <- old.desktop_comment
        if ("desktop_terminal" in old) desktop.terminal <- old.desktop_terminal
        if ("desktop_categories" in old) {
            local cats = typeof(old.desktop_categories) == "array"
                ? old.desktop_categories
                : old.desktop_categories.split(";").filter(@(i, c) c.len() > 0)
            if (cats.len() > 0) desktop.categories <- cats
        }
        if (desktop.len() > 0) lt.desktop <- desktop
        if (lt.len() > 0) targets.linux <- lt
    }

    local old_win = old.get("windows", {})
    local plat_win = platforms.get("windows", {})
    if (old_win.len() > 0 || plat_win.len() > 0) {
        local wt = {}
        if ("format" in plat_win) wt.format <- plat_win.format == "directory" ? "dir" : plat_win.format
        if ("console" in old_win) wt.console <- old_win.console
        if ("packages" in old_win && old_win.packages.len() > 0) wt.packages <- old_win.packages.slice()
        if ("fonts" in old_win && old_win.fonts.len() > 0) {
            wt.fonts <- []
            foreach (f in old_win.fonts) {
                if (typeof(f) == "table")
                    wt.fonts.push({ from = f.get("path", ""), name = f.get("registry_name", f.get("name", "")) })
            }
        }
        if ("nsis_options" in old_win && typeof(old_win.nsis_options) == "table") {
            local no = old_win.nsis_options
            if ("version" in no) out.version = no.version
            local ins = {}
            if ("installer_name" in no) ins.name <- no.installer_name
            if ("install_dir" in no) ins.install_dir <- no.install_dir
            if ("license" in no) ins.license <- no.license
            if ("icon" in no) ins.icon <- no.icon
            if ("header_image" in no) ins.header <- no.header_image
            if ("welcome_image" in no) ins.welcome <- no.welcome_image
            else if ("welcome_finish_image" in no) ins.welcome <- no.welcome_finish_image
            if ("desktop_shortcut" in no) ins.desktop_shortcut <- no.desktop_shortcut
            if ("start_menu_shortcut" in no) ins.start_menu_shortcut <- no.start_menu_shortcut
            if ("start_menu_folder" in no) ins.start_menu_folder <- no.start_menu_folder
            if ("autostart" in no) ins.autostart <- no.autostart
            if ("side_by_side" in no) ins.side_by_side <- no.side_by_side
            if (ins.len() > 0) wt.installer <- ins
        }
        if (wt.len() > 0) targets.windows <- wt
    }

    local plat_and = platforms.get("android", {})
    if (plat_and.len() > 0) {
        local at = {}
        if ("architectures" in plat_and) at.arches <- plat_and.architectures.slice()
        if ("format" in plat_and) at.format <- plat_and.format
        if ("min_sdk" in plat_and) at.min_sdk <- plat_and.min_sdk
        if ("version_code" in plat_and) at.version_code <- plat_and.version_code
        if ("version_name" in plat_and) out.version = plat_and.version_name
        if ("sdk" in plat_and) at.sdk <- plat_and.sdk
        if ("namespaces" in plat_and && typeof(plat_and.namespaces) == "array" && plat_and.namespaces.len() > 0)
            at.namespaces <- plat_and.namespaces.slice()
        if ("packages" in plat_and && plat_and.packages.len() > 0) at.packages <- plat_and.packages.slice()
        if ("permissions" in plat_and && plat_and.permissions.len() > 0) at.permissions <- plat_and.permissions.slice()
        if ("compiler" in plat_and) at.compiler <- plat_and.compiler
        if (at.len() > 0) targets.android <- at
    }

    if (targets.len() > 0) out.targets <- targets
    Schema.validate(out)
    return { manifest = out, warnings = warnings }
}

return M

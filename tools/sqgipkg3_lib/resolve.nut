// Lowers a validated v3 manifest + CLI options into sqgipkg_lib's build/deploy engine.
local GLib = import("GLib")
local Main = import("../sqgipkg_lib/main.nut")
local Schema = import("schema.nut")
local Cli = import("cli.nut")
local M = {}

class SqgiPkg3Engine extends Main.SqgiPkg {
    v3_skip_windows_typelibs = false

    function module_source(name) {
        local root = import("system").paths.get("modules", null)
        if (!root) this.fail("installed modules require an SQGI runtime with module support")
        local dir = GLib.build_filenamev([root, name])
        local entry = GLib.build_filenamev([dir, name + ".nut"])
        if (!GLib.file_test(entry, GLib.FileTest.is_regular))
            this.fail("installed module '" + name + "' missing: " + entry)
        return dir
    }

    function resolved_plan(opts) {
        local plan = base.resolved_plan(opts)
        if (opts.modules.len()) plan.modules <- opts.modules.slice()
        return plan
    }

    function stage_app_scripts(opts, appdir, staged) {
        local entry = base.stage_app_scripts(opts, appdir, staged)
        local app = this.app_script_root_rel(opts)
        foreach (name in opts.modules) {
            local dir = this.module_source(name)
            // Dynamic imports can reach any sibling. Compile the complete
            // module with stable names, never the build machine's paths.
            foreach (src in this.list_nut_files(dir)) {
                if (GLib.file_test(src, GLib.FileTest.is_symlink) || !GLib.file_test(src, GLib.FileTest.is_regular))
                    this.fail("module scripts must be regular files: " + src)
                local rel = name + "/" + src.slice(dir.len() + 1).replace("\\", "/")
                local dest = GLib.build_filenamev([app, rel])
                local path = GLib.build_filenamev([appdir, dest])
                if (dest in staged || this.path_exists(path))
                    this.fail("module overlaps application file: " + rel)
                this.mkdir_p(this.dirname(path))
                this.compile_script_to(src, path, rel)
                staged[dest] <- true
                this.report_inc(opts, "scripts_compiled")
            }
        }
        return entry
    }

    function v3_native_needs_gi(opts) {
        foreach (proj in opts.native_projects) {
            if (this.table_get(proj, "gi", null) != null) return true
        }
        return false
    }

    function apply_project_defaults(opts) {
        this.v3_skip_windows_typelibs = (opts.entry_type == "native" && !this.v3_native_needs_gi(opts))
        return base.apply_project_defaults(opts)
    }

    function windows_package_dest(entry, prefix) {
        local dest = base.windows_package_dest(entry, prefix)
        if (dest == null) {
            local norm = this.normalize_package_entry(entry)
            local prefix_slash = prefix + "/"
            if (norm.starts_with(prefix_slash)) {
                local rel = norm.slice(prefix_slash.len())
                if (rel.starts_with("share/gtksourceview-5/")) return rel
            }
            return null
        }
        if (dest.starts_with("share/gtk-doc/")) return null
        if (dest.starts_with("share/glib-2.0/codegen/") ||
            dest.starts_with("share/glib-2.0/gdb/") ||
            dest.starts_with("share/glib-2.0/dtds/") ||
            dest.starts_with("share/glib-2.0/gettext/")) return null
        if (this.v3_skip_windows_typelibs && dest.starts_with("lib/girepository-1.0/")) return null
        return dest
    }

    function apply_linux_package_defaults(opts) {
        base.apply_linux_package_defaults(opts)
        if (opts.entry_type == "native" && !this.v3_native_needs_gi(opts)) {
            opts.linux.deb.packages = opts.linux.deb.packages.filter(@(i, p) !p.starts_with("gir1.2-"))
        }
    }

    function stage_linux_package(opts, appdir, package_name, dependency_package = false, dependency_libraries = false) {
        local base_name = this.split_once(package_name, ":")[0]
        local build_only = this.table_get(opts, "v3_build_packages", [])
        if (build_only.contains(base_name) || build_only.contains(package_name)) return
        if (base_name.ends_with("-dev")) return
        if (opts.entry_type == "native" && !this.v3_native_needs_gi(opts) && base_name.starts_with("gir1.2-")) return
        return base.stage_linux_package(opts, appdir, package_name, dependency_package, dependency_libraries)
    }

    function v3_stage_installed_tree(opts, appdir, destdir, share_dest_rel = null) {
        local share_candidates = [
            GLib.build_filenamev([destdir, "usr", "share"]),
            GLib.build_filenamev([destdir, "usr", "local", "share"]),
            GLib.build_filenamev([destdir, "share"]),
        ]
        local share_root = null
        foreach (c in share_candidates) {
            if (this.path_exists(c) && this.is_directory(c)) {
                share_root = c
                break
            }
        }
        if (share_root == null) return
        if (share_dest_rel == null) {
            share_dest_rel = opts.target.starts_with("win-")
                ? "share"
                : GLib.build_filenamev(["usr", "share"])
        }

        // Stage runtime share subdirectories (schemas, icons, locales, app data),
        // skipping build/host-only dirs and upstream metainfo/appdata that trigger
        // third-party appstreamcli lint failures in appimagetool.
        local skip_dirs = ["man", "doc", "info", "bash-completion", "zsh", "fish", "applications", "dbus-1", "vala", "gir-1.0", "aclocal", "pkgconfig", "metainfo", "appdata"]
        foreach (item in this.children(share_root)) {
            if (skip_dirs.contains(item.name)) continue
            local dest_rel = GLib.build_filenamev([share_dest_rel, item.name])
            local dest_abs = GLib.build_filenamev([appdir, dest_rel])
            if (item.directory) {
                this.mkdir_p(dest_abs)
                if (this.host_windows()) {
                    this.copy_path(item.path, dest_abs)
                } else {
                    this.run_process(["cp", "-a", item.path + "/.", dest_abs], "installed app data (" + item.name + ")")
                }
            } else {
                this.copy_into_appdir(item.path, appdir, dest_rel, "installed app data (" + item.name + ")")
            }
            if (item.name == "glib-2.0") this.report_inc(opts, "gsettings_schemas")
            else if (item.name == "icons") this.report_inc(opts, "gtk_data")
        }
    }

    function v3_install_native_project_to_staging(opts, project, appdir) {
        local build_dir = this.recipe_build_dir(opts, project)
        if (!this.path_exists(build_dir)) return
        local destdir = GLib.dir_make_tmp("sqgipkg3-install-XXXXXX")
        try {
            local env = this.recipe_environment(opts)
            env.DESTDIR <- destdir
            if (project.build_system == "meson") {
                this.run_process(["meson", "install", "-C", build_dir, "--no-rebuild", "--destdir", destdir],
                    project.name + " meson install", null, env)
            } else if (project.build_system == "cmake") {
                this.run_process(["cmake", "--install", build_dir, "--prefix", "/usr"],
                    project.name + " cmake install", null, env)
            }
            this.v3_stage_installed_tree(opts, appdir, destdir)
        } catch (e) {
            this.remove_tree(destdir)
            throw e
        }
        this.remove_tree(destdir)
    }

    function stage_native_projects(opts, appdir) {
        base.stage_native_projects(opts, appdir)
        local install_list = this.table_get(opts, "v3_install_projects", [])
        if (install_list.len() == 0) return

        foreach (project in opts.native_projects) {
            if (!install_list.contains(project.name)) continue
            this.v3_install_native_project_to_staging(opts, project, appdir)
        }
    }

    function stage_windows_native_projects(opts, windir) {
        base.stage_windows_native_projects(opts, windir)
        local install_list = this.table_get(opts, "v3_install_projects", [])
        if (install_list.len() == 0) return

        foreach (project in opts.windows.native_projects) {
            if (!install_list.contains(project.name)) continue
            this.v3_install_native_project_to_staging(opts, project, windir)
        }
    }
}

M.create_engine <- function() {
    return SqgiPkg3Engine()
}

local function mpath(base_dir, path) {
    if (path == null || path == "") return ""
    if (GLib.path_is_absolute(path)) return path
    if (path.len() >= 2 && path.slice(1, 2) == ":") return path
    return GLib.build_filenamev([base_dir, path])
}

local function clean_rel(path) {
    local p = path.replace("\\", "/")
    while (p.starts_with("./")) p = p.slice(2)
    return p.strip("/")
}

local function resolve_platform(engine, manifest, flags, command) {
    if ("platform" in flags) return flags.platform
    if (Cli.ANDROID_DEV_COMMANDS.contains(command) || command == "setup" || command == "emulator")
        return "android"
    local targets = manifest.get("targets", {})
    local declared = targets.keys()
    if (declared.len() == 1) return declared[0]
    return engine.host_windows() ? "windows" : "linux"
}

local function convert_asset(base_dir, item, root_prefix) {
    local from_rel = typeof(item) == "string" ? item : item.from
    local to_rel = (typeof(item) == "table" && "to" in item) ? clean_rel(item.to) : clean_rel(from_rel)
    local to_dir = root_prefix + (to_rel != "" ? "/" + to_rel : "")
    local inc = (typeof(item) == "table" && "include" in item) ? item.include.slice() : ["**"]
    local exc = (typeof(item) == "table" && "exclude" in item) ? item.exclude.slice() : []
    local opt = (typeof(item) == "table" && "optional" in item) ? item.optional : false
    return {
        kind = "file_rule",
        from = mpath(base_dir, from_rel),
        to = to_dir,
        dest = null,
        include = inc,
        exclude = exc,
        match = "",
        optional = opt,
        label = "asset",
    }
}

local function convert_native(engine, base_dir, list, platform) {
    local out = []
    foreach (proj in list) {
        if ("platforms" in proj && !proj.platforms.contains(platform)) continue
        local entry = {
            name = proj.name,
            build_system = proj.get("build_system", "meson"),
            stage = proj.get("stage", true),
        }
        if ("dir" in proj) entry.dir <- proj.dir
        if ("repo" in proj) entry.repo <- proj.repo
        if ("ref" in proj) entry.ref <- proj.ref
        if ("options" in proj) entry.options <- clone proj.options
        if ("build" in proj) entry.build <- proj.build.slice()
        if ("install" in proj) entry.install <- proj.install.slice()
        if ("targets" in proj) entry.targets <- proj.targets.slice()
        if ("depends_on" in proj) entry.depends_on <- proj.depends_on.slice()
        if ("gi" in proj) entry.gi <- clone proj.gi
        if ("packages" in proj) {
            if ("linux" in proj.packages) entry.linux_package <- proj.packages.linux
            if ("windows" in proj.packages) entry.windows_package <- proj.packages.windows
            if ("android" in proj.packages) entry.android_package <- proj.packages.android
        }
        out.extend(engine.manifest_native_projects(base_dir, [entry]))
    }
    return out
}

M.load_manifest <- function(engine, manifest_path) {
    local abs = engine.abs_path(manifest_path)
    if (!engine.path_exists(abs)) throw "manifest not found: " + abs
    local raw = engine.read_file(abs)
    local manifest = sqgi.json.parse(raw)
    Schema.validate(manifest)
    return { manifest = manifest, path = abs, dir = engine.dirname(abs) }
}

M.check_host_tools <- function(engine, opts, fail_immediately = false) {
    local missing = []
    foreach (tool in opts.v3_host_tools) {
        if (!engine.executable_available(tool)) {
            missing.push(tool)
            engine.diagnostic("error", "missing required host build tool: " + tool, ["native"], "host_tool")
        }
    }
    if (fail_immediately && missing.len() > 0)
        throw "missing required host build tool(s): " + missing.join(", ")
    return missing.len()
}

M.resolve <- function(engine, loaded, parsed) {
    local manifest = loaded.manifest
    local base_dir = loaded.dir
    local flags = parsed.flags
    local command = parsed.command
    local platform = resolve_platform(engine, manifest, flags, command)
    local targets = manifest.get("targets", {})

    local opts = engine.new_options()
    opts.modules <- manifest.get("modules", []).slice()
    opts.v3_build_packages <- []
    opts.v3_install_projects <- []
    opts.v3_host_tools <- []
    opts.manifest = loaded.path
    opts.manifest_dir = base_dir
    opts.platform = platform
    opts.name = manifest.name
    opts.app_id = manifest.id
    opts.compile_scripts = true
    engine.verbose_output = flags.get("verbose", false)
    opts.keep_appdir = flags.get("keep-staging", false)
    opts.locked = flags.get("locked", false)
    opts.write_lock = flags.get("write-lock", false)

    local version = manifest.get("version", "0.1.0")
    opts.windows.nsis_version = version
    opts.android.version_name = version

    if ("icon" in manifest) opts.desktop_icon = mpath(base_dir, manifest.icon)

    // Entry
    if (typeof(manifest.entry) == "string") {
        opts.entry_type = "sqgi"
        opts.script = mpath(base_dir, manifest.entry)
        if ("source_root" in manifest) {
            opts.script_source_root = mpath(base_dir, manifest.source_root)
        } else {
            local inferred = engine.dirname(opts.script)
            if (inferred != "" && inferred != ".") opts.script_source_root = inferred
        }
    } else {
        opts.entry_type = "native"
        opts.entry_project = manifest.entry.project
        opts.entry_executable = engine.relative_dest(manifest.entry.executable.replace("\\", "/"))
        if ("android" in manifest.entry) {
            opts.android_entry = {
                project = manifest.entry.project,
                library = manifest.entry.android.library,
                symbol = manifest.entry.android.symbol,
            }
            if ("shutdown" in manifest.entry.android)
                opts.android_entry.shutdown <- manifest.entry.android.shutdown
        }
    }

    // Features (including v3 "adwaita", "svg", "gee", and "gtksourceview5" shorthands)
    local features = manifest.get("features", [])
    local has_adwaita = features.contains("adwaita")
    local has_svg = features.contains("svg")
    local has_gee = features.contains("gee")
    local has_gtksourceview5 = features.contains("gtksourceview5")
    foreach (f in features) {
        if (f == "adwaita" || f == "gtksourceview5") {
            if (!opts.features.contains("gtk4")) opts.features.push("gtk4")
        } else if (f == "svg") {
            if (!opts.features.contains("gdk-pixbuf")) opts.features.push("gdk-pixbuf")
        } else if (f == "gee") {
            // Mapped per-platform below
        } else if (!opts.features.contains(f)) {
            opts.features.push(f)
        }
    }
    if (opts.features.contains("gtk4")) opts.desktop_terminal = false

    // Portable GTK theming
    if ("gtk" in manifest) {
        local g = manifest.gtk
        if ("theme" in g) { opts.gtk_theme = g.theme; opts.windows.gtk_theme = g.theme }
        if ("icon_theme" in g) { opts.gtk_icon_theme = g.icon_theme; opts.windows.gtk_icon_theme = g.icon_theme }
        if ("font" in g) { opts.gtk_font_name = g.font; opts.windows.gtk_font_name = g.font }
        if ("dark" in g) { opts.gtk_prefer_dark = g.dark; opts.windows.gtk_prefer_dark = g.dark }
        if ("backend" in g) { opts.gdk_backend = g.backend; opts.windows.gdk_backend = g.backend }
    }

    // Portable assets -> platform app roots
    foreach (item in manifest.get("assets", [])) {
        opts.files.push(convert_asset(base_dir, item, "usr/share/sqgi/app"))
        opts.windows.files.push(convert_asset(base_dir, item, "share/sqgi/app"))
    }

    // Runtime (default: prebuilt Ooblerg sqgi package for Squirrel apps)
    if ("runtime" in manifest) {
        local rt = manifest.runtime
        opts.runtime_recipe = true
        opts.runtime_jit = rt.get("jit", true)
        opts.android_jit_requested = rt.get("jit", false)
        if ("source" in rt) opts.sqgi_source.dir = mpath(base_dir, rt.source)
        if ("sqgi" in rt) opts.sqgi_source.ref = rt.sqgi
        opts.linux.runtime = "inherit"
        opts.windows.runtime = "inherit"
    } else if (opts.entry_type == "sqgi") {
        opts.linux.runtime = "package"
        opts.windows.runtime = "package"
    }

    // Native projects (filtered by native[].platforms)
    local raw_native = manifest.get("native", [])
    foreach (proj in raw_native) {
        if ("platforms" in proj && !proj.platforms.contains(platform)) continue
        if ("host_tools" in proj) {
            foreach (t in proj.host_tools) if (!opts.v3_host_tools.contains(t)) opts.v3_host_tools.push(t)
        }
        local default_install = (opts.entry_type == "native" && proj.name == opts.entry_project &&
            ["meson", "cmake"].contains(proj.get("build_system", "meson")))
        if (proj.get("install_to_staging", default_install))
            opts.v3_install_projects.push(proj.name)
    }
    opts.native_projects.extend(convert_native(engine, base_dir, raw_native, platform == "android" ? "android" : "linux"))
    opts.windows.native_projects.extend(convert_native(engine, base_dir, raw_native, "windows"))

    // Linux target
    local lt = targets.get("linux", {})
    local baseline = lt.get("baseline", "ubuntu-24.04")
    local suites = { ["ubuntu-22.04"] = "jammy", ["ubuntu-24.04"] = "noble" }
    opts.linux.deb.suite = suites[baseline]
    opts.linux.deb.download = !flags.get("offline", false)
    opts.linux.deb.refresh = flags.get("refresh", false)
    opts.linux.ooblerg_download <- !flags.get("offline", false)
    if ("arches" in lt) {
        foreach (arch in lt.arches) opts.linux.arches.push({ arch = arch })
    }
    if ("packages" in lt) opts.linux.ooblerg_packages.extend(lt.packages)
    if ((opts.features.contains("gtk4") || has_svg) && !opts.linux.deb.packages.contains("librsvg2-common")) {
        opts.linux.deb.packages.push("librsvg2-common")
    }
    if (has_adwaita) {
        opts.v3_build_packages.push("libadwaita-1-dev")
        opts.linux.deb.packages.push("libadwaita-1-dev")
        opts.linux.deb.packages.push("libadwaita-1-0")
    }
    if (has_gee) {
        opts.v3_build_packages.push("libgee-0.8-dev")
        opts.linux.deb.packages.push("libgee-0.8-dev")
        opts.linux.deb.packages.push("libgee-0.8-2")
    }
    if (has_gtksourceview5) {
        opts.v3_build_packages.push("libgtksourceview-5-dev")
        opts.linux.deb.packages.push("libgtksourceview-5-dev")
        opts.linux.deb.packages.push("libgtksourceview-5-0")
        opts.linux.deb.packages.push("libgtksourceview-5-common")
    }
    if ("build_packages" in lt) {
        foreach (bp in lt.build_packages) {
            if (!opts.v3_build_packages.contains(bp)) opts.v3_build_packages.push(bp)
            if (!opts.linux.deb.packages.contains(bp)) opts.linux.deb.packages.push(bp)
        }
    }
    if ("deb_packages" in lt) {
        foreach (dp in lt.deb_packages) {
            if (dp.ends_with("-dev") && !opts.v3_build_packages.contains(dp)) opts.v3_build_packages.push(dp)
            if (!opts.linux.deb.packages.contains(dp)) opts.linux.deb.packages.push(dp)
        }
    }
    if ("desktop" in lt) {
        if ("comment" in lt.desktop) opts.desktop_comment = lt.desktop.comment
        if ("categories" in lt.desktop) opts.desktop_categories = lt.desktop.categories.join(";") + ";"
        if ("terminal" in lt.desktop) opts.desktop_terminal = lt.desktop.terminal
    }

    // Windows target
    local wt = targets.get("windows", {})
    opts.windows_format = wt.get("format", "installer")
    opts.windows.console = wt.get("console", false)
    opts.windows.download_packages = !flags.get("offline", false)
    opts.windows.refresh_packages = flags.get("refresh", false)
    if ((opts.features.contains("gtk4") || has_svg) && !opts.windows.packages.contains("librsvg")) opts.windows.packages.push("librsvg")
    if (opts.features.contains("gtk4") && !opts.windows.packages.contains("adwaita-icon-theme")) opts.windows.packages.push("adwaita-icon-theme")
    if (has_adwaita) {
        if (!opts.windows.packages.contains("libadwaita")) opts.windows.packages.push("libadwaita")
        if (!opts.windows.packages.contains("gsettings-desktop-schemas")) opts.windows.packages.push("gsettings-desktop-schemas")
    }
    if (has_gee && !opts.windows.packages.contains("libgee")) opts.windows.packages.push("libgee")
    if (has_gtksourceview5 && !opts.windows.packages.contains("gtksourceview5")) opts.windows.packages.push("gtksourceview5")
    if ("packages" in wt) opts.windows.packages.extend(wt.packages)
    if ("gtk" in wt) {
        local wg = wt.gtk
        if ("theme" in wg) opts.windows.gtk_theme = wg.theme
        if ("icon_theme" in wg) opts.windows.gtk_icon_theme = wg.icon_theme
        if ("font" in wg) opts.windows.gtk_font_name = wg.font
        if ("dark" in wg) opts.windows.gtk_prefer_dark = wg.dark
        if ("backend" in wg) opts.windows.gdk_backend = wg.backend
    }
    if ("fonts" in wt) {
        foreach (f in wt.fonts)
            opts.windows.fonts.push({ path = mpath(base_dir, f.from), registry_name = f.name })
    }
    if ("installer" in wt) {
        local ins = wt.installer
        if ("name" in ins) opts.windows.nsis_installer_name = ins.name
        if ("install_dir" in ins) opts.windows.nsis_install_dir = ins.install_dir
        if ("license" in ins) opts.windows.nsis_license = mpath(base_dir, ins.license)
        if ("icon" in ins) opts.windows.nsis_icon = mpath(base_dir, ins.icon)
        if ("header" in ins) opts.windows.nsis_header_image = mpath(base_dir, ins.header)
        if ("welcome" in ins) opts.windows.nsis_welcome_image = mpath(base_dir, ins.welcome)
        if ("desktop_shortcut" in ins) opts.windows.nsis_desktop_shortcut = ins.desktop_shortcut
        if ("start_menu_shortcut" in ins) opts.windows.nsis_start_menu_shortcut = ins.start_menu_shortcut
        if ("start_menu_folder" in ins) opts.windows.nsis_start_menu_folder = ins.start_menu_folder
        if ("autostart" in ins) opts.windows.nsis_autostart = ins.autostart
        if ("side_by_side" in ins) opts.windows.nsis_side_by_side = ins.side_by_side
    }

    // Android target
    local at = targets.get("android", {})
    opts.android_manifest_section = "targets"
    opts.android.format = at.get("format", "apk")
    opts.android.min_sdk = at.get("min_sdk", 31)
    opts.android.version_code = at.get("version_code", 1)
    opts.android.compiler = at.get("compiler", "none")
    opts.android.variant = flags.get("release", false) ? "release" : "debug"
    opts.android.download = !flags.get("offline", false)
    opts.android.refresh = flags.get("refresh", false)
    if ("arches" in at) opts.android.architectures = at.arches.slice()
    if ("sdk" in at) opts.android.sdk = at.sdk
    if (has_svg && !opts.android.packages.contains("media-librsvg")) opts.android.packages.push("media-librsvg")
    if (has_gee && !opts.android.packages.contains("extras-libgee")) opts.android.packages.push("extras-libgee")
    if (has_gtksourceview5 && !opts.android.packages.contains("extras-gtksourceview5")) opts.android.packages.push("extras-gtksourceview5")
    if ("namespaces" in at) {
        foreach (ns in at.namespaces) if (!opts.android.namespaces.contains(ns)) opts.android.namespaces.push(ns)
    }
    if ("packages" in at) opts.android.packages.extend(at.packages)
    if ("permissions" in at) opts.android.permissions.extend(at.permissions)
    if ("serial" in flags) opts.android.serial = flags.serial

    // Platform -> target selection
    if (platform == "linux") {
        opts.target = (opts.linux.arches.len() > 1 && !("arch" in flags)) ? "appimage-all" : "appimage"
    } else if (platform == "windows") {
        opts.target = opts.windows_format == "dir" ? "win-dir" : "win-nsis"
    } else if (platform == "android") {
        opts.target = opts.android.format == "aab" ? "android-aab" : "android-apk"
    }

    // CLI arch & output overrides
    if ("arch" in flags) {
        if (platform == "linux") {
            local norm = engine.normalize_appimage_arch(flags.arch)
            opts.appimage_arch = norm
            opts.linux.arches = [{ arch = norm }]
        } else if (platform == "android") {
            opts.android.architectures = [flags.arch]
        }
    }
    if ("output" in flags) {
        opts.output_dir = engine.abs_path(flags.output)
        opts.output_dir_forced = true
    }

    if (command != "clean") foreach (name in opts.modules) engine.module_source(name)
    engine.apply_project_defaults(opts)
    return opts
}

return M

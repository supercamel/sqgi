local Base = import("options.nut")

class SqgiPkgSchema extends Base.SqgiPkgOptions {
    function schema_fields() {
        return {
            manifest = ["$schema","app_id", "appimage_arch", "appimagetool", "appimagetool_cache", "build_dir", "compile_scripts", "desktop_categories", "desktop_comment", "desktop_icon", "desktop_terminal", "entry", "files", "gdk_backend", "gdk_pixbuf_loaders", "gio_modules", "gsettings_schemas", "gstreamer_plugins", "gtk_data", "gtk_font_name", "gtk_icon_theme", "gtk_prefer_dark", "gtk_theme", "icon", "includes", "keep_appdir", "libraries", "linux", "linux_arches", "name", "native_projects", "output", "refresh_appimagetool", "resources", "script", "script_dirs", "scripts", "sqgi_source", "target", "typelibs", "windows", "schema_version", "runtime", "features", "native", "platforms"],
            linux = ["runtime", "ooblerg_packages", "ooblerg_repository", "arches", "build", "copy_dependencies", "deb", "deb_download", "deb_package_cache", "deb_packages", "deb_refresh", "deb_suite", "deb_sysroot_cache", "download_packages", "library_dirs", "package_cache", "packages", "refresh_packages", "suite", "sysroot", "sysroot_cache"],
            windows = ["package_source", "runtime", "auto_packages", "build", "build_dependencies", "build_dir", "build_packages", "cmake_toolchain", "console", "download_packages", "files", "fonts", "gdk_backend", "gtk_font_name", "gtk_icon_theme", "gtk_prefer_dark", "gtk_theme", "libraries", "meson_cross_file", "sysroot", "native_dependencies", "native_projects", "nsis", "nsis_options", "package_cache", "packages", "refresh_packages", "repo_url", "typelibs"],
            sqgi_source = ["branch", "cache", "cache_dir", "commit", "dir", "git", "path", "ref", "repo", "shallow", "submodules", "tag", "update"],
            entry = ["executable", "linux", "path", "project", "script", "source_root", "type", "windows", "android"],
            entry_android = ["project", "library", "symbol", "shutdown"],
            nsis_options = ["autostart", "desktop_shortcut", "header_image", "icon", "install_dir", "installer_name", "license", "request_execution_level", "side_by_side", "version", "start_menu_folder", "start_menu_shortcut", "uninstall_registry", "welcome_finish_image", "welcome_image"],
            native_projects = ["linux_package", "windows_package", "android_package", "depends_on", "branch", "build", "commit", "dir", "files", "git", "install", "libraries", "name", "ref", "repo", "shallow", "stage", "submodules", "tag", "typelibs", "update", "build_system", "options", "gi", "targets"],
            arches = ["appimage_arch", "arch", "build", "build_dir", "cmake_toolchain", "copy_dependencies", "deb", "deb_download", "deb_package_cache", "deb_packages", "deb_refresh", "deb_suite", "deb_sysroot_cache", "download_packages", "entry_linux", "files", "gdk_pixbuf_loaders", "gio_modules", "gsettings_schemas", "gstreamer_plugins", "gtk_data", "inherit_native_projects", "libraries", "library_dirs", "meson_cross_file", "native_projects", "output", "package_arch", "package_cache", "packages", "refresh_packages", "resources", "suite", "sysroot", "sysroot_cache", "typelibs"],
            deb = ["download", "package_cache", "packages", "refresh", "suite", "sysroot_cache"],
            files = ["path", "src", "dest", "from", "dir", "to", "include", "includes", "glob", "globs", "exclude", "excludes", "match", "regex", "optional"],
            fonts = ["path", "registry_name", "name"],
            gi = ["strategy", "namespace", "version", "library"],
            runtime = ["sqgi", "source", "jit"],
            platforms = ["linux", "windows"],
            platform_linux = ["architectures", "baseline", "runtime"],
            platform_windows = ["architectures", "format"]
        }
    }

    function apply_recipe_manifest(opts, manifest, base_dir) {
        local runtime = this.table_get(manifest, "runtime")
        if (runtime != null) {
            local ref = this.table_get(runtime, "sqgi")
            local source = this.table_get(runtime, "source")
            if ("sqgi" in runtime && (typeof(ref) != "string" || ref == ""))
                this.fail("runtime.sqgi requires a nonempty version, tag or commit")
            if ("source" in runtime && (typeof(source) != "string" || source == ""))
                this.fail("runtime.source requires a nonempty local SQGI source directory")
            if (ref == null && source == null)
                this.fail("runtime requires a local source checkout (runtime.source) or a version, tag or commit (runtime.sqgi)")
            opts.runtime_recipe = true
            if (ref != null && opts.sqgi_source.ref == "") opts.sqgi_source.ref = ref
            opts.runtime_jit = this.table_get(runtime, "jit", true)
            if (source != null && opts.sqgi_source.dir == "") opts.sqgi_source.dir = this.manifest_path(base_dir, source)
        }
        local features = this.table_get(manifest, "features", [])
        if (typeof(features) != "array") this.fail("features must be an array")
        foreach (feature in features) {
            if (!["gtk4", "gstreamer", "gdk-pixbuf", "soup3"].contains(feature)) this.fail("unknown feature: " + feature)
            opts.features.push(feature)
        }
        local native = this.table_get(manifest, "native", [])
        if (typeof(native) == "table") native = [native]
        if (typeof(native) != "array") this.fail("native must be an object or array")
        if ((features.len() > 0 || runtime != null || native.len() > 0) && opts.linux.deb.download_forced == null) {
            opts.linux.deb.download = true
        }
        if (features.contains("gtk4") && !opts.desktop_terminal_forced) opts.desktop_terminal = false
        foreach (project in native) {
            local recipe = clone project
            if (!("build_system" in recipe)) recipe.build_system <- "meson"
            this.append_values(opts.native_projects, this.manifest_native_projects(base_dir, [recipe]))
            this.append_values(opts.windows.native_projects, this.manifest_native_projects(base_dir, [recipe]))
        }
        local platforms = this.table_get(manifest, "platforms", {})
        if ("linux" in platforms) {
            local linux = platforms.linux
            if ("runtime" in linux) opts.linux.runtime = linux.runtime
            if ("architectures" in linux) this.append_values(opts.linux.arches, this.manifest_linux_arches(base_dir, linux.architectures))
            if ("baseline" in linux) {
                local suites = { "ubuntu-22.04": "jammy", "ubuntu-24.04": "noble" }
                if (!(linux.baseline in suites)) this.fail("unknown Linux baseline: " + linux.baseline)
                if (!opts.linux.deb.suite_forced) opts.linux.deb.suite = suites[linux.baseline]
                if (opts.linux.deb.download_forced == null) opts.linux.deb.download = true
            }
        }
        if ("windows" in platforms) {
            local windows = platforms.windows
            if ("architectures" in windows && (typeof(windows.architectures) != "array" || windows.architectures.len() != 1 || windows.architectures[0] != "x86_64"))
                this.fail("Windows packaging currently supports architectures: [x86_64]")
            if ("format" in windows && windows.format != "installer" && windows.format != "directory")
                this.fail("platforms.windows.format must be installer or directory")
            opts.windows_format = this.table_get(windows, "format", "installer")
        }
    }

    function validate_manifest_schema(value, kind = "manifest", path = "manifest", strict = false, key_path = null) {
        if (key_path == null) key_path = this.schema_json_path(path)
        current_error_path = clone key_path
        if (typeof(value) != "table") this.fail(path + " must be an object")
        local fields = this.schema_fields()
        if (kind == "manifest") {
            local version = this.table_get(value, "schema_version", 1)
            if (typeof(version) != "integer" || (version != 1 && version != 2)) this.fail("manifest.schema_version must be 1 or 2")
            strict = version == 2
        }
        foreach (key, item in value) {
            local label = path + "." + key
            local field_path = clone key_path; field_path.push(key)
            current_error_path = field_path
            if (kind == "windows" && (key == "msys2_root" || key == "msys2_prefix"))
                this.fail(label + " is no longer supported; use Ooblerg and an owned windows.sysroot (fixed mingw64 prefix)")
            if (!fields[kind].contains(key)) {
                if (strict) this.fail("unknown field: " + label)
                this.diagnostic("warning", "unknown field: " + label + " (ignored)", current_error_path, "unknown_field")
                continue
            }
            if (item == null) continue
            if (kind == "nsis_options" && key == "side_by_side" && typeof(item) != "bool") this.fail(label + " must be a boolean")
            if (kind == "nsis_options" && key == "version" && (typeof(item) != "string" || !regexp("^[A-Za-z0-9][A-Za-z0-9._+\\-]*$").match(item)))
                this.fail(label + " must be a version string containing letters, numbers, dots, underscores, plus or minus signs")
            if (kind == "windows" && key == "package_source" && item != "ooblerg") this.fail(label + " must be ooblerg; MSYS2 support has been removed")
            if (kind == "windows" && key == "runtime" && item != "inherit" && item != "package") this.fail(label + " must be inherit or package")
            if ((kind == "linux" || kind == "platform_linux") && key == "runtime" && item != "inherit" && item != "package") this.fail(label + " must be inherit or package")
            if ((key == "windows_package" || key == "linux_package" || key == "android_package") && (typeof(item) != "string" || item == "")) this.fail(label + " requires a nonempty Ooblerg package name")
            if (key == "windows_package" && item.starts_with("mingw-w64-") && item != "mingw-w64-runtime")
                this.fail(label + ": MSYS2 package names are no longer supported; select an Ooblerg catalog name")
            if (kind == "linux" && key == "ooblerg_packages") {
                if (typeof(item) != "array") this.fail(label + " must be an array")
                foreach (entry in item) if (typeof(entry) != "string" || entry == "") this.fail(label + " entries must be nonempty strings")
            }
            if (kind == "linux" && key == "ooblerg_repository" && (typeof(item) != "string" || item == ""))
                this.fail(label + " must be a nonempty repository origin")
            if (key == "build_system" && item != "meson" && item != "cmake" && item != "custom") this.fail(label + " must be meson, cmake or custom")
            if (key == "strategy" && item != "host" && item != "target" && item != "auto") this.fail(label + " must be host, target or auto")
            if (key == "gi") {
                if (typeof(item) != "table") this.fail(label + " must be an object")
                foreach (field in ["namespace", "version", "library"])
                    if (!(field in item) || typeof(item[field]) != "string" || item[field] == "") this.fail(label + "." + field + " must be a nonempty string")
            }
            if (key == "options") {
                if (typeof(item) != "table") this.fail(label + " must be an object")
                foreach (option, setting in item)
                    if (!["string", "integer", "float", "bool"].contains(typeof(setting))) this.fail(label + "." + option + " must be scalar")
            }
            if (["features", "architectures", "targets", "depends_on"].contains(key)) {
                if (typeof(item) != "array") this.fail(label + " must be an array")
                foreach (entry in item) if (typeof(entry) != "string") this.fail(label + " entries must be strings")
            }
            if (key == "build" || key == "install") {
                local commands = typeof(item) == "array" ? item : [item]
                foreach (command in commands) {
                    if (typeof(command) == "string") continue
                    if (typeof(command) != "table" || !("argv" in command) || typeof(command.argv) != "array" || command.argv.len() == 0)
                        this.fail(label + " commands must be shell strings or objects with nonempty argv")
                    foreach (arg in command.argv) if (typeof(arg) != "string") this.fail(label + " argv entries must be strings")
                    if ("env" in command) {
                        if (typeof(command.env) != "table") this.fail(label + " env must be an object")
                        foreach (key, value in command.env) if (typeof(value) != "string") this.fail(label + " env values must be strings")
                    }
                    foreach (key, value in command) if (key != "argv" && key != "env") this.fail(label + " unknown command field: " + key)
                }
            }
            if (kind == "windows" && key == "runtime") continue
            local child = key
            if (kind == "platforms") child = "platform_" + key
            if (kind == "entry" && key == "android") child = "entry_android"
            if (key == "native" || key == "native_dependencies") child = "native_projects"
            if (key == "linux_arches") child = "arches"
            local nested = (kind == "manifest" && ["linux", "windows", "entry", "sqgi_source", "native_projects", "native", "linux_arches", "runtime", "platforms"].contains(key)) ||
                (kind == "linux" && (key == "deb" || key == "arches")) ||
                (kind == "windows" && ["native_projects", "native_dependencies", "build_dependencies", "nsis_options"].contains(key)) ||
                (kind == "arches" && (key == "deb" || key == "native_projects")) || (kind == "native_projects" && key == "gi") || kind == "platforms" || (kind == "entry" && key == "android")
            if (key == "build_dependencies") child = "native_projects"
            if (key == "files" || key == "fonts") nested = true
            if (nested && child in fields) {
                if ((child == "entry" || child == "sqgi_source") && typeof(item) == "string") continue
                if (child == "native_projects" || child == "arches" || child == "files" || child == "fonts") {
                    local entries = typeof(item) == "array" ? item : [item]
                    foreach (i, entry in entries) {
                        if ((child == "arches" || child == "files" || child == "fonts") && typeof(entry) == "string") continue
                        local child_path = clone field_path; child_path.push(i)
                        this.validate_manifest_schema(entry, child, label + "[" + i + "]", strict, child_path)
                    }
                } else this.validate_manifest_schema(item, child, label, strict, field_path)
            }
            current_error_path = field_path
            if (["compile_scripts", "keep_appdir", "desktop_terminal", "download", "update",
                    "shallow", "submodules", "stage", "console", "auto_packages", "download_packages",
                    "refresh_packages", "deb_download", "deb_refresh", "copy_dependencies",
                    "inherit_native_projects", "jit"].contains(key) && typeof(item) != "bool")
                this.fail(label + " must be a boolean")
            if (["name", "app_id", "desktop_comment", "target", "script", "build_dir", "output", "dir", "repo",
                    "ref", "branch", "suite", "build_system", "baseline", "format"].contains(key) && typeof(item) != "string")
                this.fail(label + " must be a string")
        }
        current_error_path = null
    }
}
return { SqgiPkgSchema = SqgiPkgSchema }

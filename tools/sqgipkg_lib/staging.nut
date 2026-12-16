local GLib = import("GLib")
local Gio = import("Gio")
local Base = import("recipes.nut")

class SqgiPkgStaging extends Base.SqgiPkgRecipes {
    function cnut_dest_for_script_dest(dest_rel) {
        if (dest_rel.ends_with(".cnut")) return dest_rel
        return dest_rel.ends_with(".nut")
            ? this.replace_suffix(dest_rel, ".nut", ".cnut")
            : (dest_rel + ".cnut")
    }

    function compile_script_to(src_abs, dest_abs, source_name = null) {
        local closure = source_name == null || this.script_is_bytecode(src_abs)
            ? loadfile(src_abs, true) : compilestring(this.read_file(src_abs), source_name)
        if (closure == null) this.fail("failed to compile script: " + src_abs)
        writeclosuretofile(dest_abs, closure)
    }

    function link_script_compat(opts, appdir, script_dest_rel, cnut_dest_rel) {
        if (script_dest_rel == cnut_dest_rel) return

        local link_abs = GLib.build_filenamev([appdir, script_dest_rel])
        local target_rel = this.basename(cnut_dest_rel)
        if (opts.target.starts_with("win-") || opts.target.starts_with("android-")) {
            local cnut_abs = GLib.build_filenamev([appdir, cnut_dest_rel])
            this.copy_path(cnut_abs, link_abs)
            this.report_inc(opts, "script_links")
            return
        }

        this.run_shell(
            "rm -f " + this.shell_quote(link_abs) + " && ln -s " + this.shell_quote(target_rel) + " " + this.shell_quote(link_abs),
            "linking script bytecode compatibility path"
        )
        this.report_inc(opts, "script_links")
    }

    function stage_kernel_file(opts, appdir, src_abs, dest_rel, staged) {
        dest_rel = this.relative_dest(dest_rel)
        if (this.table_get(staged, dest_rel, false)) return
        if (!this.path_exists(src_abs)) this.fail("kernel source not found: " + src_abs)
        this.copy_into_appdir(src_abs, appdir, dest_rel, "kernel source")
        staged[dest_rel] <- true
        this.report_inc(opts, "resources")

        foreach (imp in this.kernel_import_literals(src_abs)) {
            if (!this.is_local_kernel_import(imp)) continue
            local rel = this.normalize_script_import_path(imp)
            local dep_src = GLib.build_filenamev([this.dirname(src_abs), rel])
            if (!this.path_exists(dep_src))
                this.fail("imported kernel not found: " + imp + " from " + src_abs)
            local dep_dest = this.script_dest_for_import(dest_rel, imp)
            this.stage_kernel_file(opts, appdir, dep_src, dep_dest, staged)
        }
    }

    function stage_script_imports(opts, appdir, src_abs, dest_rel, staged, source_root = null, dest_root_rel = null) {
        this.stage_script_kernels(opts, appdir, src_abs, staged)
        foreach (import_path in this.script_import_literals(src_abs)) {
            if (this.is_local_kernel_import(import_path)) {
                local path = this.normalize_script_import_path(import_path)
                local dep_src = GLib.build_filenamev([this.dirname(src_abs), path])
                local dep_dest = this.script_dest_for_import(dest_rel, import_path)
                if (!this.path_exists(dep_src) && source_root != null) {
                    local rooted = GLib.build_filenamev([source_root, path])
                    if (this.path_exists(rooted)) {
                        dep_src = rooted
                        dep_dest = this.script_dest_for_import(dest_rel, import_path, dest_root_rel)
                    }
                }
                if (!this.path_exists(dep_src))
                    this.fail("imported kernel not found: " + import_path + " from " + src_abs)
                this.stage_kernel_file(opts, appdir, dep_src, dep_dest, staged)
                continue
            }
            if (!this.is_local_script_import(import_path)) continue

            local path = this.normalize_script_import_path(import_path)
            local dep_src = GLib.build_filenamev([this.dirname(src_abs), path])
            local dep_dest = this.script_dest_for_import(dest_rel, import_path)
            if (!this.path_exists(dep_src) && source_root != null) {
                local rooted = GLib.build_filenamev([source_root, path])
                if (this.path_exists(rooted)) {
                    dep_src = rooted
                    dep_dest = this.script_dest_for_import(dest_rel, import_path, dest_root_rel)
                }
            }
            if ("modules" in opts && import_path == path && path.ends_with(".nut") &&
                opts.modules.contains(path.slice(0, -4))) {
                if (this.path_exists(dep_src))
                    this.fail("local script conflicts with declared module: " + path)
                continue
            }
            if (!this.path_exists(dep_src))
                this.fail("imported script not found: " + import_path + " from " + src_abs)

            this.stage_script_file(opts, appdir, dep_src, dep_dest, "imported script", staged, source_root, dest_root_rel)
        }
    }

    function stage_script_kernels(opts, appdir, src_abs, staged) {
        // kernel.load paths are relative to the application working directory,
        // not to the importing module. Packaged runtimes use SQGI_APP_SHARE.
        local root = opts.script_source_root != "" ? opts.script_source_root :
            (opts.manifest_dir != "" ? opts.manifest_dir : GLib.get_current_dir())
        foreach (path in this.script_kernel_literals(src_abs)) {
            if (GLib.path_is_absolute(path) || this.is_windows_drive_path(path) || path.find("://") != null) continue
            local relative = this.relative_dest(path)
            local src = GLib.build_filenamev([root, relative])
            if (!this.path_exists(src))
                this.fail("kernel source not found: " + path + " from " + src_abs)
            local dest = GLib.build_filenamev([this.app_script_root_rel(opts), relative])
            this.stage_kernel_file(opts, appdir, src, dest, staged)
        }
    }

    function stage_script_file(opts, appdir, src, dest_rel, description, staged, source_root = null, dest_root_rel = null) {
        this.require_compiled_scripts(opts)
        local src_abs = this.abs_path(src)
        if (!this.path_exists(src_abs)) this.fail(description + " not found: " + src)
        this.scan_script_imports(opts, src_abs)

        dest_rel = this.relative_dest(dest_rel)
        if (this.table_get(staged, dest_rel, false)) return null
        staged[dest_rel] <- true

        local cnut_dest_rel = this.relative_dest(this.cnut_dest_for_script_dest(dest_rel))
        local cnut_abs = GLib.build_filenamev([appdir, cnut_dest_rel])
        this.mkdir_p(this.dirname(cnut_abs))
        this.compile_script_to(src_abs, cnut_abs)
        this.report_inc(opts, "scripts_compiled")
        this.link_script_compat(opts, appdir, dest_rel, cnut_dest_rel)
        this.stage_script_imports(opts, appdir, src_abs, dest_rel, staged, source_root, dest_root_rel)
        return cnut_dest_rel
    }

    function script_is_bytecode(path) {
        local input = file(path, "rb")
        local header = input.len() >= 2 ? input.readblob(2) : null
        input.close()
        return header != null && header[0] == 0xfa && header[1] == 0xfa
    }

    function finalize_packaged_scripts(opts, directory) {
        this.require_compiled_scripts(opts)
        // File rules, resources, native installs and dependency packages can
        // introduce scripts after normal script staging (or overwrite it).
        // Compile in place so their authored paths and imports remain valid.
        foreach (path in this.find_files(directory)) {
            local name = path.tolower()
            if (!name.ends_with(".nut") && !name.ends_with(".cnut")) continue
            if (this.script_is_bytecode(path)) {
                if (loadfile(path, true) == null) this.fail("invalid packaged bytecode: " + path)
                continue
            }
            local temporary = path + "." + GLib.uuid_string_random() + ".tmp"
            try {
                // Android ABI builds must produce identical shared assets.
                // Do not embed the per-build staging directory in bytecode.
                this.compile_script_to(path, temporary, path.slice(directory.len() + 1))
                Gio.File.new_for_path(temporary).move(Gio.File.new_for_path(path), Gio.FileCopyFlags.overwrite, null, null)
            } catch (error) {
                this.remove_tree(temporary)
                throw error
            }
            this.report_inc(opts, "scripts_compiled")
        }
    }

    function copy_or_compile_include_spec(opts, spec, appdir, staged) {
        local parts = this.split_once(spec, "=")
        local src = parts[0]
        local dest = parts[1]
        if (dest == null) {
            dest = opts.target.starts_with("win-")
                ? GLib.build_filenamev(["share", "sqgi", "resources", this.basename(src)])
                : GLib.build_filenamev(["usr", "share", "sqgi", "resources", this.basename(src)])
        }

        if (src.ends_with(".nut") || dest.ends_with(".nut") || dest.ends_with(".cnut")) {
            this.stage_script_file(opts, appdir, src, dest, "include script", staged)
            return
        }

        this.copy_into_appdir(src, appdir, dest, "include")
        this.report_inc(opts, "includes")
    }

    function app_script_root_rel(opts) {
        return opts.target.starts_with("win-")
            ? GLib.build_filenamev(["share", "sqgi", "app"])
            : GLib.build_filenamev(["usr", "share", "sqgi", "app"])
    }

    function script_entry_layout(opts) {
        local script = this.abs_path(opts.script), source = opts.script_source_root
        if (source == "") return { source = this.dirname(script), entry = "main.nut" }
        source = this.abs_path(source)
        local relative = Gio.File.new_for_path(source).get_relative_path(Gio.File.new_for_path(script))
        if (relative == null || relative == "") this.fail("entry script must be inside entry.source_root")
        return { source = source, entry = this.relative_dest(relative) }
    }

    function add_script_spec(opts, appdir, spec, staged) {
        local parts = this.split_once(spec, "=")
        local src = parts[0]
        local dest = parts[1]
        if (dest == null) dest = this.script_dest_for_source(src)
        local app_root = this.app_script_root_rel(opts)
        dest = GLib.build_filenamev([app_root, dest])
        this.stage_script_file(opts, appdir, src, dest, "script", staged, this.dirname(this.abs_path(src)), app_root)
    }

    function list_nut_files(dir) {
        local path = this.abs_path(dir)
        if (!this.path_exists(path)) this.fail("script directory not found: " + dir)
        return this.find_files(path, "*.nut", -1, false, true)
    }

    function add_script_dir(opts, appdir, dir, main_script_abs, staged) {
        foreach (src in this.list_nut_files(dir)) {
            local src_abs = this.abs_path(src)
            if (src_abs == main_script_abs) continue

            local dest = this.script_dest_for_source(src_abs, dir)
            local app_root = this.app_script_root_rel(opts)
            dest = GLib.build_filenamev([app_root, dest])
            this.stage_script_file(opts, appdir, src_abs, dest, "script directory entry", staged, this.abs_path(dir), app_root)
        }
    }

    function file_spec_is_rule(spec) {
        return typeof(spec) == "table" && this.table_get(spec, "kind", "") == "file_rule"
    }

    function file_rule_relative_path(rule, path) {
        local root = Gio.File.new_for_path(rule.from), source = Gio.File.new_for_path(path)
        if (source.equal(root)) return this.basename(path)
        local relative = root.get_relative_path(source)
        if (relative == null)
            this.fail(rule.label + " rule produced path outside source root: " + path)
        return this.relative_dest(relative)
    }

    function list_file_rule_sources(rule) {
        if (!this.path_exists(rule.from)) {
            if (rule.optional) return []
            this.fail(rule.label + " rule source not found: " + rule.from)
        }
        return this.is_directory(rule.from) ? this.find_files(rule.from) : [rule.from]
    }

    function glob_segment_match(pattern, text) {
        local p = 0
        local t = 0
        local star = -1
        local retry = 0

        while (t < text.len()) {
            if (p < pattern.len() && pattern.slice(p, p + 1) == "\\") {
                if (p + 1 >= pattern.len()) return false
                if (text.slice(t, t + 1) == pattern.slice(p + 1, p + 2)) {
                    p += 2
                    t++
                    continue
                }
            } else if (p < pattern.len() &&
                (pattern.slice(p, p + 1) == "?" || pattern.slice(p, p + 1) == text.slice(t, t + 1))) {
                p++
                t++
                continue
            } else if (p < pattern.len() && pattern.slice(p, p + 1) == "*") {
                star = p
                retry = t
                p++
                continue
            } else if (star != -1) {
                p = star + 1
                retry++
                t = retry
                continue
            }
            return false
        }

        while (p < pattern.len() && pattern.slice(p, p + 1) == "*") p++
        return p == pattern.len()
    }

    function path_glob_match_parts(pattern_parts, path_parts, pi, si) {
        if (pi == pattern_parts.len()) return si == path_parts.len()

        local part = pattern_parts[pi]
        if (part == "**") {
            if (pi + 1 == pattern_parts.len()) return true
            for (local next = si; next <= path_parts.len(); next++) {
                if (this.path_glob_match_parts(pattern_parts, path_parts, pi + 1, next))
                    return true
            }
            return false
        }

        if (si >= path_parts.len()) return false
        if (!this.glob_segment_match(part, path_parts[si])) return false
        return this.path_glob_match_parts(pattern_parts, path_parts, pi + 1, si + 1)
    }

    function path_glob_match(pattern, path) {
        return this.path_glob_match_parts(this.split_path(pattern), this.split_path(path), 0, 0)
    }

    function file_rule_matches_globs(patterns, rel) {
        foreach (pattern in patterns) {
            if (this.path_glob_match(pattern, rel)) return true
        }
        return false
    }

    function file_rule_regex_captures(rule, rel) {
        if (rule.match == "") return null

        local rx = regexp(rule.match)
        if (!rx.match(rel)) return false

        local captures = []
        foreach (capture in rx.capture(rel))
            captures.push(rel.slice(capture.begin, capture.end))
        return captures
    }

    function file_rule_dirname(rel) {
        local slash = null
        for (local i = rel.len() - 1; i >= 0; i--) {
            if (rel.slice(i, i + 1) == "/") {
                slash = i
                break
            }
        }
        if (slash == null) return ""
        return rel.slice(0, slash)
    }

    function file_rule_template_value(name, rel) {
        if (name == "rel") return rel
        if (name == "basename") return this.basename(rel)
        if (name == "dirname") return this.file_rule_dirname(rel)
        this.fail("unknown file rule template placeholder: {" + name + "}")
    }

    function file_rule_render_template(rule, template, rel, captures) {
        local out = ""
        for (local i = 0; i < template.len(); i++) {
            local ch = template.slice(i, i + 1)
            if (ch == "$") {
                if (i + 1 >= template.len()) {
                    out += ch
                    continue
                }
                local next = template.slice(i + 1, i + 2)
                if (next == "$") {
                    out += "$"
                    i++
                    continue
                }
                local code = next[0]
                if (code >= '0' && code <= '9') {
                    if (captures == null)
                        this.fail(rule.label + " rule dest references captures but has no match regex")
                    local index = code - '0'
                    if (index >= captures.len())
                        this.fail(rule.label + " rule dest references missing capture $" + next)
                    out += captures[index]
                    i++
                    continue
                }
                out += ch
            } else if (ch == "{") {
                local end = null
                for (local j = i + 1; j < template.len(); j++) {
                    if (template.slice(j, j + 1) == "}") {
                        end = j
                        break
                    }
                }
                if (end == null) {
                    out += ch
                    continue
                }
                out += this.file_rule_template_value(template.slice(i + 1, end), rel)
                i = end
            } else {
                out += ch
            }
        }
        return out
    }

    function expand_file_rule(rule, structured = false) {
        local out = []
        foreach (src in this.list_file_rule_sources(rule)) {
            local rel = this.file_rule_relative_path(rule, src)
            if (!this.file_rule_matches_globs(rule.include, rel)) continue
            if (rule.exclude.len() > 0 && this.file_rule_matches_globs(rule.exclude, rel)) continue

            local captures = this.file_rule_regex_captures(rule, rel)
            if (captures == false) continue

            local dest = rule.dest == null
                ? GLib.build_filenamev([rule.to, rel])
                : this.file_rule_render_template(rule, rule.dest, rel, captures)
            dest = this.relative_dest(dest)
            out.push(structured ? { kind = "file_pair", source = src, destination = dest } : src + "=" + dest)
        }

        if (out.len() == 0 && !rule.optional)
            this.fail(rule.label + " rule matched no files: " + rule.from)
        return out
    }

    function copy_file_spec(opts, spec, appdir) {
        if (this.file_spec_is_rule(spec)) {
            foreach (expanded in this.expand_file_rule(spec, true))
                this.copy_file_spec(opts, expanded, appdir)
            return
        }

        local parts = typeof(spec) == "table" && this.table_get(spec, "kind", "") == "file_pair" ? [spec.source, spec.destination] : this.split_once(spec, "=")
        local src = parts[0]
        local dest = parts[1]
        if (dest == null) this.fail("--file requires PATH=DEST")
        local name = src.tolower()
        if (!this.is_directory(src) && (name.ends_with(".nut") || name.ends_with(".cnut"))) {
            this.require_compiled_scripts(opts)
            local destination = GLib.build_filenamev([appdir, this.relative_dest(dest)])
            this.mkdir_p(this.dirname(destination))
            // A file mapping may deliberately rename a script without an
            // extension. Compile using the source type, preserving its path.
            // Android runs from the staged application root. Scripts that use
            // getstackinfos().src to find siblings need their on-device path.
            local root = this.app_script_root_rel(opts) + "/"
            local source_name = opts.target.starts_with("android-") && dest.starts_with(root) ? dest.slice(root.len()) : null
            this.compile_script_to(this.abs_path(src), destination, source_name)
            this.report_inc(opts, "scripts_compiled")
            this.report_inc(opts, "manual_files")
            return
        }
        this.copy_into_appdir(src, appdir, dest, "file")
        this.report_inc(opts, "manual_files")
    }

    function copy_library(opts, path, appdir, description = "shared library") {
        this.copy_to_dir(path, appdir, GLib.build_filenamev(["usr", "lib"]), description)
        this.report_inc(opts, "libraries")
    }

    function copy_windows_library(opts, path, windir, description = "Windows shared library") {
        this.copy_to_dir(path, windir, "bin", description)
        this.report_inc(opts, "libraries")
    }

    function copy_windows_typelib(opts, path, windir, description = "Windows GI typelib") {
        this.copy_to_dir(path, windir, GLib.build_filenamev(["lib", "girepository-1.0"]), description)
        this.report_inc(opts, "typelibs")
    }

    function copy_runtime_bucket(opts, path, appdir, dest_dir_rel, description, report_key) {
        local src = this.abs_path(path)
        if (!this.path_exists(src)) this.fail(description + " not found: " + path)
        local dest = GLib.build_filenamev([appdir, this.relative_dest(dest_dir_rel)])
        this.mkdir_p(dest)
        if (this.host_windows()) this.copy_path(src, this.is_directory(src) ? dest : GLib.build_filenamev([dest, this.basename(src)]))
        else this.run_process(["cp", "-a", this.is_directory(src) ? src + "/." : src, dest + "/"], description)
        this.report_inc(opts, report_key)
    }

    function copy_gstreamer_plugin(opts, path, appdir) {
        this.copy_runtime_bucket(opts, path, appdir,
            GLib.build_filenamev(["usr", "lib", "gstreamer-1.0"]),
            "GStreamer plugin", "gstreamer_plugins")
    }

    function copy_gi_typelib(opts, path, appdir, description = "GI typelib") {
        this.copy_runtime_bucket(opts, path, appdir,
            GLib.build_filenamev(["usr", "lib", "girepository-1.0"]),
            description, "typelibs")
    }

    function copy_gsettings_schema(opts, path, appdir) {
        this.copy_runtime_bucket(opts, path, appdir,
            GLib.build_filenamev(["usr", "share", "glib-2.0", "schemas"]),
            "GSettings schema", "gsettings_schemas")
    }

    function copy_gio_module(opts, path, appdir) {
        this.copy_runtime_bucket(opts, path, appdir,
            GLib.build_filenamev(["usr", "lib", "gio", "modules"]),
            "GIO module", "gio_modules")
    }

    function copy_gdk_pixbuf_loader(opts, path, appdir) {
        this.copy_runtime_bucket(opts, path, appdir,
            GLib.build_filenamev(["usr", "lib", "gdk-pixbuf-2.0", "2.10.0", "loaders"]),
            "gdk-pixbuf loader", "gdk_pixbuf_loaders")
    }

    function sqgi_source_checkout_name(opts) {
        local repo = opts.sqgi_source.repo == "" ? this.default_sqgi_source_repo() : opts.sqgi_source.repo
        local name = this.sanitize_id(this.git_repo_basename(repo))
        local suffix = "default"
        if (opts.sqgi_source.ref != "") suffix = this.sanitize_id(opts.sqgi_source.ref)
        else if (opts.sqgi_source.branch != "") suffix = this.sanitize_id(opts.sqgi_source.branch)
        return name + "-" + suffix
    }

    function sqgi_source_checkout_dir(opts) {
        if (opts.sqgi_source.dir != "") return this.abs_path(opts.sqgi_source.dir)
        return GLib.build_filenamev([this.abs_path(opts.sqgi_source.cache), this.sqgi_source_checkout_name(opts)])
    }

    function validate_sqgi_source_dir(path) {
        if (!this.path_exists(GLib.build_filenamev([path, "CMakeLists.txt"])))
            this.fail("SQGI source directory does not look like a SQGI checkout: " + path)
        return path
    }

    function ensure_sqgi_source(opts) {
        local env_dir = GLib.getenv("SQGI_SOURCE_DIR")
        if (opts.sqgi_source.dir == "" && env_dir != null && env_dir != "")
            return this.validate_sqgi_source_dir(this.abs_path(env_dir))

        local dir = this.sqgi_source_checkout_dir(opts)
        if (opts.sqgi_source.dir != "")
            return this.validate_sqgi_source_dir(dir)

        local repo = opts.sqgi_source.repo == "" ? this.default_sqgi_source_repo() : opts.sqgi_source.repo
        local branch = opts.sqgi_source.branch
        if (branch == "" && opts.sqgi_source.ref == "") {
            branch = this.git_local_default_branch(dir)
            if (branch == null || branch == "")
                branch = this.git_remote_default_branch(repo)
            if (branch == null) branch = ""
        }
        local project = {
            name = "sqgi",
            dir = dir,
            repo = repo,
            branch = branch,
            ref = opts.sqgi_source.ref,
            update = opts.sqgi_source.update,
            shallow = opts.sqgi_source.shallow,
            submodules = opts.sqgi_source.submodules,
            build = [],
            install = [],
            libraries = [],
            typelibs = [],
            files = [],
            stage = false
        }

        this.ensure_git_native_project(project, "SQGI source")
        return this.validate_sqgi_source_dir(dir)
    }

    function stage_native_projects(opts, appdir) {
        foreach (project in opts.native_projects) {
            if (this.table_get(project, "linux_package", "") != "") continue
            this.ensure_git_native_project(project, "native project " + project.name)

            local dir = project.dir
            if (!this.path_exists(dir)) this.fail("native project directory not found: " + dir)

            this.run_native_recipe(opts, project)
            local needs_source = this.command_list_contains(project.build, "SQGI_SOURCE_DIR") ||
                this.command_list_contains(project.install, "SQGI_SOURCE_DIR")
            local env = opts.target.starts_with("win-") ? "" :
                this.linux_build_env_prefix(opts, needs_source)
            foreach (command in project.build) {
                this.info("native build: " + command)
                if (typeof(command) == "table") this.run_build_hook(command, dir, "native build", this.recipe_environment(opts))
                else this.run_shell_in_dir(env + command, dir, "native build")
            }

            foreach (command in project.install) {
                this.info("native install: " + command)
                if (typeof(command) == "table") this.run_build_hook(command, dir, "native install", this.recipe_environment(opts))
                else this.run_shell_in_dir(env + command, dir, "native install")
            }

            this.report_inc(opts, "native_projects")
            if (project.stage) {
                foreach (path in project.libraries)
                    this.copy_library(opts, path, appdir, "native shared library")

                foreach (path in project.typelibs)
                    this.copy_gi_typelib(opts, path, appdir, "native GI typelib")

                foreach (spec in project.files)
                    this.copy_file_spec(opts, spec, appdir)
            }
        }
    }

    function ensure_git_native_project(project, label) {
        this.pin_source(project)
        if (project.repo == null || project.repo == "") return
        if (!this.executable_available("git")) this.fail(label + " requires git in PATH")

        local dir = project.dir
        local git_dir = GLib.build_filenamev([dir, ".git"])
        local branch = project.branch

        if (!this.path_exists(dir)) {
            branch = this.resolve_git_branch(project, label, null, true)
            this.mkdir_p(this.dirname(dir))
            local clone_cmd = ["git", "clone"]
            if (project.shallow) { clone_cmd.push("--depth"); clone_cmd.push("1") }
            if (branch != null && branch != "")
                { clone_cmd.push("--branch"); clone_cmd.push(branch) }
            clone_cmd.push(project.repo)
            clone_cmd.push(dir)
            this.info(label + " clone_cmd: " + project.repo)
            this.run_process(clone_cmd, label + " clone")
        } else if (!this.path_exists(git_dir)) {
            this.fail(label + " directory exists but is not a git checkout: " + dir)
        } else if (project.update) {
            this.info(label + " git fetch")
            this.run_process(["git", "-C", dir, "fetch", "--all", "--tags", "--prune"], label + " git fetch")
            branch = this.resolve_git_branch(project, label, dir, true)
            if (branch != null && branch != "") {
                this.info(label + " git checkout branch: " + branch)
                this.run_process(["git", "-C", dir, "checkout", branch], label + " git checkout")
                this.run_process(["git", "-C", dir, "pull", "--ff-only"], label + " git pull")
            }
        } else {
            branch = this.resolve_git_branch(project, label, dir, false)
        }

        if (project.ref != null && project.ref != "") {
            this.info(label + " git checkout ref: " + project.ref)
            this.run_process(["git", "-C", dir, "checkout", project.ref], label + " git checkout ref")
        } else if (branch != null && branch != "") {
            this.run_process(["git", "-C", dir, "checkout", branch], label + " git checkout branch")
        }

        if (project.submodules) {
            this.info(label + " git submodules")
            this.run_process(["git", "-C", dir, "submodule", "update", "--init", "--recursive"], label + " git submodules")
        }
        this.record_source(project)
    }

    function resolve_git_branch(project, label, dir, allow_remote_lookup) {
        if (project.branch == null || project.branch == "") return project.branch
        if (dir != null && this.path_exists(GLib.build_filenamev([dir, ".git"]))) {
            if (this.git_local_has_branch(dir, project.branch)) return project.branch

            local local_default_branch = this.git_local_default_branch(dir)
            if (local_default_branch != null && local_default_branch != "") {
                this.info(label + " requested branch '" + project.branch + "' was not found; using checkout default branch '" + local_default_branch + "'")
                project.branch = local_default_branch
                return local_default_branch
            }

            if (!allow_remote_lookup)
                this.fail(label + " requested branch '" + project.branch + "' was not found in local checkout " + dir)
        }

        if (!allow_remote_lookup) return project.branch
        if (this.git_remote_has_branch(project.repo, project.branch)) return project.branch

        local default_branch = this.git_remote_default_branch(project.repo)
        if (default_branch != null && default_branch != "") {
            this.info(label + " requested branch '" + project.branch + "' was not found; using remote default branch '" + default_branch + "'")
            project.branch = default_branch
            return default_branch
        }

        this.fail(label + " requested branch '" + project.branch + "' was not found in " + project.repo)
    }

    function git_local_has_branch(dir, branch) {
        if (dir == null || dir == "" || branch == null || branch == "") return false
        foreach (prefix in ["refs/heads/", "refs/remotes/origin/"])
            if (this.process_output(["git", "-C", dir, "rev-parse", "--verify", "--quiet", prefix + branch]) != null) return true
        return false
    }

    function git_local_default_branch(dir) {
        if (dir == null || dir == "") return null

        local output = this.process_output(["git", "-C", dir, "symbolic-ref", "--short", "refs/remotes/origin/HEAD"])
        if (output == null) return null

        local lines = this.split_lines(output)
        if (lines.len() == 0) return null

        local branch = lines[0]
        if (branch.starts_with("origin/"))
            branch = branch.slice("origin/".len())
        return branch
    }

    function git_remote_has_branch(repo, branch) {
        if (repo == null || repo == "" || branch == null || branch == "") return false
        return this.process_output(["git", "ls-remote", "--exit-code", "--heads", repo, branch]) != null
    }

    function git_remote_default_branch(repo) {
        if (repo == null || repo == "") return null

        local output = this.process_output(["git", "ls-remote", "--symref", repo, "HEAD"])
        if (output == null) return null

        foreach (line in this.split_lines(output)) {
            local prefix = "ref: refs/heads/"
            local suffix = "\tHEAD"
            if (line.starts_with(prefix) && line.ends_with(suffix))
                return line.slice(prefix.len(), line.len() - suffix.len())
        }
        return null
    }

    function run_windows_native_project_commands(opts, project, label) {
        if (project.windows_package != "") return
        this.ensure_git_native_project(project, label)

        local dir = project.dir
        if (!this.path_exists(dir)) this.fail(label + " directory not found: " + dir)

        this.run_native_recipe(opts, project)
        foreach (command in project.build) {
            this.info(label + " build: " + command)
            this.run_windows_shell_in_dir(opts, command, dir, label + " build")
        }

        foreach (command in project.install) {
            this.info(label + " install: " + command)
            this.run_windows_shell_in_dir(opts, command, dir, label + " install")
        }

        this.report_inc(opts, "native_projects")
    }

    function stage_windows_native_project_outputs(opts, project, windir, label) {
        if (project.windows_package != "") return
        if (!project.stage) return

        foreach (path in project.libraries)
            this.copy_windows_library(opts, path, windir, label + " shared library")

        foreach (path in project.typelibs)
            this.copy_windows_typelib(opts, path, windir, label + " GI typelib")

        foreach (spec in project.files)
            this.copy_file_spec(opts, spec, windir)
    }

    function build_windows_native_dependencies(opts) {
        foreach (project in opts.windows.native_dependencies)
            this.run_windows_native_project_commands(opts, project, "Windows native dependency " + project.name)
    }

    function stage_windows_native_dependencies(opts, windir) {
        foreach (project in opts.windows.native_dependencies)
            this.stage_windows_native_project_outputs(opts, project, windir, "Windows native dependency " + project.name)
    }

    function stage_windows_native_projects(opts, windir) {
        foreach (project in opts.windows.native_projects) {
            this.run_windows_native_project_commands(opts, project, "Windows native project " + project.name)
            this.stage_windows_native_project_outputs(opts, project, windir, "Windows native project " + project.name)
        }
    }

    function stage_extra_files(opts, appdir, staged_scripts) {
        foreach (spec in opts.files)
            this.copy_file_spec(opts, spec, appdir)

        foreach (spec in opts.includes)
            this.copy_or_compile_include_spec(opts, spec, appdir, staged_scripts)

        foreach (path in opts.libraries)
            this.copy_library(opts, path, appdir)

        foreach (path in opts.resources) {
            this.copy_to_dir(path, appdir, GLib.build_filenamev(["usr", "share", "sqgi", "app", "resources"]), "resource")
            this.report_inc(opts, "resources")
        }

        foreach (path in opts.gstreamer_plugins) {
            this.copy_gstreamer_plugin(opts, path, appdir)
        }

        foreach (path in opts.typelibs)
            this.copy_gi_typelib(opts, path, appdir)

        foreach (path in opts.gsettings_schemas)
            this.copy_gsettings_schema(opts, path, appdir)

        foreach (path in opts.gtk_data) {
            this.copy_to_dir(path, appdir, GLib.build_filenamev(["usr", "share"]), "GTK data")
            this.report_inc(opts, "gtk_data")
        }

        foreach (path in opts.gio_modules)
            this.copy_gio_module(opts, path, appdir)

        foreach (path in opts.gdk_pixbuf_loaders)
            this.copy_gdk_pixbuf_loader(opts, path, appdir)
    }

}

return { SqgiPkgStaging = SqgiPkgStaging }

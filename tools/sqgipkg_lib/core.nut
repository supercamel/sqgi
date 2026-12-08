local GLib = import("GLib")
local Gio = import("Gio")

local Host = import("provenance.nut")

class SqgiPkgCore extends Host.SqgiPkgProvenance {
    // C-PKG-01: structured diagnostics are produced before text rendering.
    machine_output = false
    diagnostics = null
    diagnostic_target = null
    authored_manifest = null
    authored_base_dir = null
    current_error_path = null
    verbose_output = false
    dependency_progress = null
    wait_guidance_time = null
    download_session = null

    function progress_time() { return GLib.get_monotonic_time() }

    function progress_message(message) {
        if (!machine_output) { error("sqgipkg: " + message + "\n"); stderr.flush() }
    }

    function print_wait_guidance() {
        local now = this.progress_time()
        if (wait_guidance_time != null && now - wait_guidance_time < 120000000) return
        wait_guidance_time = now
        this.progress_message("This build runs automatically; no intervention is needed while it is running.")
        this.progress_message("If your execution tool supports it, wait for process completion. Otherwise, check again in 120 seconds; avoid repeatedly reading the log. Silence between progress updates is normal.")
    }

    function begin_dependency_progress(label, total) {
        local dir = GLib.build_filenamev([GLib.get_user_cache_dir(), "sqgipkg", "logs"])
        this.mkdir_p(dir)
        local path = GLib.build_filenamev([dir, "dependencies-" + GLib.uuid_string_random() + ".log"])
        local stream = Gio.File.new_for_path(path).create(Gio.FileCreateFlags.private, null)
        local now = this.progress_time()
        dependency_progress = { label = label, total = total, completed = 0,
            started = now, updated = now, log_path = path, stream = stream, status = "running" }
        this.progress_message(label + ": " + total + " package(s), including cached entries. ETA unknown.")
        this.progress_message("Dependency details: " + path + " (use --verbose to also print each package)")
        this.print_wait_guidance()
        this.publish_dependency_progress()
    }

    function publish_dependency_progress() {
        if (dependency_progress == null) return
        local p = dependency_progress
        // Package counts are not a reliable time estimate: archive sizes and
        // cache hits differ. Keep ETA explicitly unknown until it is measured.
        local summary = { kind = "linux-dependencies", status = p.status,
            completed = p.completed, total = p.total, log_path = p.log_path,
            elapsed_seconds = ((this.progress_time() - p.started) / 1000000).tointeger(),
            eta_seconds = null, poll_after_seconds = p.status == "running" ? 120 : 0 }
        if ("report_dependency_progress" in this) this.report_dependency_progress(summary)
    }

    function advance_dependency_progress() {
        if (dependency_progress == null) return
        local p = dependency_progress, now = this.progress_time()
        p.completed++
        if (now - p.updated >= 60000000) {
            p.updated = now
            this.progress_message(p.label + ": " + p.completed + "/" + p.total + " packages ready; continuing automatically.")
            this.print_wait_guidance()
            this.publish_dependency_progress()
        }
    }

    function finish_dependency_progress(status) {
        if (dependency_progress == null) return
        local p = dependency_progress
        p.status = status
        try { p.stream.close(null) } catch (_) {}
        dependency_progress = null
        this.progress_message(p.label + ": " + status + " (" + p.completed + "/" + p.total + "). Dependency details: " + p.log_path)
        // Publish the terminal state without leaving suppression enabled if a
        // later phase or error handler writes a diagnostic.
        dependency_progress = p
        try { this.publish_dependency_progress() } catch (e) { dependency_progress = null; throw e }
        dependency_progress = null
    }

    function source_path(filename, data = null, path = null) {
        if (path == null) { path = []; data = authored_manifest }
        if (data == null || authored_base_dir == null) return []
        if (typeof(data) == "string") {
            local field = null
            for (local i = path.len() - 1; i >= 0; i--) if (typeof(path[i]) == "string") { field = path[i]; break }
            local input_fields = ["entry", "script", "path", "src", "from", "dir", "files", "scripts", "script_dirs",
                "includes", "resources", "libraries", "typelibs", "gstreamer_plugins", "gsettings_schemas", "gtk_data",
                "gio_modules", "gdk_pixbuf_loaders", "desktop_icon", "icon", "license", "header_image", "welcome_image"]
            if (input_fields.find(field) == null) return []
            local source = this.split_once(data, "=")[0]
            if (source != "" && GLib.canonicalize_filename(source, authored_base_dir) == filename) return path
        } else if (typeof(data) == "table" || typeof(data) == "array") {
            foreach (key, value in data) {
                local child = clone path; child.push(key)
                local found = this.source_path(filename, value, child)
                if (found.len()) return found
            }
        }
        return []
    }

    function schema_json_path(label) {
        local parts = [], token = ""
        for (local i = 0; i <= label.len(); i++) {
            local c = i == label.len() ? '.' : label[i]
            if (c == '.' || c == '[' || c == ']') {
                if (token != "" && token != "manifest") {
                    local numeric = token[0] >= '0' && token[0] <= '9'
                    parts.push(numeric ? token.tointeger() : token)
                }
                token = ""
            } else token += format("%c", c)
        }
        return parts
    }

    function diagnostic(severity, message, path = null, code = "packaging", file = null) {
        local item = { severity = severity, code = code, path = path == null ? [] : path,
            message = message }
        if (file != null) item.file <- file
        if (diagnostic_target != null) item.target <- diagnostic_target
        if (diagnostics != null) diagnostics.push(item)
        if (!machine_output) print((severity == "error" ? "ERROR: " : severity == "warning" ? "WARN: " : "OK: ") + message + "\n")
        return item
    }

    function fail(message) {
        throw "sqgipkg: " + message
    }

    function info(message) {
        if (dependency_progress != null) {
            dependency_progress.stream.write_all("sqgipkg: " + message + "\n", null)
            dependency_progress.stream.flush(null)
        }
        if (!machine_output && (dependency_progress == null || verbose_output)) {
            print("sqgipkg: " + message + "\n"); stdout.flush()
        }
    }

    function path_exists(path) {
        return Gio.File.new_for_path(path).query_exists(null)
    }

    function mkdir_p(path) {
        local rc = GLib.mkdir_with_parents(path, 493)
        if (rc != 0) this.fail("failed to create directory: " + path)
    }

    function write_file(path, contents) {
        local ok = GLib.file_set_contents(path, contents, -1)
        if (!ok) this.fail("failed to write file: " + path)
    }

    function read_file(path) {
        local data = Gio.File.new_for_path(path).load_contents(null)
        return (typeof(data) == "array") ? data[0] : data
    }

    function file_contains(path, needle) {
        try {
            return this.read_file(path).find(needle) != null
        } catch (e) {
            return false
        }
    }

    function chmod_exec(path) {
        if (this.host_windows()) return
        this.run_shell("chmod 755 " + this.shell_quote(path), "make executable: " + path)
    }

    function replace_char(value, needle, replacement) {
        return value.replace(needle, replacement)
    }

    function shell_quote(value) {
        return "'" + value.replace("'", "'\\''") + "'"
    }

    function shell_export(name, value) {
        if (value == null) value = ""
        return name + "=" + this.shell_quote(value) + "; export " + name + "; "
    }

    function run_shell(command, description) {
        local status = this.run_shell_status(command)
        if (status != 0) this.fail(description + " failed")
    }

    function run_shell_status(command) {
        if (this.host_windows())
            this.fail("POSIX shell command is not portable to Windows; use a built-in recipe or an argv build hook: " + command)
        return this.process(["/bin/sh", "-c", command]).status
    }

    function run_shell_output(command) {
        local tmp = GLib.build_filenamev([GLib.get_tmp_dir(), "sqgipkg-output-" + GLib.get_monotonic_time()])
        local status = this.run_shell_status(command + " > " + this.shell_quote(tmp) + " 2>/dev/null")
        if (status != 0 || !this.path_exists(tmp)) {
            if (this.path_exists(tmp)) remove(tmp)
            return null
        }

        local text = this.read_file(tmp)
        remove(tmp)
        return text
    }

    function optional_command_output(command) {
        local output = this.run_shell_output(command)
        return output == null ? [] : this.split_lines(output)
    }

    function run_shell_in_dir(command, dir, description) {
        local status = this.run_shell_status("cd " + this.shell_quote(dir) + " && " + command)
        if (status != 0) this.fail(description + " failed")
    }

    function contains_slash(value) {
        for (local i = 0; i < value.len(); i++) {
            if (value.slice(i, i + 1) == "/" || value.slice(i, i + 1) == "\\") return true
        }
        return false
    }

    function executable_available(path) {
        if (this.contains_slash(path)) return this.path_exists(path)
        return GLib.find_program_in_path(path) != null
    }

    function executable_path(path) {
        if (this.contains_slash(path)) return this.path_exists(path) ? path : null
        return GLib.find_program_in_path(path)
    }

    function dirname(path) {
        return GLib.path_get_dirname(path)
    }

    function basename(path) {
        return GLib.path_get_basename(path)
    }

    function strip_trailing_slashes(path) {
        local trimmed = path.rstrip("/")
        return trimmed.len() == 0 && path.len() > 0 ? "/" : trimmed
    }

    function abs_path(path) {
        if (GLib.path_is_absolute(path)) return path
        if (path.len() >= 2 && path.slice(0, 2) == "./") path = path.slice(2)
        return GLib.build_filenamev([GLib.get_current_dir(), path])
    }

    function default_appimagetool_cache_dir() {
        return GLib.build_filenamev([GLib.get_user_cache_dir(), "sqgipkg", "tools"])
    }

    function default_sqgi_source_repo() {
        return "https://github.com/supercamel/sqgi.git"
    }

    function default_sqgi_source_cache_dir() {
        return GLib.build_filenamev([GLib.get_user_cache_dir(), "sqgipkg", "sources"])
    }

    function command_list_contains(commands, needle) {
        foreach (command in commands) {
            if (sqgi.json.stringify(command).find(needle) != null) return true
        }
        return false
    }

    function machine_arch() {
        local arch = import("system").cpu.arch
        return arch == null || arch == "unknown" ? "x86_64" : arch
    }

    function appimagetool_asset_arch() {
        local arch = this.machine_arch()
        if (arch == "amd64") return "x86_64"
        if (arch == "arm64") return "aarch64"
        return arch
    }

    function normalize_appimage_arch(arch) {
        if (arch == null || arch == "") return this.appimagetool_asset_arch()
        if (arch == "amd64" || arch == "x64") return "x86_64"
        if (arch == "arm64") return "aarch64"
        return arch
    }

    function deb_arch_for_appimage_arch(arch) {
        arch = this.normalize_appimage_arch(arch)
        if (arch == "x86_64") return "amd64"
        if (arch == "aarch64") return "arm64"
        if (arch == "i386" || arch == "i686") return "i386"
        return arch
    }

    function linux_triplet_for_appimage_arch(arch) {
        arch = this.normalize_appimage_arch(arch)
        if (arch == "x86_64") return "x86_64-linux-gnu"
        if (arch == "aarch64") return "aarch64-linux-gnu"
        if (arch == "i386" || arch == "i686") return "i386-linux-gnu"
        return arch + "-linux-gnu"
    }

    function linux_arch_display_suffix(arch) {
        return this.normalize_appimage_arch(arch)
    }

    function elf_appimage_arch(path) {
        if (!this.executable_available("readelf")) return null

        local output = this.run_shell_output("LC_ALL=C readelf -h " + this.shell_quote(path))
        if (output == null) return null

        foreach (line in this.split_lines(output)) {
            if (line.find("Machine:") == null) continue
            if (line.find("AArch64") != null) return "aarch64"
            if (line.find("X86-64") != null) return "x86_64"
            if (line.find("80386") != null) return "i386"
        }

        return null
    }

    function require_elf_appimage_arch(path, expected_arch, label) {
        local expected = this.normalize_appimage_arch(expected_arch)
        local actual = this.elf_appimage_arch(path)
        if (actual == null) return

        if (actual != expected) {
            this.fail(label + " has ELF architecture " + actual +
                " but target AppImage architecture is " + expected + ": " + path)
        }
    }

    function appimagetool_download_url() {
        return "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-" +
            this.appimagetool_asset_arch() + ".AppImage"
    }

    function download_timeout_seconds() {
        local value = GLib.getenv("SQGIPKG_DOWNLOAD_TIMEOUT")
        if (value == null || value == "") return 300

        local valid = value.len() <= 10
        foreach (ch in value) if (ch < '0' || ch > '9') valid = false
        if (valid) try {
            local seconds = value.tointeger()
            if (seconds >= 0 && seconds <= 4294967295) return seconds
        } catch (e) {}

        this.fail("SQGIPKG_DOWNLOAD_TIMEOUT must be an integer between 0 and 4294967295")
    }

    function http_status_is_success(status) {
        return status >= 200 && status < 300
    }

    function download_jobs() {
        local value = GLib.getenv("SQGIPKG_DOWNLOAD_JOBS")
        if (value == null || value == "") return 6
        local valid = value.len() <= 2
        foreach (ch in value) if (ch < '0' || ch > '9') valid = false
        if (valid) {
            local count = value.tointeger()
            if (count >= 1 && count <= 32) return count
        }
        this.fail("SQGIPKG_DOWNLOAD_JOBS must be an integer between 1 and 32")
    }

    function http_session() {
        if (download_session == null) {
            local Soup = import("Soup", "3.0")
            // Session owns the connection pool. Keep it for the whole build.
            download_session = sqgi.new_object(Soup.Session, {
                "max-conns": 32, "max-conns-per-host": 32 })
            download_session.set_user_agent("sqgipkg")
        }
        download_session.timeout = this.download_timeout_seconds()
        return download_session
    }

    function check_download_length(message, total, url) {
        local Soup = import("Soup", "3.0")
        local headers = message.get_response_headers(), encoding = headers.get_one("Content-Encoding")
        if ((encoding == null || encoding == "identity") &&
                headers.get_encoding() == Soup.Encoding.content_length && total != headers.get_content_length())
            throw "incomplete response while downloading " + url
    }

    function copy_file(source, dest) {
        local in_file = Gio.File.new_for_path(source)
        local out_file = Gio.File.new_for_path(dest)
        in_file.copy(out_file, Gio.FileCopyFlags.overwrite, null, null)
        return 0
    }

    function download_url_to_file(url, dest) {
        if (url.starts_with("file://"))
            return this.copy_file(url.slice(7), dest)

        // Load the network dependency only when a network download is needed.
        local Soup = import("Soup", "3.0")
        local session = this.http_session()

        local message = Soup.Message.new("GET", url)
        message.get_request_headers().replace("Accept-Encoding", "identity")
        local in_stream = session.send(message, null)
        local status = message.get_status()
        if (!this.http_status_is_success(status)) {
            try { in_stream.close(null) } catch (_) {}
            throw "HTTP status " + status + " while downloading " + url
        }

        local out_stream = null
        try {
            out_stream = Gio.File.new_for_path(dest).replace(null, false, Gio.FileCreateFlags.none, null)
            local total = out_stream.splice(in_stream, Gio.OutputStreamSpliceFlags.none, null)
            this.check_download_length(message, total, url)
            in_stream.close(null)
            out_stream.close(null)
            return total
        } catch (e) {
            try { in_stream.close(null) } catch (_) {}
            if (out_stream != null) try { out_stream.close(null) } catch (_) {}
            throw e
        }
    }

    function download_file(url, dest, description, force = false) {
        if (!force && this.path_exists(dest)) return

        this.mkdir_p(this.dirname(dest))
        local tmp = dest + "." + GLib.uuid_string_random() + ".download"

        try {
            this.download_url_to_file(url, tmp)
            Gio.File.new_for_path(tmp).move(Gio.File.new_for_path(dest), Gio.FileCopyFlags.overwrite, null, null)
        } catch (e) {
            if (this.path_exists(tmp)) remove(tmp)
            this.fail(description + " failed: " + e)
        }
    }

    async function download_file_async(item) {
        this.mkdir_p(this.dirname(item.dest))
        local tmp = item.dest + "." + GLib.uuid_string_random() + ".download"
        local input = null, output = null
        try {
            if (item.url.starts_with("file://")) {
                this.copy_file(item.url.slice(7), tmp)
            } else {
                local Soup = import("Soup", "3.0")
                local message = Soup.Message.new("GET", item.url)
                message.get_request_headers().replace("Accept-Encoding", "identity")
                input = await this.http_session().send_async(message, GLib.PRIORITY_DEFAULT)
                if (!this.http_status_is_success(message.get_status()))
                    throw "HTTP status " + message.get_status() + " while downloading " + item.url
                output = Gio.File.new_for_path(tmp).replace(null, false, Gio.FileCreateFlags.none, null)
                local total = await output.splice_async(input, Gio.OutputStreamSpliceFlags.none, GLib.PRIORITY_DEFAULT)
                this.check_download_length(message, total, item.url)
                input.close(null); input = null
                output.close(null); output = null
            }
            if (this.table_get(item, "sha256", "") != "" && this.file_sha256(tmp) != item.sha256)
                throw "download checksum mismatch: " + item.url
            Gio.File.new_for_path(tmp).move(Gio.File.new_for_path(item.dest), Gio.FileCopyFlags.overwrite, null, null)
        } catch (e) {
            if (input != null) try { input.close(null) } catch (_) {}
            if (output != null) try { output.close(null) } catch (_) {}
            if (this.path_exists(tmp)) remove(tmp)
            throw e
        }
    }

    function download_files(items) {
        if (items.len() == 0) return
        local jobs = this.download_jobs(), pkg = this
        local state = { next = 0, failure = null, done = false }
        local loop = GLib.MainLoop.new(null, false), tasks = []
        local worker = async function() {
            while (state.failure == null && state.next < items.len()) {
                local item = items[state.next++]
                try { await pkg.download_file_async(item) }
                catch (e) { state.failure = item.description + " failed: " + e }
            }
        }
        for (local i = 0; i < jobs && i < items.len(); i++) tasks.push(worker())
        // Workers catch failures so every in-flight transfer is drained and
        // cleaned up before returning to the synchronous packaging pipeline.
        sqgi.all(tasks).then(function(_) { state.done = true; loop.quit() }).catch(function(e) {
            state.failure = e; state.done = true; loop.quit()
        })
        if (!state.done) loop.run()
        if (state.failure != null) this.fail(state.failure)
    }

    function download_latest_appimagetool(cache_dir) {
        this.mkdir_p(cache_dir)

        local tool = GLib.build_filenamev([cache_dir, "appimagetool-" + this.appimagetool_asset_arch() + ".AppImage"])
        local url = this.appimagetool_download_url()

        this.info("downloading latest appimagetool")
        this.download_file(url, tool, "downloading appimagetool", true)
        this.chmod_exec(tool)

        return tool
    }

    function resolve_appimagetool(opts) {
        if (opts.refresh_appimagetool)
            return this.download_latest_appimagetool(opts.appimagetool_cache)

        local existing = this.executable_path(opts.appimagetool)
        if (existing != null) return existing

        return this.download_latest_appimagetool(opts.appimagetool_cache)
    }

    function is_alnum_lower(ch) {
        local c = ch[0]
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
    }

    function trim_dashes(value) {
        return value.strip("-")
    }

    function split_once(value, needle) {
        local parts = value.split(needle, 2)
        return parts.len() == 2 ? parts : [value, null]
    }

    function split_lines(value) {
        return value.split_lines().filter(@(i, line) line.len() > 0)
    }

    function split_path(value) {
        if (this.host_windows()) value = value.replace("\\", "/")
        return value.split("/").filter(@(i, part) part.len() > 0)
    }

    function starts_with(value, prefix) {
        return value.starts_with(prefix)
    }

    function ends_with(value, suffix) {
        return value.ends_with(suffix)
    }

    function replace_suffix(value, suffix, replacement) {
        if (!value.ends_with(suffix)) return value
        return value.slice(0, value.len() - suffix.len()) + replacement
    }

    function append_values(list, values) {
        if (values == null) return
        if (typeof(values) == "array") list.extend(values)
        else list.push(values)
    }

    function array_copy(list) {
        return list.slice()
    }

    function array_join(a, b) {
        local out = a.slice()
        out.extend(b)
        return out
    }

    function array_contains(list, value) {
        return list.contains(value)
    }

    function join_strings(list, separator) {
        return list.join(separator)
    }

    function table_get(table, key, fallback = null) {
        if (typeof table == "table") return table.get(key, fallback)
        try {
            return table[key]
        } catch (e) {
            return fallback
        }
    }

    function new_report() {
        return {
            scripts_compiled = 0,
            scripts_copied = 0,
            script_links = 0,
            manual_files = 0,
            includes = 0,
            libraries = 0,
            native_projects = 0,
            resources = 0,
            gstreamer_plugins = 0,
            typelibs = 0,
            gsettings_schemas = 0,
            gtk_data = 0,
            gio_modules = 0,
            gdk_pixbuf_loaders = 0,
            fonts = 0,
            used_gtk = false,
            used_gst = false,
            used_gdk_pixbuf = false,
            used_soup = false,
            warnings = []
        }
    }

    function report_inc(opts, key) {
        opts.report[key] = this.table_get(opts.report, key, 0) + 1
    }

    function report_warn(opts, message) {
        opts.report.warnings.push(message)
    }

    function relative_dest(dest) {
        dest = dest.replace("\\", "/")
        if (dest.len() >= 2 && dest.slice(1, 2) == ":") this.fail("include destination must be relative: " + dest)
        if (dest.len() == 0) this.fail("empty destination in include spec")
        if (GLib.path_is_absolute(dest)) this.fail("include destination must be relative: " + dest)

        // Collapse "." and ".." segments so destinations derived from valid
        // file-relative imports (e.g. "src/ui/../util.nut") resolve to the same
        // location the runtime importer would use, instead of being rejected
        // outright. A ".." that would climb above the package root is still an
        // error, since that escapes the staging directory.
        local parts = []
        local part = ""
        for (local i = 0; i <= dest.len(); i++) {
            local end = i == dest.len()
            local ch = end ? "/" : dest.slice(i, i + 1)
            if (ch == "/") {
                if (part == "" || part == ".") {
                    // Drop empty and current-directory segments.
                } else if (part == "..") {
                    if (parts.len() == 0)
                        this.fail("include destination escapes package root: " + dest)
                    parts.pop()
                } else {
                    parts.push(part)
                }
                part = ""
            } else {
                part += ch
            }
        }

        if (parts.len() == 0) this.fail("include destination resolves to package root: " + dest)

        local normalized = parts[0]
        for (local i = 1; i < parts.len(); i++) normalized += "/" + parts[i]
        return normalized
    }

    function shell_has_matches(pattern) {
        return this.find_files(this.dirname(pattern), this.basename(pattern), 1).len() > 0
    }

    function sanitize_id(raw) {
        local lowered = raw.tolower()
        local out = ""
        local last_dash = false

        for (local i = 0; i < lowered.len(); i++) {
            local ch = lowered.slice(i, i + 1)
            if (this.is_alnum_lower(ch)) {
                out += ch
                last_dash = false
            } else if (!last_dash) {
                out += "-"
                last_dash = true
            }
        }

        out = out.strip("-")
        return (out.len() == 0) ? "sqgi-app" : out
    }

    function package_basename(raw) {
        local out = ""
        local last_dash = false

        for (local i = 0; i < raw.len(); i++) {
            local ch = raw.slice(i, i + 1)
            local c = ch[0]
            local control = c < 32 || c == 127
            local bad = ch == "/" || ch == "\\" || ch == ":" || ch == "*" ||
                ch == "?" || ch == "\"" || ch == "<" || ch == ">" || ch == "|"
            if (bad || control) {
                if (!last_dash) {
                    out += "-"
                    last_dash = true
                }
            } else {
                out += ch
                last_dash = false
            }
        }

        out = out.strip("-")
        return (out.len() == 0) ? "sqgi-app" : out
    }

}

return { SqgiPkgCore = SqgiPkgCore }

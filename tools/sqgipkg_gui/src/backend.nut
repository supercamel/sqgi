// C-PKG-06: all inspection crosses the real CLI boundary; no build imports.
local GLib = import("GLib")
local Gio = import("Gio")
local root = GLib.path_get_dirname(GLib.path_get_dirname(GLib.path_get_dirname(GLib.canonicalize_filename(__FILE__, null))))
local runtime = GLib.getenv("SQGI_GUI_RUNTIME")
runtime = GLib.find_program_in_path(runtime == null ? "sqgi" : runtime)
local cli = GLib.build_filenamev([root, "sqgipkg"])
if (!Gio.File.new_for_path(cli).query_exists(null)) cli = GLib.build_filenamev([root, "sqgipkg.nut"])
local cli3 = GLib.build_filenamev([root, "sqgipkg3"])
if (!Gio.File.new_for_path(cli3).query_exists(null)) cli3 = GLib.build_filenamev([root, "sqgipkg3.nut"])
local has_cli3 = Gio.File.new_for_path(cli3).query_exists(null)

function is_v3_text(text) {
    if (text == null || text == "") return false
    try {
        local parsed = sqgi.json.parse(text)
        return typeof(parsed) == "table" && "schema_version" in parsed && parsed.schema_version == 3
    } catch (_) { return false }
}

function command(action, path, v3 = false) {
    if (v3 && has_cli3) return ["sqgipkg3", action, "-m", path]
    return ["sqgipkg", action, "--manifest", path]
}
function build_command(path, v3 = false) {
    if (v3 && has_cli3) return [runtime, cli3, "build", "-m", path]
    return [runtime, cli, "build", "--manifest", path]
}
function printable(argv) {
    local windows = import("system").os.name.tolower().find("windows") != null
    local out = windows ? "&" : ""
    foreach (arg in argv) {
        local quoted = GLib.shell_quote(arg)
        if (windows) {
            quoted = "'"
            foreach (ch in arg) quoted += ch == 39 ? "''" : format("%c", ch)
            quoted += "'"
        }
        out += (out == "" ? "" : " ") + quoted
    }
    return out
}

class Inspection {
    child = null
    cancelled = false
    busy = false
    async function run(action, text, base_dir, refresh = false, package_target = null, manifest_path = null) {
        if (busy) throw "An inspection is already running"
        if (["check", "explain", "describe", "packages", "migrate"].find(action) == null) throw "Unsupported backend action"
        if (runtime == null) throw "Cannot locate SQGI; set SQGI_GUI_RUNTIME"
        busy = true; cancelled = false
        local temp_file = null
        try {
            local use_v3 = has_cli3 && (action == "migrate" || ((action == "check" || action == "explain") && is_v3_text(text)))
            local argv = null
            if (use_v3) {
                local target_manifest = manifest_path
                if (target_manifest == null || action != "migrate") {
                    temp_file = GLib.build_filenamev([base_dir, ".sqgipkg3-gui-inspect-" + GLib.uuid_string_random() + ".json"])
                    GLib.file_set_contents(temp_file, text)
                    target_manifest = temp_file
                }
                if (action == "migrate") {
                    argv = [runtime, cli3, "migrate", target_manifest]
                } else {
                    argv = [runtime, cli3, action, "-m", target_manifest, "--json"]
                }
            } else {
                argv = [runtime, cli, action, "--json"]
                if (action == "check" || action == "explain" || action == "packages" && text != "") foreach (arg in ["--manifest", "-", "--base-dir", base_dir]) argv.push(arg)
                if (action == "packages" && package_target != null) { argv.push("--package-target"); argv.push(package_target) }
                if (action == "packages" && refresh) argv.push("--refresh-packages")
            }
            local launcher = Gio.SubprocessLauncher.new(Gio.SubprocessFlags.stdin_pipe | Gio.SubprocessFlags.stdout_pipe | Gio.SubprocessFlags.stderr_pipe)
            launcher.set_cwd(base_dir)
            child = launcher.spawnv(argv)
            local output = await child.communicate_utf8_async(use_v3 ? "" : text, null)
            if (temp_file != null && GLib.file_test(temp_file, GLib.FileTest.exists)) {
                try { Gio.File.new_for_path(temp_file).delete(null) } catch (_) {}
                temp_file = null
            }
            if (cancelled) throw "Inspection cancelled"
            if (action == "migrate") {
                if (!child.get_successful()) throw "sqgipkg3 migrate failed: " + output[1]
                busy = false; child = null
                return { ok = true, text = output[0] }
            }
            local result = null
            try { result = sqgi.json.parse(output[0]) } catch (_) { throw "sqgipkg returned invalid inspection output: " + output[1] }
            if (!use_v3 && (!("protocol_version" in result) || result.protocol_version != 1)) throw "Unsupported sqgipkg protocol"
            if (!child.get_successful() && result.ok) throw "sqgipkg exited unsuccessfully"
            busy = false; child = null
            return result
        } catch (e) {
            if (temp_file != null && GLib.file_test(temp_file, GLib.FileTest.exists)) {
                try { Gio.File.new_for_path(temp_file).delete(null) } catch (_) {}
            }
            busy = false; child = null; throw e
        }
    }
    function cancel() { if (child != null && busy) { cancelled = true; child.force_exit() } }
}
return { Inspection = Inspection, command = command, printable = printable, build_command = build_command,
    is_v3_text = is_v3_text, has_cli3 = has_cli3 }

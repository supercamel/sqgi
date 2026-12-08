// Clean v3 project starter templates for `sqgipkg3 init`.
local GLib = import("GLib")
local M = {}

local function slug(raw) {
    local out = ""
    local lower = raw.tolower()
    for (local i = 0; i < lower.len(); i++) {
        local c = lower[i]
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out += lower.slice(i, i + 1)
    }
    return out == "" ? "myapp" : out
}

M.names <- ["minimal", "gtk4", "multiplatform", "native"]

M.generate <- function(template_name, project_dir) {
    if (!M.names.contains(template_name))
        throw "unknown template '" + template_name + "' (expected: " + M.names.join(", ") + ")"
    local dir_name = GLib.path_get_basename(project_dir)
    local app_name = dir_name == "" || dir_name == "." || dir_name == "/" ? "My App" : dir_name
    local app_id = "org.example." + slug(app_name)

    if (template_name == "minimal") {
        return {
            schema_version = 3,
            name = app_name,
            id = app_id,
            version = "0.1.0",
            entry = "main.nut"
        }
    }
    if (template_name == "gtk4") {
        return {
            schema_version = 3,
            name = app_name,
            id = app_id,
            version = "0.1.0",
            entry = "src/main.nut",
            features = ["gtk4"],
            gtk = { dark = true }
        }
    }
    if (template_name == "multiplatform") {
        return {
            schema_version = 3,
            name = app_name,
            id = app_id,
            version = "0.1.0",
            entry = "src/main.nut",
            features = ["gtk4"],
            assets = ["assets"],
            targets = {
                linux = { arches = ["x86_64", "aarch64"] },
                windows = { format = "installer" },
                android = { arches = ["arm64-v8a", "x86_64"], format = "apk", min_sdk = 31 }
            }
        }
    }
    return {
        schema_version = 3,
        name = app_name,
        id = app_id,
        version = "0.1.0",
        entry = {
            type = "native",
            project = "app",
            executable = "app"
        },
        native = [{
            name = "app",
            dir = "native",
            build_system = "meson"
        }],
        targets = {
            linux = { arches = ["x86_64"] },
            windows = { format = "dir" }
        }
    }
}

return M

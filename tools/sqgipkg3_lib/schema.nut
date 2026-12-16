// Strict v3 manifest validator. One canonical spelling per concept; zero v1/v2 synonyms.
local M = {}

local function fail(path, message) {
    throw { kind = "schema_error", path = path, message = message }
}

local function check_keys(obj, allowed, path) {
    if (typeof(obj) != "table") fail(path, "must be an object")
    foreach (k, unused in obj) {
        if (!allowed.contains(k)) fail(path.slice().extend([k]), "unknown field: " + k)
    }
}

local function check_nonempty_string(val, path) {
    if (typeof(val) != "string" || val == "") fail(path, "must be a nonempty string")
}

local function check_string_array(val, path, allowed = null, nonempty = false) {
    if (typeof(val) != "array") fail(path, "must be an array")
    if (nonempty && val.len() == 0) fail(path, "must not be empty")
    foreach (i, item in val) {
        local p = path.slice(); p.push(i)
        if (typeof(item) != "string" || item == "") fail(p, "must be a nonempty string")
        if (allowed != null && !allowed.contains(item))
            fail(p, "unsupported value '" + item + "' (expected one of: " + allowed.join(", ") + ")")
    }
}

local function check_gtk(gtk, path) {
    check_keys(gtk, ["theme", "icon_theme", "font", "dark", "backend"], path)
    foreach (k in ["theme", "icon_theme", "font", "backend"])
        if (k in gtk && typeof(gtk[k]) != "string") fail(path.slice().extend([k]), "must be a string")
    if ("dark" in gtk && typeof(gtk.dark) != "bool") fail(path.slice().extend(["dark"]), "must be a boolean")
}

local function check_asset(item, path) {
    if (typeof(item) == "string") {
        if (item == "") fail(path, "must be a nonempty string")
        return
    }
    check_keys(item, ["from", "to", "include", "exclude", "optional"], path)
    if (!("from" in item)) fail(path.slice().extend(["from"]), "required field")
    check_nonempty_string(item.from, path.slice().extend(["from"]))
    if ("to" in item) check_nonempty_string(item.to, path.slice().extend(["to"]))
    if ("include" in item) check_string_array(item.include, path.slice().extend(["include"]))
    if ("exclude" in item) check_string_array(item.exclude, path.slice().extend(["exclude"]))
    if ("optional" in item && typeof(item.optional) != "bool") fail(path.slice().extend(["optional"]), "must be a boolean")
}

local function check_native_project(proj, path) {
    check_keys(proj, ["name", "dir", "repo", "ref", "build_system", "options", "build", "install",
                      "targets", "depends_on", "platforms", "host_tools", "install_to_staging",
                      "stage", "gi", "packages"], path)
    if (!("name" in proj)) fail(path.slice().extend(["name"]), "required field")
    check_nonempty_string(proj.name, path.slice().extend(["name"]))
    if ("dir" in proj) check_nonempty_string(proj.dir, path.slice().extend(["dir"]))
    if ("repo" in proj) check_nonempty_string(proj.repo, path.slice().extend(["repo"]))
    if ("ref" in proj) check_nonempty_string(proj.ref, path.slice().extend(["ref"]))
    if ("build_system" in proj && !["meson", "cmake", "custom"].contains(proj.build_system))
        fail(path.slice().extend(["build_system"]), "must be meson, cmake or custom")
    if ("options" in proj) {
        if (typeof(proj.options) != "table") fail(path.slice().extend(["options"]), "must be an object")
        foreach (k, v in proj.options)
            if (!["string", "integer", "float", "bool"].contains(typeof(v)))
                fail(path.slice().extend(["options", k]), "must be scalar")
    }
    foreach (k in ["build", "install", "targets", "depends_on", "host_tools"])
        if (k in proj) check_string_array(proj[k], path.slice().extend([k]))
    if ("platforms" in proj)
        check_string_array(proj.platforms, path.slice().extend(["platforms"]), ["linux", "windows", "android"], true)
    if ("install_to_staging" in proj && typeof(proj.install_to_staging) != "bool")
        fail(path.slice().extend(["install_to_staging"]), "must be a boolean")
    if ("stage" in proj && typeof(proj.stage) != "bool") fail(path.slice().extend(["stage"]), "must be a boolean")
    if ("gi" in proj) {
        local gp = path.slice().extend(["gi"])
        check_keys(proj.gi, ["namespace", "version", "library", "strategy"], gp)
        foreach (k in ["namespace", "version", "library"]) {
            if (!(k in proj.gi)) fail(gp.slice().extend([k]), "required field")
            check_nonempty_string(proj.gi[k], gp.slice().extend([k]))
        }
        if ("strategy" in proj.gi && !["auto", "host", "target"].contains(proj.gi.strategy))
            fail(gp.slice().extend(["strategy"]), "must be auto, host or target")
    }
    if ("packages" in proj) {
        local pp = path.slice().extend(["packages"])
        check_keys(proj.packages, ["linux", "windows", "android"], pp)
        foreach (os, pkg in proj.packages) check_nonempty_string(pkg, pp.slice().extend([os]))
    }
}

M.validate <- function(manifest) {
    if (typeof(manifest) != "table") fail([], "must be an object")
    if (!("schema_version" in manifest) || manifest.schema_version != 3)
        fail(["schema_version"], "sqgipkg3 requires schema_version: 3 (run 'sqgipkg3 migrate' to upgrade v1/v2 manifests)")
    check_keys(manifest, ["$schema", "schema_version", "name", "id", "version", "icon",
                          "entry", "source_root", "modules", "assets", "features", "gtk", "runtime",
                          "native", "targets"], [])
    foreach (k in ["name", "id", "entry"])
        if (!(k in manifest)) fail([k], "required field")
    check_nonempty_string(manifest.name, ["name"])
    check_nonempty_string(manifest.id, ["id"])
    if (!regexp("^[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_\\-]*)+$").match(manifest.id))
        fail(["id"], "must be reverse-DNS (e.g. org.example.myapp)")
    if ("version" in manifest) {
        check_nonempty_string(manifest.version, ["version"])
        if (!regexp("^[0-9A-Za-z][0-9A-Za-z._+\\-]*$").match(manifest.version))
            fail(["version"], "invalid version string")
    }
    if ("icon" in manifest) check_nonempty_string(manifest.icon, ["icon"])
    if ("source_root" in manifest) check_nonempty_string(manifest.source_root, ["source_root"])

    if (typeof(manifest.entry) == "string") {
        check_nonempty_string(manifest.entry, ["entry"])
    } else if (typeof(manifest.entry) == "table") {
        check_keys(manifest.entry, ["type", "project", "executable", "android"], ["entry"])
        if (manifest.entry.get("type", null) != "native") fail(["entry", "type"], "must be 'native'")
        foreach (k in ["project", "executable"]) {
            if (!(k in manifest.entry)) fail(["entry", k], "required field")
            check_nonempty_string(manifest.entry[k], ["entry", k])
        }
        if ("android" in manifest.entry) {
            check_keys(manifest.entry.android, ["library", "symbol", "shutdown"], ["entry", "android"])
            foreach (k in ["library", "symbol"]) {
                if (!(k in manifest.entry.android)) fail(["entry", "android", k], "required field")
                check_nonempty_string(manifest.entry.android[k], ["entry", "android", k])
            }
            if ("shutdown" in manifest.entry.android)
                check_nonempty_string(manifest.entry.android.shutdown, ["entry", "android", "shutdown"])
        }
    } else {
        fail(["entry"], "must be a script path string or native entry object")
    }

    if ("modules" in manifest) {
        check_string_array(manifest.modules, ["modules"])
        local names = {}
        foreach (i, name in manifest.modules) {
            if (!regexp("^[A-Za-z][A-Za-z0-9_\\-]*$").match(name))
                fail(["modules", i], "expected an installed module name")
            if (name.tolower() in names) fail(["modules", i], "duplicate module")
            names[name.tolower()] <- true
        }
    }

    if ("assets" in manifest) {
        if (typeof(manifest.assets) != "array") fail(["assets"], "must be an array")
        foreach (i, item in manifest.assets) check_asset(item, ["assets", i])
    }
    if ("features" in manifest)
        check_string_array(manifest.features, ["features"], ["gtk4", "adwaita", "svg", "gee", "gtksourceview5", "gstreamer", "gdk-pixbuf", "soup3"])
    if ("gtk" in manifest) check_gtk(manifest.gtk, ["gtk"])
    if ("runtime" in manifest) {
        check_keys(manifest.runtime, ["source", "sqgi", "jit"], ["runtime"])
        if ("source" in manifest.runtime) check_nonempty_string(manifest.runtime.source, ["runtime", "source"])
        if ("sqgi" in manifest.runtime) check_nonempty_string(manifest.runtime.sqgi, ["runtime", "sqgi"])
        if ("jit" in manifest.runtime && typeof(manifest.runtime.jit) != "bool")
            fail(["runtime", "jit"], "must be a boolean")
    }
    if ("native" in manifest) {
        if (typeof(manifest.native) != "array") fail(["native"], "must be an array")
        foreach (i, proj in manifest.native) check_native_project(proj, ["native", i])
    }
    if ("targets" in manifest) {
        check_keys(manifest.targets, ["linux", "windows", "android"], ["targets"])
        if ("linux" in manifest.targets) {
            local lt = manifest.targets.linux
            check_keys(lt, ["arches", "baseline", "packages", "build_packages", "deb_packages", "desktop"], ["targets", "linux"])
            if ("arches" in lt) check_string_array(lt.arches, ["targets", "linux", "arches"], ["x86_64", "aarch64"], true)
            if ("baseline" in lt && !["ubuntu-22.04", "ubuntu-24.04"].contains(lt.baseline))
                fail(["targets", "linux", "baseline"], "must be ubuntu-22.04 or ubuntu-24.04")
            if ("packages" in lt) check_string_array(lt.packages, ["targets", "linux", "packages"])
            if ("build_packages" in lt) check_string_array(lt.build_packages, ["targets", "linux", "build_packages"])
            if ("deb_packages" in lt) check_string_array(lt.deb_packages, ["targets", "linux", "deb_packages"])
            if ("desktop" in lt) {
                local dp = ["targets", "linux", "desktop"]
                check_keys(lt.desktop, ["comment", "categories", "terminal"], dp)
                if ("comment" in lt.desktop && typeof(lt.desktop.comment) != "string")
                    fail(dp.slice().extend(["comment"]), "must be a string")
                if ("categories" in lt.desktop) check_string_array(lt.desktop.categories, dp.slice().extend(["categories"]))
                if ("terminal" in lt.desktop && typeof(lt.desktop.terminal) != "bool")
                    fail(dp.slice().extend(["terminal"]), "must be a boolean")
            }
        }
        if ("windows" in manifest.targets) {
            local wt = manifest.targets.windows
            check_keys(wt, ["format", "console", "packages", "gtk", "fonts", "installer"], ["targets", "windows"])
            if ("format" in wt && !["installer", "dir"].contains(wt.format))
                fail(["targets", "windows", "format"], "must be installer or dir")
            if ("console" in wt && typeof(wt.console) != "bool")
                fail(["targets", "windows", "console"], "must be a boolean")
            if ("packages" in wt) check_string_array(wt.packages, ["targets", "windows", "packages"])
            if ("gtk" in wt) check_gtk(wt.gtk, ["targets", "windows", "gtk"])
            if ("fonts" in wt) {
                if (typeof(wt.fonts) != "array") fail(["targets", "windows", "fonts"], "must be an array")
                foreach (i, f in wt.fonts) {
                    local fp = ["targets", "windows", "fonts", i]
                    check_keys(f, ["from", "name"], fp)
                    foreach (k in ["from", "name"]) {
                        if (!(k in f)) fail(fp.slice().extend([k]), "required field")
                        check_nonempty_string(f[k], fp.slice().extend([k]))
                    }
                }
            }
            if ("installer" in wt) {
                local ip = ["targets", "windows", "installer"]
                check_keys(wt.installer, ["name", "install_dir", "license", "icon", "header", "welcome",
                                          "desktop_shortcut", "start_menu_shortcut", "start_menu_folder",
                                          "autostart", "side_by_side"], ip)
                foreach (k in ["name", "install_dir", "license", "icon", "header", "welcome", "start_menu_folder"])
                    if (k in wt.installer) check_nonempty_string(wt.installer[k], ip.slice().extend([k]))
                foreach (k in ["desktop_shortcut", "start_menu_shortcut", "autostart", "side_by_side"])
                    if (k in wt.installer && typeof(wt.installer[k]) != "bool")
                        fail(ip.slice().extend([k]), "must be a boolean")
            }
        }
        if ("android" in manifest.targets) {
            local at = manifest.targets.android
            check_keys(at, ["arches", "format", "min_sdk", "version_code", "sdk", "namespaces", "packages", "permissions", "compiler"], ["targets", "android"])
            if ("arches" in at) check_string_array(at.arches, ["targets", "android", "arches"], ["arm64-v8a", "x86_64"], true)
            if ("format" in at && !["apk", "aab"].contains(at.format))
                fail(["targets", "android", "format"], "must be apk or aab")
            if ("min_sdk" in at && (typeof(at.min_sdk) != "integer" || at.min_sdk < 24 || at.min_sdk > 35))
                fail(["targets", "android", "min_sdk"], "must be an integer between 24 and 35")
            if ("version_code" in at && (typeof(at.version_code) != "integer" || at.version_code < 1))
                fail(["targets", "android", "version_code"], "must be an integer >= 1")
            if ("sdk" in at) check_nonempty_string(at.sdk, ["targets", "android", "sdk"])
            if ("namespaces" in at) check_string_array(at.namespaces, ["targets", "android", "namespaces"])
            if ("packages" in at) check_string_array(at.packages, ["targets", "android", "packages"])
            if ("permissions" in at) check_string_array(at.permissions, ["targets", "android", "permissions"])
            if ("compiler" in at && !["none", "native", "llvm"].contains(at.compiler))
                fail(["targets", "android", "compiler"], "must be none, native or llvm (deprecated)")
        }
    }
    return true
}

return M

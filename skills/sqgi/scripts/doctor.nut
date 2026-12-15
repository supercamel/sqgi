// Explicit probes only. No network access or persistent database.
local GLib = import("GLib"), paths = import("system").paths
local report = {ok = true, executable = paths.executable, modules = paths.modules,
    tools = {}, probes = {}, errors = []}
foreach (name in ["sqgicheck", "sqgipkg3", "squeeze"])
    report.tools[name] <- GLib.find_program_in_path(name)

local function probe(name, run) {
    if (name in report.probes) return
    try {
        local result = run()
        if (result == false || result == null) throw "Probe failed"
        report.probes[name] <- result
    }
    catch (e) {
        report.ok = false
        report.probes[name] <- false
        report.errors.append({probe = name, message = e.tostring()})
    }
}
local function worker() {
    local sql = import("sqsql.nut")
    local loop = GLib.MainLoop.new(null, false)
    local error = null, result = null
    local alarm = null
    alarm = sqgi.timeout_add(10000, function() {
        alarm = null
        error = "SQLite worker timed out"
        loop.quit()
        return false
    })
    sql.withConnectionAsync({driver = "sqlite"}, @(db) db.scalar("SELECT ?", [42]))
        .then(function(value) { result = value; loop.quit() })
        .catch(function(e) { error = e; loop.quit() })
    loop.run()
    if (alarm != null) sqgi.source_remove(alarm)
    if (error != null) throw error
    if (result != 42) throw "Unexpected SQLite worker result"
    return true
}
probe("gio", function() { local Gio = import("Gio"); return Gio.File.new_for_path(".") != null })
foreach (arg in vargv) {
    switch (arg) {
        case "--gtk":
            probe("gtk", function() { local Gtk = import("Gtk", "4.0"); return Gtk.get_major_version() })
            break
        case "--squeeze":
            probe("squeeze", function() { local S = import("squeeze.nut"); S.loopback({}); return true })
            break
        case "--sqlite":
            probe("sqlite", function() {
                local sql = import("sqsql.nut")
                return sql.withConnection({driver = "sqlite"}, function(db) {
                    if (db.scalar("SELECT ?", [42]) != 42) throw "Unexpected SQLite result"
                    return db.scalar("SELECT sqlite_version()")
                })
            })
            break
        case "--worker":
            probe("worker", worker)
            break
        default:
            report.ok = false
            report.errors.append({probe = "arguments", message = "Unknown option " + arg})
    }
}
print(sqgi.json.stringify(report) + "\n")
if (!report.ok) throw "SQGI environment check failed"

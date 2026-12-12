// Loading is identical for the correctness, warmup and persistent runners.
// Do not call any kernels here. The warmup runner needs a cold first call.
local GLib = import("GLib", "2.0")
return function(root, only_case, kernel_set = "all") {
    local raw = GLib.file_get_contents(root + "/manifest.json")
    local manifest = sqgi.json.parse(typeof raw == "array" ? raw[1] : raw)
    local groups = "sets" in manifest && kernel_set in manifest.sets ? manifest.sets[kernel_set] : [kernel_set]
    local selected = []
    local models = {}
    foreach (c in manifest.cases) {
        if (only_case != "" && only_case != c.name) continue
        local group = "group" in c ? c.group : "core"
        if (kernel_set != "all" && groups.find(group) == null) continue
        if ("shared_model" in c && !(c.shared_model in models)) {
            local model = c.shared_model
            dofile(root + "/../cases/" + model + "/" + model + ".nut")
            models[model] <- true
        }
        dofile(root + "/cases/" + c.name + "/" + c.name + ".nut")
        selected.append(c)
    }
    if (!selected.len()) throw "no matching benchmark in " + kernel_set + ": " + only_case
    return selected
}

// Clean CLI parser for sqgipkg3 (~16 flags total, zero duplicate aliases).
local M = {}

local COMMANDS = [
    "build", "check", "explain", "init", "clean", "migrate",
    "setup", "emulator", "preview", "deploy", "watch", "sync",
    "install", "run", "logs", "reset", "packages"
]

local ANDROID_DEV_COMMANDS = [
    "deploy", "watch", "sync", "install", "run", "logs", "reset"
]

// Flag specs: { type = "bool" | "string", short = "x" | null, commands = null | [...] }
local FLAGS = {
    manifest        = { type = "string", short = "m" },
    platform        = { type = "string", short = "p" },
    arch            = { type = "string", short = "a" },
    output          = { type = "string", short = "o" },
    release         = { type = "bool",   short = null },
    serial          = { type = "string", short = null },
    offline         = { type = "bool",   short = null },
    refresh         = { type = "bool",   short = null },
    locked          = { type = "bool",   short = null },
    ["write-lock"]  = { type = "bool",   short = null },
    json            = { type = "bool",   short = null },
    verbose         = { type = "bool",   short = "v" },
    ["keep-staging"] = { type = "bool",  short = null },
    // Command-specific flags
    check           = { type = "bool",   short = null, commands = ["setup"] },
    emulator        = { type = "bool",   short = null, commands = ["setup"] },
    ["accept-licenses"] = { type = "bool", short = null, commands = ["setup"] },
    native          = { type = "bool",   short = null, commands = ["setup"] },
    headless        = { type = "bool",   short = null, commands = ["emulator"] },
    stop            = { type = "bool",   short = null, commands = ["emulator"] },
    port            = { type = "string", short = null, commands = ["emulator"] },
    gpu             = { type = "string", short = null, commands = ["emulator"] },
    ["logs-once"]   = { type = "bool",   short = null, commands = ["logs"] },
    artifact        = { type = "string", short = null, commands = ["install"] },
    write           = { type = "bool",   short = null, commands = ["migrate"] },
}

local SHORT_MAP = {}
foreach (name, spec in FLAGS) {
    if (spec.short != null) SHORT_MAP[spec.short] <- name
}

M.ANDROID_DEV_COMMANDS <- ANDROID_DEV_COMMANDS

M.help <- function() {
    return "Usage: sqgipkg3 [COMMAND] [options]\n\n" +
        "Commands:\n" +
        "  build                  Build package(s) (default when no command is given)\n" +
        "  check                  Validate manifest and host prerequisites\n" +
        "  explain                Show resolved build configuration (--json supported)\n" +
        "  init [template]        Create a v3 sqgipkg.json (minimal, gtk4, multiplatform, native)\n" +
        "  clean                  Remove project build and dist directories\n" +
        "  migrate [file]         Convert a v1/v2 sqgipkg.json to v3 (--write to save)\n" +
        "  packages               List Ooblerg catalog packages as JSON\n" +
        "  preview                Run app on desktop with isolated XDG data dirs\n" +
        "  setup                  Check/install Android toolchain (--check, --emulator, --accept-licenses)\n" +
        "  emulator               Start/stop shared Android emulator (--headless, --stop)\n" +
        "  deploy / watch / sync  Build, install, and live-sync on Android\n" +
        "  install / run / logs / reset  Android device lifecycle commands\n\n" +
        "Options:\n" +
        "  -m, --manifest FILE    Manifest path (default: sqgipkg.json)\n" +
        "  -p, --platform OS      Target platform: linux, windows, or android\n" +
        "  -a, --arch ARCH        Target arch / ABI (e.g. x86_64, aarch64, arm64-v8a)\n" +
        "  -o, --output DIR       Output directory\n" +
        "  --release              Build Android release variant (default: debug)\n" +
        "  --serial SERIAL        Android emulator or device serial\n" +
        "  --offline              Use cached packages only (no network downloads)\n" +
        "  --refresh              Refresh cached package catalogs\n" +
        "  --locked / --write-lock  Verify or write sqgipkg.lock\n" +
        "  --json                 Machine-readable JSON output\n" +
        "  -v, --verbose          Verbose dependency and build logs\n" +
        "  --keep-staging         Keep intermediate staging directory\n\n" +
        "Examples:\n" +
        "  sqgipkg3 init gtk4\n" +
        "  sqgipkg3 check\n" +
        "  sqgipkg3 build --platform windows\n" +
        "  sqgipkg3 deploy\n"
}

M.parse <- function(args) {
    local command = "build"
    local start = 0
    if (args.len() > 0 && (args[0] == "-h" || args[0] == "--help" || args[0] == "help"))
        return { help = true }

    if (args.len() > 0 && !args[0].starts_with("-")) {
        if (COMMANDS.contains(args[0])) {
            command = args[0]
            start = 1
        }
    }

    local flags = {}
    local positional = []
    local stop_flags = false
    for (local i = start; i < args.len(); i++) {
        local arg = args[i]
        if (stop_flags || arg == "-" || !arg.starts_with("-")) {
            positional.push(arg)
            continue
        }
        if (arg == "--") { stop_flags = true; continue }
        if (arg == "-h" || arg == "--help") return { help = true }

        local name = null
        local value = null
        if (arg.starts_with("--")) {
            local parts = arg.slice(2).split("=", 2)
            name = parts[0]
            if (parts.len() == 2) value = parts[1]
        } else {
            local sh = arg.slice(1, 2)
            if (sh in SHORT_MAP) name = SHORT_MAP[sh]
            if (arg.len() > 2) {
                value = arg.slice(2)
                if (value.starts_with("=")) value = value.slice(1)
            }
        }
        if (name == null || !(name in FLAGS)) throw "unknown option: " + arg
        local spec = FLAGS[name]
        if ("commands" in spec && !spec.commands.contains(command))
            throw "--" + name + " is only valid for: " + spec.commands.join(", ")

        if (spec.type == "bool") {
            if (value != null) throw "--" + name + " does not take a value"
            flags[name] <- true
        } else {
            if (value == null) {
                if (++i >= args.len()) throw "--" + name + " requires a value"
                value = args[i]
            }
            flags[name] <- value
        }
    }

    if ("platform" in flags && !["linux", "windows", "android"].contains(flags.platform))
        throw "--platform must be linux, windows, or android"

    return {
        help = false,
        command = command,
        flags = flags,
        positional = positional
    }
}

return M

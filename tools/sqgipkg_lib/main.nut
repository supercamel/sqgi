local GLib = import("GLib")
local Base = import("protocol.nut")
local AndroidSetup = import("android/setup.nut"), AndroidEmulator = import("android/emulator.nut")

class SqgiPkg extends Base.SqgiPkgProtocol {
    option_entries = null
    long_options = null
    short_options = null

    constructor(args = null) {
        this.option_entries = []
        this.long_options = {}
        this.short_options = {}

        this.add_option("platform", 0, GLib.OptionArg.string, "Target platform: linux, windows or android", "OS")
        this.add_option("arch", 0, GLib.OptionArg.string, "Target architecture or Android ABI", "ARCH")
        this.add_option("migrate-android", 0, GLib.OptionArg.none, "Convert legacy sqgi.json to a new sqgipkg manifest without changing sources", null)
        this.add_option("from-sqgi", 0, GLib.OptionArg.string, "Legacy sqgi.json input for migrate (default: sqgi.json)", "FILE")
        this.add_option("android-sdk", 0, GLib.OptionArg.string, "Exported Android dependency SDK directory", "DIR")
        this.add_option("android-ndk", 0, GLib.OptionArg.string, "Pinned Android NDK directory", "DIR")
        this.add_option("android-repository", 0, GLib.OptionArg.string, "Ooblerg origin containing Android SDK releases", "URL")
        this.add_option("no-android-download", 0, GLib.OptionArg.none, "Use cached Android packages and offline Gradle dependencies", null)
        this.add_option("refresh-android-packages", 0, GLib.OptionArg.none, "Refresh the Android SDK catalog", null)
        this.add_option("android-runner", 0, GLib.OptionArg.string, "Android GI runner: auto, qemu or adb", "RUNNER")
        this.add_option("android-inspection", 0, GLib.OptionArg.string, "Prepared per-ABI Android inspection runtime", "DIR")
        this.add_option("android-serial", 0, GLib.OptionArg.string, "ADB device serial for deployment and target GI execution", "SERIAL")
        this.add_option("serial", 0, GLib.OptionArg.string, "Alias for --android-serial", "SERIAL")
        this.add_option("command", 0, GLib.OptionArg.string, "Action: setup, emulator, preview, install, deploy, run, logs, sync, watch, reset", "ACTION")
        this.add_option("check", 0, GLib.OptionArg.none, "With setup: inspect host tools without downloading or changing files", null)
        this.add_option("emulator", 0, GLib.OptionArg.none, "With setup: prepare/check the pinned Android 16 emulator", null)
        this.add_option("native-tools", 0, GLib.OptionArg.none, "With setup: install the pinned NDK and check native-module build tools (x86_64)", null)
        this.add_option("accept-licenses", 0, GLib.OptionArg.none, "With setup: accept Google's Android SDK terms for requested downloads", null)
        this.add_option("android-sdk-root", 0, GLib.OptionArg.string, "With setup: Google Android SDK location (distinct from --android-sdk)", "DIR")
        this.add_option("java-home", 0, GLib.OptionArg.string, "With setup: full JDK 17/21 directory, saved for subsequent builds", "DIR")
        this.add_option("headless", 0, GLib.OptionArg.none, "With emulator: run without a desktop window", null)
        this.add_option("gpu", 0, GLib.OptionArg.string, "With emulator: graphics mode (default: auto; host uses the GPU)", "MODE")
        this.add_option("port", 0, GLib.OptionArg.string, "With emulator: even emulator port (default: 5564)", "PORT")
        this.add_option("stop", 0, GLib.OptionArg.none, "With emulator: stop only the selected SQGI-managed emulator", null)
        this.add_option("logs-once", 0, GLib.OptionArg.none, "Print current application logs and exit", null)
        this.add_option("artifact", 0, GLib.OptionArg.string, "APK or AAB to install instead of the current output path", "FILE")
        this.add_option("android-variant", 0, GLib.OptionArg.string, "Android debug or externally signed release build", "VARIANT")

        this.add_option("build-result", 0, GLib.OptionArg.string, "Write versioned build outputs to a new JSON file", "FILE")
        this.add_option("verbose", 'v', GLib.OptionArg.none, "Also print per-package dependency details (always retained in a log)", null)
        this.add_option("json", 0, GLib.OptionArg.none, "Versioned JSON inspection output", null)
        this.add_option("packages", 0, GLib.OptionArg.none, "Browse Ooblerg package metadata (may fetch catalog)", null)
        this.add_option("package-target", 0, GLib.OptionArg.string, "Ooblerg catalog target triplet (defaults to Windows x86_64)", "TARGET")
        this.add_option("refresh-packages", 0, GLib.OptionArg.none, "Refresh Ooblerg catalog metadata", null)
        this.add_option("describe", 0, GLib.OptionArg.none, "Describe packaging capabilities and editor schema", null)
        this.add_option("base-dir", 0, GLib.OptionArg.string, "Project directory for stdin inspection", "DIR")
        this.add_option("name", 'n', GLib.OptionArg.string,
            "Application name shown to users", "NAME")
        this.add_option("manifest", 'm', GLib.OptionArg.string,
            "Distribution manifest JSON file", "FILE")
        this.add_option("target", 't', GLib.OptionArg.string,
            "Package target: appimage, appimage-all, linux-sysroot, win-dir, win-nsis, win-sysroot, android-apk, android-aab, all", "TARGET")
        this.add_option("build-dir", 0, GLib.OptionArg.string,
            "SQGI build directory", "DIR")
        this.add_option("output", 'o', GLib.OptionArg.string,
            "Output directory", "DIR")
        this.add_option("clean", 0, GLib.OptionArg.none,
            "Remove project-local sqgipkg build and distribution directories", null)
        this.add_option("appimagetool", 0, GLib.OptionArg.string,
            "appimagetool executable", "PATH")
        this.add_option("appimagetool-cache", 0, GLib.OptionArg.string,
            "Directory used for downloaded appimagetool", "DIR")
        this.add_option("sqgi-source", 0, GLib.OptionArg.string,
            "SQGI source checkout directory used by build commands", "DIR")
        this.add_option("sqgi-source-dir", 0, GLib.OptionArg.string,
            "Alias for --sqgi-source", "DIR")
        this.add_option("sqgi-source-repo", 0, GLib.OptionArg.string,
            "Git repository used when SQGI sources must be cloned", "URL")
        this.add_option("sqgi-source-branch", 0, GLib.OptionArg.string,
            "SQGI source branch to clone or update", "BRANCH")
        this.add_option("sqgi-source-ref", 0, GLib.OptionArg.string,
            "SQGI source tag, commit, or ref to checkout", "REF")
        this.add_option("sqgi-source-cache", 0, GLib.OptionArg.string,
            "Cache directory for cloned SQGI source checkouts", "DIR")
        this.add_option("refresh-appimagetool", 0, GLib.OptionArg.none,
            "Download the latest appimagetool before building", null)
        this.add_option("appimage-arch", 0, GLib.OptionArg.string,
            "Target AppImage architecture, e.g. x86_64 or aarch64", "ARCH")
        this.add_option("linux-arch", 0, GLib.OptionArg.string_array,
            "Add a Linux AppImage architecture for --target all", "ARCH")
        this.add_option("linux-deb-package", 0, GLib.OptionArg.string_array,
            "Copy runtime files from a Debian/Ubuntu package", "PACKAGE")
        this.add_option("linux-package", 0, GLib.OptionArg.string_array,
            "Alias for --linux-deb-package", "PACKAGE")
        this.add_option("linux-sysroot", 0, GLib.OptionArg.string,
            "Linux target sysroot used to resolve cross-architecture libraries", "DIR")
        this.add_option("linux-deb-download", 0, GLib.OptionArg.none,
            "Download Debian/Ubuntu packages into a private Linux sysroot", null)
        this.add_option("linux-deb-package-cache", 0, GLib.OptionArg.string,
            "Download cache for Debian/Ubuntu package archives", "DIR")
        this.add_option("linux-deb-sysroot-cache", 0, GLib.OptionArg.string,
            "Cache directory for reusable extracted Debian/Ubuntu Linux sysroots", "DIR")
        this.add_option("linux-deb-suite", 0, GLib.OptionArg.string,
            "Ubuntu suite codename to download packages from, e.g. noble for 24.04; defaults to host suite", "SUITE")
        this.add_option("refresh-linux-deb-packages", 0, GLib.OptionArg.none,
            "Refresh cached Debian/Ubuntu package archives", null)
        this.add_option("no-linux-deb-download", 0, GLib.OptionArg.none,
            "Do not download missing Debian/Ubuntu packages", null)
        this.add_option("linux-download-packages", 0, GLib.OptionArg.none,
            "Alias for --linux-deb-download", null)
        this.add_option("linux-package-cache", 0, GLib.OptionArg.string,
            "Alias for --linux-deb-package-cache", "DIR")
        this.add_option("linux-sysroot-cache", 0, GLib.OptionArg.string,
            "Alias for --linux-deb-sysroot-cache", "DIR")
        this.add_option("refresh-linux-packages", 0, GLib.OptionArg.none,
            "Alias for --refresh-linux-deb-packages", null)
        this.add_option("no-linux-download", 0, GLib.OptionArg.none,
            "Alias for --no-linux-deb-download", null)
        this.add_option("linux-library-dir", 0, GLib.OptionArg.string_array,
            "Additional Linux target library search directory", "DIR")
        this.add_option("no-linux-deps", 0, GLib.OptionArg.none,
            "Do not recursively copy Linux ELF shared-library dependencies", null)
        this.add_option("keep-appdir", 0, GLib.OptionArg.none,
            "Keep the staged AppDir after building", null)
        this.add_option("doctor", 0, GLib.OptionArg.none,
            "Check manifest paths, script compilation, and portability hints", null)
        this.add_option("smoke-test", 0, GLib.OptionArg.string,
            "Run the built AppImage with ARGS after packaging", "ARGS")
        this.add_option("smoke-test-isolated", 0, GLib.OptionArg.none,
            "Run smoke test with host GStreamer plugin discovery disabled", null)
        this.add_option("init", 0, GLib.OptionArg.string,
            "Write a starter manifest: simple, gtk4, gtk4-gstreamer, native-gobject, native-vala, native-application, android-gtk4", "TEMPLATE")
        this.add_option("no-compile-scripts", 0, GLib.OptionArg.none,
            "Removed: packages require compiled Squirrel bytecode", null)
        this.add_option("script", 0, GLib.OptionArg.string_array,
            "Add a project .nut script or PATH=DEST script module", "SPEC")
        this.add_option("script-dir", 0, GLib.OptionArg.string_array,
            "Recursively add .nut scripts from a project directory", "DIR")
        this.add_option("app-id", 0, GLib.OptionArg.string,
            "Desktop application id for AppImage metadata, e.g. org.example.App", "ID")
        this.add_option("file", 0, GLib.OptionArg.string_array,
            "Copy PATH=DEST into the AppDir without special handling", "SPEC")
        this.add_option("library", 0, GLib.OptionArg.string_array,
            "Copy shared library file or directory into usr/lib", "PATH")
        this.add_option("include", 0, GLib.OptionArg.string_array,
            "Copy PATH or PATH=DEST into the AppDir", "SPEC")
        this.add_option("resource", 0, GLib.OptionArg.string_array,
            "Copy project resource into usr/share/sqgi/app/resources", "PATH")
        this.add_option("gstreamer-plugin", 0, GLib.OptionArg.string_array,
            "Copy GStreamer plugin file or directory into usr/lib/gstreamer-1.0", "PATH")
        this.add_option("typelib", 0, GLib.OptionArg.string_array,
            "Copy GI typelib file or directory into usr/lib/girepository-1.0", "PATH")
        this.add_option("gsettings-schema", 0, GLib.OptionArg.string_array,
            "Copy GSettings schema file or directory into usr/share/glib-2.0/schemas", "PATH")
        this.add_option("gtk-data", 0, GLib.OptionArg.string_array,
            "Copy GTK/icon/theme data into usr/share", "PATH")
        this.add_option("gio-module", 0, GLib.OptionArg.string_array,
            "Copy GIO module file or directory into usr/lib/gio/modules", "PATH")
        this.add_option("gdk-pixbuf-loader", 0, GLib.OptionArg.string_array,
            "Copy gdk-pixbuf loader file or directory into usr/lib/gdk-pixbuf-2.0/2.10.0/loaders", "PATH")
        this.add_option("gtk-theme", 0, GLib.OptionArg.string,
            "Set GTK_THEME and generate bundled GTK settings.ini", "NAME")
        this.add_option("gtk-icon-theme", 0, GLib.OptionArg.string,
            "Set gtk-icon-theme-name in bundled GTK settings.ini", "NAME")
        this.add_option("gtk-font-name", 0, GLib.OptionArg.string,
            "Set gtk-font-name in bundled GTK settings.ini", "NAME")
        this.add_option("gtk-prefer-dark", 0, GLib.OptionArg.none,
            "Set gtk-application-prefer-dark-theme=true in bundled GTK settings.ini", null)
        this.add_option("gdk-backend", 0, GLib.OptionArg.string,
            "Set GDK_BACKEND in launchers", "BACKEND")
        this.add_option("desktop-icon", 0, GLib.OptionArg.string,
            "Image file used for the AppImage desktop icon", "PATH")
        this.add_option("desktop-categories", 0, GLib.OptionArg.string,
            "Semicolon-separated desktop categories for the AppImage .desktop file", "LIST")
        this.add_option("desktop-terminal", 0, GLib.OptionArg.none,
            "Set Terminal=true in the AppImage .desktop file", null)
        this.add_option("desktop-no-terminal", 0, GLib.OptionArg.none,
            "Set Terminal=false in the AppImage .desktop file", null)
        this.add_option("windows-sysroot", 0, GLib.OptionArg.string,
            "Owned Ooblerg sysroot used for Windows packaging", "DIR")
        this.add_option("windows-build-package", 0, GLib.OptionArg.string_array,
            "Install an Ooblerg package for Windows builds without staging it", "PACKAGE")
        this.add_option("windows-package", 0, GLib.OptionArg.string_array,
            "Copy runtime files from an Ooblerg package", "PACKAGE")
        this.add_option("windows-font", 0, GLib.OptionArg.string_array,
            "Stage and register a Windows font for NSIS installers, PATH=REGISTRY_NAME", "SPEC")
        this.add_option("windows-repo-url", 0, GLib.OptionArg.string,
            "Ooblerg repository URL used to download Windows packages", "URL")
        this.add_option("windows-package-cache", 0, GLib.OptionArg.string,
            "Download cache for Ooblerg package archives", "DIR")
        this.add_option("win-cmake-toolchain", 0, GLib.OptionArg.string,
            "CMake toolchain file for Ubuntu/MinGW Windows builds", "FILE")
        this.add_option("win-meson-cross-file", 0, GLib.OptionArg.string,
            "Meson cross file for Ubuntu/MinGW Windows native extension builds", "FILE")
        this.add_option("refresh-windows-packages", 0, GLib.OptionArg.none,
            "Refresh cached Ooblerg repository metadata and package archives", null)
        this.add_option("no-windows-download", 0, GLib.OptionArg.none,
            "Do not download missing Ooblerg packages", null)
        this.add_option("no-windows-auto-packages", 0, GLib.OptionArg.none,
            "Do not add inferred base/GTK/GStreamer Ooblerg packages", null)
        this.add_option("windows-console", 0, GLib.OptionArg.none,
            "Use the Windows console launcher even for GUI apps", null)
        this.add_option("no-windows-console", 0, GLib.OptionArg.none,
            "Build and launch Windows GUI apps without a visible console", null)
        this.add_option("nsis", 0, GLib.OptionArg.string,
            "makensis executable for --target win-nsis", "PATH")
        this.add_option("windows-gtk-theme", 0, GLib.OptionArg.string,
            "Set GTK_THEME in the Windows launcher and generate GTK settings.ini", "NAME")
        this.add_option("windows-icon-theme", 0, GLib.OptionArg.string,
            "Set gtk-icon-theme-name in bundled GTK settings.ini", "NAME")
        this.add_option("windows-prefer-dark", 0, GLib.OptionArg.none,
            "Set gtk-application-prefer-dark-theme=true in bundled GTK settings.ini", null)
        this.add_option("windows-gdk-backend", 0, GLib.OptionArg.string,
            "Set GDK_BACKEND in the Windows launcher, for example win32", "BACKEND")
        this.add_option("nsis-installer-name", 0, GLib.OptionArg.string,
            "Output installer filename for --target win-nsis", "FILE")
        this.add_option("nsis-install-dir", 0, GLib.OptionArg.string,
            "NSIS InstallDir, e.g. $LOCALAPPDATA\\App or $PROGRAMFILES64\\App", "DIR")
        this.add_option("nsis-request-execution-level", 0, GLib.OptionArg.string,
            "NSIS RequestExecutionLevel: user, admin, highest or none", "LEVEL")
        this.add_option("nsis-license", 0, GLib.OptionArg.string,
            "License file displayed by the NSIS installer", "FILE")
        this.add_option("nsis-icon", 0, GLib.OptionArg.string,
            "ICO file used for the installer and shortcuts", "FILE")
        this.add_option("nsis-header-image", 0, GLib.OptionArg.string,
            "MUI2 header bitmap used by the NSIS installer", "FILE")
        this.add_option("nsis-welcome-image", 0, GLib.OptionArg.string,
            "MUI2 welcome and finish bitmap used by the NSIS installer", "FILE")
        this.add_option("nsis-no-desktop-shortcut", 0, GLib.OptionArg.none,
            "Do not create a desktop shortcut in the NSIS installer", null)
        this.add_option("nsis-no-start-menu-shortcut", 0, GLib.OptionArg.none,
            "Do not create Start Menu shortcuts in the NSIS installer", null)
        this.add_option("nsis-start-menu-folder", 0, GLib.OptionArg.string,
            "Start Menu folder for NSIS shortcuts", "NAME")
        this.add_option("nsis-autostart", 0, GLib.OptionArg.none,
            "Create a current-user Startup shortcut in the NSIS installer", null)

        this.add_option("locked", 0, GLib.OptionArg.none,
            "Require the recorded source and package inputs", null)
        this.add_option("write-lock", 0, GLib.OptionArg.none,
            "Record resolved source and package inputs after a successful build", null)
        this.add_option("nsis-script-only", 0, GLib.OptionArg.none,
            "Generate an NSIS script without compiling an installer", null)
        this.add_option("explain", 0, GLib.OptionArg.none,
            "Print the resolved configuration without building or fetching", null)
    }

    function execute_options(args, option_dict) {
        verbose_output = this.option_present(option_dict, "verbose")
        if (this.option_present(option_dict, "migrate-android")) return this.migrate_android_project(args, option_dict)
        if (this.option_present(option_dict, "from-sqgi")) this.fail("--from-sqgi requires migrate")
        local action = this.option_value(option_dict, "command")
        if (action == "setup" || action == "emulator") {
            local allowed = action == "setup" ?
                ["command", "platform", "check", "emulator", "native-tools", "accept-licenses", "android-sdk-root", "java-home", "android-ndk", "no-android-download", "json"] :
                ["command", "platform", "port", "headless", "stop", "gpu"]
            foreach (name, unused in this.long_options)
                if (this.option_present(option_dict, name) && allowed.find(name) == null) this.fail(action + " cannot use --" + name)
            if (args.len() != 1 || args[0] != "--") this.fail(action + " does not take positional arguments")
            local platform = this.option_value(option_dict, "platform")
            if ((action == "setup" && platform != "android") || (platform != null && platform != "android"))
                this.fail(action + " currently supports --platform android")
            if (action == "emulator") {
                local port = this.option_value(option_dict, "port")
                AndroidEmulator.run(port == null ? AndroidEmulator.default_port : port,
                    this.option_present(option_dict, "headless"), this.option_present(option_dict, "stop"), this.option_value(option_dict, "gpu"))
                return 0
            }
            local check = this.option_present(option_dict, "check"), json = this.option_present(option_dict, "json")
            if (json && !check) this.fail("setup --json requires --check")
            if (check && this.option_present(option_dict, "accept-licenses")) this.fail("setup --check cannot use --accept-licenses")
            local options = { check = check, json = json, emulator = this.option_present(option_dict, "emulator"),
                native = this.option_present(option_dict, "native-tools"), accept = this.option_present(option_dict, "accept-licenses"),
                offline = this.option_present(option_dict, "no-android-download") }
            foreach (pair in [["android-sdk-root", "android_sdk"], ["java-home", "java"], ["android-ndk", "ndk"]]) {
                local value = this.option_value(option_dict, pair[0]); if (value != null) options[pair[1]] <- value
            }
            return AndroidSetup.run(options)
        }
        foreach (name in ["check", "emulator", "native-tools", "accept-licenses", "android-sdk-root", "java-home", "headless", "port", "stop", "gpu"])
            if (this.option_present(option_dict, name)) this.fail("--" + name + " requires setup or emulator")
        if (this.option_present(option_dict, "serial")) {
            if (this.option_present(option_dict, "android-serial") && option_dict.serial != option_dict["android-serial"])
                this.fail("--serial and --android-serial disagree")
            option_dict["android-serial"] <- option_dict.serial
        }
        if (action != null) {
            if (["preview", "install", "deploy", "run", "logs", "sync", "watch", "reset"].find(action) == null) this.fail("Unknown development command: " + action)
            foreach (flag in ["json", "describe", "packages", "doctor", "clean", "init", "explain", "build-result"])
                if (this.option_present(option_dict, flag)) this.fail(action + " cannot use --" + flag)
            local opts = this.parse_args(args, option_dict)
            return this.development_action(opts, action, option_dict, function() { return SqgiPkg(args).parse_args(args, option_dict) })
        }
        foreach (flag in ["artifact", "logs-once"]) if (this.option_present(option_dict, flag)) this.fail("--" + flag + " requires a development command")
        if (this.option_present(option_dict, "json") || this.option_present(option_dict, "describe") || this.option_present(option_dict, "packages"))
            return this.execute_json(args, option_dict)
        try {
            if (this.option_value(option_dict, "manifest") == "-") this.fail("stdin manifests require --json check or explain")
            local opts = this.parse_args(args, option_dict)
            local result_path = this.option_value(option_dict, "build-result")
            if (result_path != null && (opts.doctor || opts.clean || opts.init_template != "" ||
                this.option_present(option_dict, "explain") || ["appimage", "appimage-all", "all", "win-dir", "win-nsis", "android-apk", "android-aab"].find(opts.target) == null))
                this.fail("--build-result is only available for package builds")

            if (opts.init_template != "") {
                this.init_manifest(opts.init_template, opts)
                return 0
            }

            if (this.option_present(option_dict, "explain")) {
                this.explain(opts)
                return 0
            }

            if (opts.doctor) {
                this.validate_doctor_options(opts)
                return this.check_selected(opts)
            }

            this.validate_options(opts)
            if (result_path != null) this.begin_build_result(opts, result_path)
            if (!opts.clean && opts.target != "clean") this.print_wait_guidance()

            if (opts.clean || opts.target == "clean") {
                this.clean_project(opts)
            } else if (this.is_android(opts)) {
                foreach (config in this.selected_configurations(opts)) this.build_android(config)
            } else if (opts.target == "appimage") {
                this.build_selected_appimage(opts)
            } else if (opts.target == "win-dir") {
                this.build_windows_dir(opts)
            } else if (opts.target == "win-nsis") {
                this.build_windows_nsis(opts)
            } else if (opts.target == "linux-sysroot") {
                this.build_selected_linux_sysroot(opts)
            } else if (opts.target == "win-sysroot") {
                this.build_windows_sysroot(opts)
            } else if (opts.target == "all" || opts.target == "appimage-all") {
                this.build_all(opts)
            } else {
                this.fail("unknown target: " + opts.target)
            }

            this.finish_build_result("succeeded")
            return 0
        } catch (e) {
            try { this.finish_build_result("failed") } catch (report_error) { print("Cannot write build result: " + report_error + "\n") }
            print(e + "\n")
            stdout.flush()
            return 1
        }
    }

    function add_option(name, short_name, kind, description, value_name) {
        local entry = { name = name, short_name = short_name, kind = kind,
            description = description, value_name = value_name }
        this.option_entries.push(entry)
        this.long_options[name] <- entry
        if (short_name != 0) this.short_options[format("%c", short_name)] <- entry
    }

    function print_option_help() {
        print("Usage: sqgipkg COMMAND [options] [script]\n\nOptions:\n")
        print("  -h, --help-all  Show this full reference\n")
        foreach (entry in this.option_entries) {
            local label = "--" + entry.name
            if (entry.short_name != 0) label = format("-%c, ", entry.short_name) + label
            if (entry.value_name != null) label += " " + entry.value_name
            print("  " + label + "\n      " + entry.description + "\n")
        }
    }

    function parse_cli_options(args) {
        local values = {}
        // Keep the separator so parse_args accepts positional filenames beginning with '-'.
        local positional = ["--"]
        local options_done = false
        for (local i = 0; i < args.len(); i++) {
            local arg = args[i]
            if (options_done || arg == "-" || !arg.starts_with("-")) {
                positional.push(arg)
                continue
            }
            if (arg == "--") { options_done = true; continue }
            if (arg == "--help" || arg == "--help-all" || arg == "-h" || arg == "-?") {
                this.print_option_help()
                return null
            }
            local entry = null
            local value = null
            if (arg.starts_with("--")) {
                local parts = this.split_once(arg.slice(2), "=")
                if (parts[0] in this.long_options) entry = this.long_options[parts[0]]
                value = parts[1]
            } else {
                local short_name = arg.slice(1, 2)
                if (short_name in this.short_options) entry = this.short_options[short_name]
                if (arg.len() > 2) {
                    value = arg.slice(2)
                    if (value.starts_with("=")) value = value.slice(1)
                }
            }
            if (entry == null) this.fail("unknown option: " + arg)
            if (entry.kind == GLib.OptionArg.none) {
                if (value != null) this.fail("--" + entry.name + " does not take a value")
                values[entry.name] <- true
                continue
            }
            if (value == null) {
                if (++i >= args.len()) this.fail("--" + entry.name + " requires a value")
                value = args[i]
            }
            if (entry.kind == GLib.OptionArg.string_array) {
                if (!(entry.name in values)) values[entry.name] <- []
                values[entry.name].push(value)
            } else values[entry.name] <- value
        }
        return { options = values, positional = positional }
    }

    function run(args) {
        // GApplication.run ignores supplied argv on Windows and re-reads the OS
        // command line, losing the subcommand/alias normalization in sqgipkg.
        // Parse the supplied arguments directly on every host for consistent CLI behavior.
        try {
            local parsed = this.parse_cli_options(args)
            if (parsed == null) return 0
            return this.execute_options(parsed.positional, parsed.options)
        } catch (e) {
            if (args.find("--json") != null) {
                machine_output = true; diagnostics = []
                this.diagnostic("error", e.tostring(), [], "arguments")
                print(sqgi.json.stringify({ protocol_version = 1, ok = false, diagnostics = diagnostics, configurations = [] }) + "\n")
            } else print(e + "\n")
            return 1
        }
    }
}

return { SqgiPkg = SqgiPkg }

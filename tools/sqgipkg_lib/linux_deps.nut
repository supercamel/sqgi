local GLib = import("GLib")
local Gio = import("Gio")
local Base = import("staging.nut")

class SqgiPkgLinuxDeps extends Base.SqgiPkgStaging {
    apt_show_cache = null
    apt_depends_cache = null
    repo_index_cache = null

    function linux_current_config(opts) {
        return this.table_get(opts, "linux_current", null)
    }

    function linux_current_arch(opts) {
        return this.normalize_appimage_arch(opts.appimage_arch)
    }

    function linux_current_deb_arch(opts) {
        local config = this.table_get(opts, "linux_current", null)
        if (config != null && this.table_get(config, "package_arch", "") != "")
            return config.package_arch
        return this.deb_arch_for_appimage_arch(this.linux_current_arch(opts))
    }

    function linux_current_triplet(opts) {
        return this.linux_triplet_for_appimage_arch(this.linux_current_arch(opts))
    }

    function linux_current_sysroot(opts) {
        if ("native_sdk" in opts) return opts.native_sdk
        local config = this.linux_current_config(opts)
        local sysroot = config == null ? "" : this.table_get(config, "sysroot", "")
        if (sysroot == "") sysroot = opts.linux.sysroot
        return this.linux_normalize_sysroot_path(sysroot)
    }

    function linux_normalize_sysroot_path(sysroot) {
        if (sysroot == "") return ""
        return this.strip_trailing_slashes(this.abs_path(sysroot))
    }

    function linux_current_is_cross(opts) {
        return this.linux_current_arch(opts) != this.normalize_appimage_arch(this.machine_arch())
    }

    function linux_has_cross_build_work(opts) {
        if (opts.runtime_recipe && opts.linux.runtime != "package") return true
        foreach (project in opts.native_projects) if (this.table_get(project, "linux_package", "") == "" && this.table_get(project, "build_system", "") != "") return true
        local config = this.linux_current_config(opts)
        if (opts.linux.build.len() > 0) return true
        if (config != null && this.table_get(config, "build", []).len() > 0) return true

        foreach (project in opts.native_projects) {
            if (this.table_get(project, "linux_package", "") == "" && project.build.len() > 0) return true
        }

        return false
    }

    function linux_cross_dir(opts) {
        return GLib.build_filenamev([this.abs_path(opts.output_dir), "_cross", this.linux_current_arch(opts)])
    }

    function linux_cmake_toolchain_path(opts) {
        local config = this.linux_current_config(opts)
        local configured = config == null ? "" : this.table_get(config, "cmake_toolchain", "")
        if (configured != "") return this.abs_path(configured)
        return GLib.build_filenamev([this.linux_cross_dir(opts), "toolchain-" + this.linux_current_arch(opts) + ".cmake"])
    }

    function linux_meson_cross_file_path(opts) {
        local config = this.linux_current_config(opts)
        local configured = config == null ? "" : this.table_get(config, "meson_cross_file", "")
        if (configured != "") return this.abs_path(configured)
        return GLib.build_filenamev([this.linux_cross_dir(opts), this.linux_current_arch(opts) + ".ini"])
    }

    function qemu_user_arch_name(arch) {
        arch = this.normalize_appimage_arch(arch)
        if (arch == "aarch64") return "aarch64"
        if (arch == "x86_64") return "x86_64"
        if (arch == "i386" || arch == "i686") return "i386"
        return arch
    }

    function qemu_user_binary_name(arch) {
        return "qemu-" + this.qemu_user_arch_name(arch)
    }

    function qemu_user_executable(arch) {
        local name = this.qemu_user_binary_name(arch)
        local path = this.executable_path(name)
        if (path != null) return path
        return this.executable_path(name + "-static")
    }

    function qemu_user_available(arch) {
        return this.qemu_user_executable(arch) != null
    }

    function linux_qemu_wrapper_path(opts) {
        return GLib.build_filenamev([this.linux_cross_dir(opts), this.qemu_user_binary_name(opts.appimage_arch) + "-wrapper.sh"])
    }

    function write_linux_qemu_wrapper(opts) {
        local qemu = this.qemu_user_executable(opts.appimage_arch)
        if (qemu == null) return ""

        local path = this.linux_qemu_wrapper_path(opts)
        local sysroot = this.linux_current_sysroot(opts)
        this.mkdir_p(this.dirname(path))
        this.write_file(path,
            "#!/usr/bin/env bash\n" +
            "set -euo pipefail\n" +
            "export QEMU_LD_PREFIX=" + this.shell_quote(sysroot) + "\n" +
            "exec " + this.shell_quote(qemu) + " -L " + this.shell_quote(sysroot) + " \"$@\"\n")
        this.chmod_exec(path)
        return path
    }

    function linux_pkg_config_libdir(opts) {
        local dirs = this.linux_pkg_config_sysroot_dirs(opts)
        local libdir = dirs[0] + ":" + dirs[1] + ":" + dirs[2]
        if (this.linux_current_sysroot(opts) != "")
            libdir = this.linux_pkg_config_overlay_dir(opts) + ":" + libdir
        return libdir
    }

    function linux_pkg_config_sysroot_dirs(opts) {
        local triplet = this.linux_current_triplet(opts)
        local sysroot = this.linux_current_sysroot(opts)
        if (sysroot != "") sysroot = this.strip_trailing_slashes(sysroot)

        local root = sysroot == "" ? "" : sysroot
        return [root + "/usr/lib/" + triplet + "/pkgconfig", root + "/usr/share/pkgconfig", root + "/usr/lib/pkgconfig"]
    }

    function linux_pkg_config_overlay_dir(opts) {
        return GLib.build_filenamev([this.linux_cross_dir(opts), "pkgconfig"])
    }

    function linux_sysroot_vala_vapidir(opts) {
        local sysroot = this.linux_current_sysroot(opts)
        if (sysroot == "") return ""
        return GLib.build_filenamev([sysroot, "usr", "share", "vala", "vapi"])
    }

    function linux_vala_flags(opts) {
        local vapidir = this.linux_sysroot_vala_vapidir(opts)
        if (vapidir == "") return null

        return this.append_env_flag("VALAFLAGS", "--vapidir=" + vapidir)
    }

    function append_env_flag(name, flag) {
        local flags = GLib.getenv(name)
        if (flags == null) flags = ""
        if (flags != "") flags += " "
        return flags + flag
    }

    function linux_native_sysroot_ldflags(opts) {
        local sysroot = this.linux_current_sysroot(opts)
        if (sysroot == "") return ""

        local triplet = this.linux_current_triplet(opts)
        // CMake strips a pair of enclosing single quotes when re-reading
        // its cache. Quote the path so a second build keeps separate flags.
        local flags = "--sysroot=" + this.shell_quote(sysroot) +
            " " + this.shell_quote("-B" + GLib.build_filenamev([sysroot, "usr", "lib", triplet]) + "/") +
            " " + this.shell_quote("-B" + GLib.build_filenamev([sysroot, "lib", triplet]) + "/")
        // Debian alternatives live below the triplet directory before package
        // maintainer scripts run. Link against those files without embedding
        // the private SDK path in the executable's runtime search path.
        foreach (relative in ["usr/lib/" + triplet, "lib/" + triplet,
            "usr/lib/" + triplet + "/blas", "usr/lib/" + triplet + "/lapack",
            "usr/lib/" + triplet + "/openblas-pthread", "usr/lib", "lib"]) {
            local dir = GLib.build_filenamev([sysroot, relative])
            if (this.path_exists(dir)) flags += " " + this.shell_quote("-Wl,-rpath-link," + dir)
        }
        return flags
    }

    function linux_pkg_config_tool_overrides(pc_name) {
        if (pc_name == "gio-2.0.pc") {
            return {
                gio = "gio",
                gio_querymodules = "gio-querymodules",
                glib_compile_schemas = "glib-compile-schemas",
                glib_compile_resources = "glib-compile-resources",
                gdbus = "gdbus",
                gdbus_codegen = "gdbus-codegen",
                gresource = "gresource",
                gsettings = "gsettings"
            }
        }
        if (pc_name == "glib-2.0.pc") {
            return {
                glib_genmarshal = "glib-genmarshal",
                gobject_query = "gobject-query",
                glib_mkenums = "glib-mkenums"
            }
        }
        if (pc_name == "gobject-introspection-1.0.pc") {
            return {
                g_ir_scanner = "g-ir-scanner",
                g_ir_compiler = "g-ir-compiler",
                g_ir_generate = "g-ir-generate"
            }
        }
        return {}
    }

    function linux_rewrite_pkg_config_tool_variables(text, overrides) {
        local out = ""
        foreach (line in this.split_lines(text)) {
            local replaced = false
            foreach (name, value in overrides) {
                if (line.starts_with(name + "=")) {
                    out += name + "=" + value + "\n"
                    replaced = true
                    break
                }
            }
            if (!replaced) out += line + "\n"
        }
        return out
    }

    function prepare_linux_pkg_config_overlay(opts) {
        if (this.linux_current_sysroot(opts) == "") return

        local overlay = this.linux_pkg_config_overlay_dir(opts)
        this.mkdir_p(overlay)

        foreach (pc_name in ["gio-2.0.pc", "glib-2.0.pc", "gobject-introspection-1.0.pc"]) {
            local source = null
            foreach (dir in this.linux_pkg_config_sysroot_dirs(opts)) {
                local candidate = GLib.build_filenamev([dir, pc_name])
                if (this.path_exists(candidate)) {
                    source = candidate
                    break
                }
            }
            if (source == null) continue

            local rewritten = this.linux_rewrite_pkg_config_tool_variables(
                this.read_file(source),
                this.linux_pkg_config_tool_overrides(pc_name))
            this.write_file(GLib.build_filenamev([overlay, pc_name]), rewritten)
        }
    }

    function write_linux_cmake_toolchain(opts, path) {
        local arch = this.linux_current_arch(opts)
        local triplet = this.linux_current_triplet(opts)
        local sysroot = this.linux_current_sysroot(opts)
        local pkg_config_libdir = this.linux_pkg_config_libdir(opts)

        local sysroot_settings = ""
        if (sysroot != "") {
            sysroot_settings =
                "set(CMAKE_SYSROOT \"" + sysroot + "\")\n" +
                "set(CMAKE_FIND_ROOT_PATH \"" + sysroot + "\")\n" +
                "set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)\n" +
                "set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)\n" +
                "set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)\n" +
                "set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)\n" +
                "\n"
        }

        this.mkdir_p(this.dirname(path))
        this.write_file(path,
            "set(CMAKE_SYSTEM_NAME Linux)\n" +
            "set(CMAKE_SYSTEM_PROCESSOR " + arch + ")\n" +
            "\n" +
            "set(CMAKE_C_COMPILER " + triplet + "-gcc)\n" +
            "set(CMAKE_CXX_COMPILER " + triplet + "-g++)\n" +
            "set(CMAKE_AR " + triplet + "-ar)\n" +
            "set(CMAKE_RANLIB " + triplet + "-ranlib)\n" +
            "set(CMAKE_STRIP " + triplet + "-strip)\n" +
            "\n" +
            sysroot_settings +
            "set(ENV{PKG_CONFIG_PATH} \"\")\n" +
            "set(ENV{PKG_CONFIG_SYSROOT_DIR} \"" + sysroot + "\")\n" +
            "set(ENV{PKG_CONFIG_LIBDIR} \"" + pkg_config_libdir + "\")\n" +
            "set(PKG_CONFIG_EXECUTABLE pkg-config CACHE FILEPATH \"pkg-config\")\n")
    }

    function write_linux_meson_cross_file(opts, path) {
        local arch = this.linux_current_arch(opts)
        local triplet = this.linux_current_triplet(opts)
        local sysroot = this.linux_current_sysroot(opts)
        local sysroot_property = sysroot == "" ? "" : ("sys_root = '" + sysroot + "'\n")
        local c_binary = "'" + triplet + "-gcc'"
        local cpp_binary = "'" + triplet + "-g++'"
        if (sysroot != "") {
            c_binary = "['" + triplet + "-gcc', '--sysroot=" + sysroot + "']"
            cpp_binary = "['" + triplet + "-g++', '--sysroot=" + sysroot + "']"
        }
        local exe_wrapper = ""
        if (this.linux_current_is_cross(opts)) {
            local wrapper = this.write_linux_qemu_wrapper(opts)
            if (wrapper != "") exe_wrapper = "exe_wrapper = '" + wrapper + "'\n"
        }
        local gir_compiler = this.executable_path("g-ir-compiler")
        local gir_compiler_binary = gir_compiler == null ? "" : ("g-ir-compiler = '" + gir_compiler + "'\n")

        this.mkdir_p(this.dirname(path))
        this.write_file(path,
            "[binaries]\n" +
            "c = " + c_binary + "\n" +
            "cpp = " + cpp_binary + "\n" +
            "ar = '" + triplet + "-ar'\n" +
            "strip = '" + triplet + "-strip'\n" +
            "pkg-config = 'pkg-config'\n" +
            "pkgconfig = 'pkg-config'\n" +
            gir_compiler_binary +
            exe_wrapper +
            "\n" +
            "[properties]\n" +
            sysroot_property +
            "pkg_config_libdir = ['" + this.linux_pkg_config_libdir(opts).replace(":", "', '") + "']\n" +
            "\n" +
            "[host_machine]\n" +
            "system = 'linux'\n" +
            "cpu_family = '" + arch + "'\n" +
            "cpu = '" + arch + "'\n" +
            "endian = 'little'\n")
    }

    function prepare_linux_build_environment(opts) {
        local cross = this.linux_current_is_cross(opts)
        this.prepare_linux_pkg_config_overlay(opts)
        if (!cross) return

        local toolchain = this.linux_cmake_toolchain_path(opts)
        local cross_file = this.linux_meson_cross_file_path(opts)
        this.write_linux_cmake_toolchain(opts, toolchain)
        this.write_linux_meson_cross_file(opts, cross_file)

        this.info("Linux cross target: " + this.linux_current_arch(opts) +
            " (" + this.linux_current_triplet(opts) + ")")
        this.info("SQGI_LINUX_CMAKE_TOOLCHAIN=" + toolchain)
        this.info("SQGI_LINUX_MESON_CROSS_FILE=" + cross_file)

        this.require_linux_cross_build_requirements(opts)
    }

    function linux_expected_meson_cpu_values(opts) {
        local arch = this.linux_current_arch(opts)
        if (arch == "x86_64") return ["x86_64"]
        if (arch == "aarch64") return ["aarch64"]
        if (arch == "i386" || arch == "i686") return ["x86"]
        return [arch]
    }

    function linux_meson_machine_mentions_arch(text, opts) {
        foreach (arch in this.linux_expected_meson_cpu_values(opts)) {
            if (text.find("\"cpu_family\": \"" + arch + "\"") != null ||
                    text.find("\"cpu_family\":\"" + arch + "\"") != null ||
                    text.find("\"cpu\": \"" + arch + "\"") != null ||
                    text.find("\"cpu\":\"" + arch + "\"") != null)
                return true
        }
        return false
    }

    function validate_linux_cmake_build_dir_state(opts) {
        local cache = GLib.build_filenamev([opts.build_dir, "CMakeCache.txt"])
        if (!this.path_exists(cache)) return

        local triplet = this.linux_current_triplet(opts)
        foreach (line in this.split_lines(this.read_file(cache))) {
            if (line.starts_with("CMAKE_C_COMPILER:") &&
                    line.find(triplet + "-gcc") == null) {
                this.fail("stale CMake build directory for Linux " + this.linux_current_arch(opts) +
                    ": " + cache + " uses " + line +
                    "; remove the build directory or reconfigure with SQGI_LINUX_CMAKE_TOOLCHAIN=" +
                    this.linux_cmake_toolchain_path(opts))
            }
            if (line.starts_with("CMAKE_CXX_COMPILER:") &&
                    line.find(triplet + "-g++") == null) {
                this.fail("stale CMake build directory for Linux " + this.linux_current_arch(opts) +
                    ": " + cache + " uses " + line +
                    "; remove the build directory or reconfigure with SQGI_LINUX_CMAKE_TOOLCHAIN=" +
                    this.linux_cmake_toolchain_path(opts))
            }
        }
    }

    function validate_linux_meson_build_dir_state(opts) {
        local machines = GLib.build_filenamev([opts.build_dir, "meson-info", "intro-machines.json"])
        if (!this.path_exists(machines)) return

        local text = this.read_file(machines)
        if (this.linux_meson_machine_mentions_arch(text, opts)) return

        this.fail("stale Meson build directory for Linux " + this.linux_current_arch(opts) +
            ": " + machines + " does not mention target CPU " + this.linux_current_arch(opts) +
            "; remove the build directory or reconfigure with SQGI_LINUX_MESON_CROSS_FILE=" +
            this.linux_meson_cross_file_path(opts))
    }

    function validate_linux_build_dir_state(opts) {
        if (opts.linux.runtime == "package" && !this.linux_has_cross_build_work(opts)) return
        if (!this.linux_current_is_cross(opts)) return
        this.validate_linux_cmake_build_dir_state(opts)
        this.validate_linux_meson_build_dir_state(opts)
    }

    function linux_build_env_prefix(opts, include_source = false) {
        local arch = this.linux_current_arch(opts)
        local deb_arch = this.linux_current_deb_arch(opts)
        local triplet = this.linux_current_triplet(opts)
        local sysroot = this.linux_current_sysroot(opts)
        local env = this.shell_export("SQGI_LINUX_ARCH", arch) +
            this.shell_export("SQGI_LINUX_DEB_ARCH", deb_arch) +
            this.shell_export("SQGI_LINUX_TRIPLET", triplet) +
            this.shell_export("SQGI_LINUX_BUILD_DIR", opts.build_dir) +
            this.shell_export("SQGI_LINUX_SYSROOT", sysroot) +
            this.shell_export("SQGI_LINUX_PREFIX", "/usr") +
            this.shell_export("SQGI_LINUX_PREFIX_DIR", sysroot == "" ? "/usr" : GLib.build_filenamev([sysroot, "usr"])) +
            this.shell_export("SQGI_LINUX_INSTALL_PREFIX", "/usr")

        if (this.linux_current_is_cross(opts)) {
            env += this.shell_export("SQGI_LINUX_CMAKE_TOOLCHAIN", this.linux_cmake_toolchain_path(opts)) +
                this.shell_export("SQGI_LINUX_MESON_CROSS_FILE", this.linux_meson_cross_file_path(opts))
        } else {
            env += this.shell_export("SQGI_LINUX_CMAKE_TOOLCHAIN", "") +
                this.shell_export("SQGI_LINUX_MESON_CROSS_FILE", "")
        }

        if (sysroot != "") {
            env += this.shell_export("PKG_CONFIG_PATH", "") +
                this.shell_export("PKG_CONFIG_SYSROOT_DIR", sysroot) +
                this.shell_export("PKG_CONFIG_LIBDIR", this.linux_pkg_config_libdir(opts))
            local vala_flags = this.linux_vala_flags(opts)
            if (vala_flags != null) env += this.shell_export("VALAFLAGS", vala_flags)
            if (!this.linux_current_is_cross(opts)) {
                local sysroot_flag = "--sysroot=" + sysroot
                env += this.shell_export("CFLAGS", this.append_env_flag("CFLAGS", sysroot_flag)) +
                    this.shell_export("CXXFLAGS", this.append_env_flag("CXXFLAGS", sysroot_flag)) +
                    this.shell_export("CPPFLAGS", this.append_env_flag("CPPFLAGS", sysroot_flag)) +
                    this.shell_export("LDFLAGS", this.append_env_flag("LDFLAGS",
                        this.linux_native_sysroot_ldflags(opts)))
            }
            if (this.linux_current_is_cross(opts))
                env += this.shell_export("QEMU_LD_PREFIX", sysroot)
        }

        if (include_source)
            env += this.shell_export("SQGI_SOURCE_DIR", this.ensure_sqgi_source(opts))

        return env
    }

    function linux_required_pkg_config_modules(opts) {
        local out = []

        if (opts.entry_type == "sqgi") {
            foreach (module in [
                "glib-2.0",
                "gobject-2.0",
                "gio-2.0",
                "gobject-introspection-1.0",
                "libffi",
                "cairo"
            ]) this.append_unique(out, module)
        }

        // Meson GI projects need the target introspection .pc during setup,
        // even when a separate host build generates the runnable metadata.
        foreach (project in opts.native_projects)
            if (this.table_get(project, "linux_package", "") == "" && "gi" in project && project.gi != null)
                this.append_unique(out, "gobject-introspection-1.0")

        if (opts.report.used_gtk)
            this.append_unique(out, "gtk4")

        if (opts.report.used_gst) {
            this.append_unique(out, "gstreamer-1.0")
            this.append_unique(out, "gstreamer-base-1.0")
        }

        if (opts.report.used_gdk_pixbuf)
            this.append_unique(out, "gdk-pixbuf-2.0")

        if (opts.report.used_soup)
            this.append_unique(out, "libsoup-3.0")

        return out
    }

    function linux_pkg_config_module_package_candidates(module) {
        local extra = { epoxy = "libepoxy-dev", gdal = "libgdal-dev", assimp = "libassimp-dev", zlib = "zlib1g-dev", x11 = "libx11-dev", xi = "libxi-dev", xtst = "libxtst-dev" }
        if (module in extra) return [extra[module]]
        if (module == "glib-2.0" || module == "gobject-2.0" || module == "gio-2.0")
            return ["libglib2.0-dev"]
        if (module == "gobject-introspection-1.0")
            return ["libgirepository1.0-dev", "libgirepository-1.0-dev"]
        if (module == "libffi")
            return ["libffi-dev"]
        if (module == "cairo")
            return ["libcairo2-dev"]
        if (module == "gtk4")
            return ["libgtk-4-dev"]
        if (module == "gstreamer-1.0")
            return ["libgstreamer1.0-dev"]
        if (module == "gstreamer-base-1.0")
            return ["libgstreamer-plugins-base1.0-dev"]
        if (module == "gdk-pixbuf-2.0")
            return ["libgdk-pixbuf-2.0-dev"]
        if (module == "libsoup-3.0")
            return ["libsoup-3.0-dev"]
        return []
    }

    function linux_pkg_config_module_package(module, opts = null) {
        local candidates = this.linux_pkg_config_module_package_candidates(module)
        if (candidates.len() == 0) return null

        if (opts != null) {
            foreach (package_name in candidates) {
                if (this.linux_deb_package_available(opts, package_name))
                    return package_name
            }
        }

        return candidates[0]
    }

    function linux_auto_runtime_packages_enabled(opts) {
        return opts.linux.deb.download || opts.linux.deb.packages.len() > 0
    }

    function apply_linux_package_defaults(opts) {
        if (!this.linux_auto_runtime_packages_enabled(opts)) return

        if (opts.linux.runtime == "package") {
            foreach (name in ["libgirepository-1.0-1", "libffi8", "libcairo2", "libllvm18"])
                this.append_unique(opts.linux.deb.packages, name)
        }

        if (opts.entry_type == "sqgi")
            this.append_unique(opts.linux.deb.packages, "gir1.2-glib-2.0")

        if (opts.report.used_gtk || opts.report.used_gdk_pixbuf)
            this.append_unique(opts.linux.deb.packages, "shared-mime-info")

        if (opts.report.used_gtk) {
            this.append_unique(opts.linux.deb.packages, "libgtk-4-1")
            this.append_unique(opts.linux.deb.packages, "gir1.2-gtk-4.0")
        }

        if (opts.report.used_gst) {
            this.append_unique(opts.linux.deb.packages, "libgstreamer1.0-0")
            this.append_unique(opts.linux.deb.packages, "gir1.2-gstreamer-1.0")
            this.append_unique(opts.linux.deb.packages, "gir1.2-gst-plugins-base-1.0")
            this.append_unique(opts.linux.deb.packages, "gstreamer1.0-plugins-base")
            this.append_unique(opts.linux.deb.packages, "gstreamer1.0-plugins-good")
        }

        if (opts.report.used_gdk_pixbuf) {
            this.append_unique(opts.linux.deb.packages, "libgdk-pixbuf-2.0-0")
            this.append_unique(opts.linux.deb.packages, "gir1.2-gdkpixbuf-2.0")
        }

        if (opts.report.used_soup) {
            this.append_unique(opts.linux.deb.packages, "libsoup-3.0-0")
            this.append_unique(opts.linux.deb.packages, "gir1.2-soup-3.0")
        }
    }

    function linux_tool_package(tool) {
        if (tool.find("-gcc") != null) return "gcc-" + tool.slice(0, tool.len() - 4)
        if (tool.find("-g++") != null) return "g++-" + tool.slice(0, tool.len() - 4)
        if (tool.find("-ar") != null || tool.find("-strip") != null) {
            local suffix = tool.find("-ar") != null ? "-ar" : "-strip"
            return "binutils-" + tool.slice(0, tool.len() - suffix.len())
        }
        return null
    }

    function linux_pkg_config_module_exists(opts, module) {
        local command = "PKG_CONFIG_PATH='' " +
            "PKG_CONFIG_SYSROOT_DIR=" + this.shell_quote(this.linux_current_sysroot(opts)) + " " +
            "PKG_CONFIG_LIBDIR=" + this.shell_quote(this.linux_pkg_config_libdir(opts)) + " " +
            "pkg-config --exists " + this.shell_quote(module) + " >/dev/null 2>&1"
        return this.run_shell_status(command) == 0
    }

    function linux_pkg_config_module_error(opts, module) {
        local tmp = GLib.build_filenamev([GLib.get_tmp_dir(), "sqgipkg-pkg-config-" + GLib.get_monotonic_time()])
        local command = "PKG_CONFIG_PATH='' " +
            "PKG_CONFIG_SYSROOT_DIR=" + this.shell_quote(this.linux_current_sysroot(opts)) + " " +
            "PKG_CONFIG_LIBDIR=" + this.shell_quote(this.linux_pkg_config_libdir(opts)) + " " +
            "pkg-config --print-errors --exists " + this.shell_quote(module) +
            " > " + this.shell_quote(tmp) + " 2>&1"
        system(command)
        local text = this.path_exists(tmp) ? this.read_file(tmp) : ""
        if (this.path_exists(tmp)) remove(tmp)
        return text
    }

    function linux_pkg_config_missing_modules(error_text) {
        local out = []
        foreach (line in this.split_lines(error_text)) {
            local name = null
            local quoted = "Package '"
            local quoted_pos = line.find(quoted)
            if (quoted_pos != null) {
                local rest = line.slice(quoted_pos + quoted.len())
                local end = rest.find("'")
                if (end != null) name = rest.slice(0, end)
            } else if (line.starts_with("Package ")) {
                local rest = line.slice("Package ".len())
                local end = rest.find(" ")
                if (end != null) name = rest.slice(0, end)
            }

            if (name != null && name != "" && !out.contains(name))
                out.push(name)
        }
        return out
    }

    function linux_dpkg_package_installed(package_name) {
        local command = "dpkg-query -W -f='${Status}' " + this.shell_quote(package_name) +
            " 2>/dev/null | grep -q 'install ok installed'"
        return this.run_shell_status(command) == 0
    }

    function linux_deb_arch_enabled(deb_arch) {
        local primary = this.run_shell_output("dpkg --print-architecture")
        foreach (line in this.split_lines(primary == null ? "" : primary)) {
            if (line == deb_arch) return true
        }

        local foreign = this.run_shell_output("dpkg --print-foreign-architectures")
        foreach (line in this.split_lines(foreign == null ? "" : foreign)) {
            if (line == deb_arch) return true
        }

        return false
    }

    function linux_apt_package_show(package_name) {
        if (this.apt_show_cache == null) this.apt_show_cache = {}
        if (package_name in this.apt_show_cache) {
            local cached = this.apt_show_cache[package_name]
            return cached == false ? null : cached
        }

        local output = this.run_shell_output("apt-cache show --no-all-versions " + this.shell_quote(package_name))
        if (output == null || this.split_lines(output).len() == 0) {
            this.apt_show_cache[package_name] <- false
            return null
        }
        this.apt_show_cache[package_name] <- output
        return output
    }

    function linux_apt_package_depends(package_name) {
        if (this.apt_depends_cache == null) this.apt_depends_cache = {}
        if (package_name in this.apt_depends_cache) {
            local cached = this.apt_depends_cache[package_name]
            return cached == false ? null : cached
        }

        local output = this.run_shell_output(
            "LC_ALL=C apt-cache depends --no-recommends --no-suggests --no-conflicts --no-breaks --no-replaces --no-enhances " +
            this.shell_quote(package_name)
        )
        this.apt_depends_cache[package_name] <- output == null ? false : output
        return output
    }

    function linux_apt_package_architecture_from_output(output) {
        if (output == null) return null
        foreach (line in this.split_lines(output)) {
            if (line.starts_with("Architecture: "))
                return line.slice("Architecture: ".len())
        }
        return null
    }

    function default_linux_repo_index_cache_dir() {
        return GLib.build_filenamev([GLib.get_user_cache_dir(), "sqgipkg", "linux-repo-indexes"])
    }

    function linux_repo_index_cache(opts) {
        return this.default_linux_repo_index_cache_dir()
    }

    function linux_deb_repo_targets(opts) {
        local distro = this.linux_os_release_value("ID")
        local release = this.table_get(opts.linux.deb, "suite", "")
        if (release == "") release = this.linux_os_release_value("VERSION_CODENAME")
        if (release == "") release = this.linux_os_release_value("UBUNTU_CODENAME")
        if (release == "") return []

        local arch = this.linux_current_deb_arch(opts)
        local targets = []
        local components = ["main", "restricted", "universe", "multiverse"]

        if (distro == "ubuntu" || this.table_get(opts.linux.deb, "suite", "") != "") {
            local archive_base = (arch == "amd64" || arch == "i386")
                ? "http://archive.ubuntu.com/ubuntu"
                : "http://ports.ubuntu.com/ubuntu-ports"
            local security_base = (arch == "amd64" || arch == "i386")
                ? "http://security.ubuntu.com/ubuntu"
                : "http://ports.ubuntu.com/ubuntu-ports"

            foreach (suite_entry in [
                { suite = release + "-updates", uri = archive_base },
                { suite = release + "-security", uri = security_base },
                { suite = release, uri = archive_base },
                { suite = release + "-backports", uri = archive_base }
            ]) {
                foreach (component in components) {
                    targets.push({
                        uri = suite_entry.uri,
                        suite = suite_entry.suite,
                        component = component,
                        arch = arch
                    })
                }
            }
        }

        return targets
    }

    function linux_repo_target_url(target, suffix) {
        return this.strip_trailing_slashes(target.uri) +
            "/dists/" + target.suite +
            "/" + target.component +
            "/binary-" + target.arch +
            "/Packages." + suffix
    }

    function linux_repo_cache_name(value) {
        local out = ""
        for (local i = 0; i < value.len(); i++) {
            local ch = value.slice(i, i + 1)
            local c = ch[0]
            local ok = (c >= 'a' && c <= 'z') ||
                (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9')
            out += ok ? ch : "_"
        }
        return out
    }

    function linux_repo_index_path(opts, target) {
        local name = target.uri + "_" + target.suite + "_" + target.component + "_" + target.arch
        return GLib.build_filenamev([this.linux_repo_index_cache(opts), this.linux_repo_cache_name(name) + "_Packages"])
    }

    function linux_repo_index_file(opts, target) {
        local path = this.linux_repo_index_path(opts, target)
        if (this.repo_index_cache == null) this.repo_index_cache = {}
        local cache_key = "index-file:" + path + (opts.linux.deb.refresh ? ":refresh" : ":cached")
        if (cache_key in this.repo_index_cache) {
            local cached = this.repo_index_cache[cache_key]
            return cached == false ? null : cached
        }
        if (this.path_exists(path) && !opts.linux.deb.refresh) {
            this.repo_index_cache[cache_key] <- path
            return path
        }

        this.info("loading Linux repository index: " + target.suite + "/" + target.component + " (" + target.arch + ")")
        this.mkdir_p(this.dirname(path))
        foreach (format in [
            { suffix = "xz", tool = "xz" },
            { suffix = "gz", tool = "gzip" }
        ]) {
            if (!this.executable_available(format.tool)) continue

            local compressed = path + "." + format.suffix + ".download"
            local decompressed = path + ".download"
            if (this.path_exists(compressed)) remove(compressed)
            if (this.path_exists(decompressed)) remove(decompressed)

            local url = this.linux_repo_target_url(target, format.suffix)
            try {
                this.download_url_to_file(url, compressed)
            } catch (e) {
                if (this.path_exists(compressed)) remove(compressed)
                continue
            }
            if (!this.path_exists(compressed)) continue

            local command = format.tool + " -dc " + this.shell_quote(compressed) +
                " > " + this.shell_quote(decompressed)
            local unpack_status = system(command)
            remove(compressed)
            if (unpack_status != 0 || !this.path_exists(decompressed)) {
                if (this.path_exists(decompressed)) remove(decompressed)
                continue
            }

            if (this.path_exists(path)) remove(path)
            rename(decompressed, path)
            this.repo_index_cache[cache_key] <- path
            return path
        }

        this.repo_index_cache[cache_key] <- false
        return null
    }

    function linux_repo_index_files(opts) {
        local out = []
        foreach (target in this.linux_deb_repo_targets(opts)) {
            local path = this.linux_repo_index_file(opts, target)
            if (path != null) out.push({ path = path, uri = target.uri })
        }
        return out
    }

    function linux_repo_package_map_path(opts) {
        return GLib.build_filenamev([
            this.linux_repo_index_cache(opts),
            "package-map-" + this.linux_sysroot_cache_key(opts) + ".tsv"
        ])
    }

    function linux_repo_package_map(opts, files) {
        if (files.len() == 0) return null
        if (this.repo_index_cache == null) this.repo_index_cache = {}

        local cache_key = "package-map:" + this.linux_sysroot_cache_key(opts)
        if (cache_key in this.repo_index_cache)
            return this.repo_index_cache[cache_key]

        local path = this.linux_repo_package_map_path(opts)
        if (!this.path_exists(path) || opts.linux.deb.refresh) {
            this.mkdir_p(this.dirname(path))
            local tmp = path + ".download"
            if (this.path_exists(tmp)) remove(tmp)

            local command = "awk " + this.shell_quote(
                "BEGIN { RS=\"\"; FS=\"\\n\"; OFS=\"\\t\" }\n" +
                "function trim(s) { gsub(/^[ \\t]+|[ \\t]+$/, \"\", s); return s }\n" +
                "function emit(kind, name, arch, path, pkg,    key) { key=kind SUBSEP name SUBSEP arch; if (!(key in seen)) { seen[key]=1; print kind, name, arch, path, pkg } }\n" +
                "function emit_provides(value,    n, i, item) { n=split(value, items, \",\"); for (i=1; i<=n; i++) { item=trim(items[i]); sub(/[ \\t]*\\(.*/, \"\", item); sub(/:.*/, \"\", item); if (item != \"\") emit(\"provide\", item, a, FILENAME, p) } }\n" +
                "{ p=\"\"; a=\"\"; prov=\"\"; inprov=0; for (i=1; i<=NF; i++) { line=$i; if (line ~ /^Package: /) { p=substr(line, 10); inprov=0 } else if (line ~ /^Architecture: /) { a=substr(line, 15); inprov=0 } else if (line ~ /^Provides: /) { prov=substr(line, 11); inprov=1 } else if (inprov && line ~ /^[ \\t]/) { prov=prov \" \" trim(line) } else { inprov=0 } } if (p != \"\" && a != \"\") { emit(\"package\", p, a, FILENAME, p); emit_provides(prov) } }"
            )
            foreach (info in files)
                command += " " + this.shell_quote(info.path)
            command += " > " + this.shell_quote(tmp)

            this.run_shell(command, "building Linux repository package map")
            if (this.path_exists(path)) remove(path)
            rename(tmp, path)
        }

        this.repo_index_cache[cache_key] <- path
        return path
    }

    function linux_repo_package_map_table(opts, files) {
        if (this.repo_index_cache == null) this.repo_index_cache = {}

        local cache_key = "package-map-table:" + this.linux_sysroot_cache_key(opts)
        if (cache_key in this.repo_index_cache)
            return this.repo_index_cache[cache_key]

        local map_path = this.linux_repo_package_map(opts, files)
        if (map_path == null) return null

        local table = {}
        foreach (line in this.split_lines(this.read_file(map_path))) {
            local first = this.split_once(line, "\t")
            if (first[1] == null) continue
            local second = this.split_once(first[1], "\t")
            if (second[1] == null) continue
            local third = this.split_once(second[1], "\t")
            if (third[1] == null) continue
            local fourth = this.split_once(third[1], "\t")
            if (fourth[1] == null) continue

            local key = first[0] + "\t" + second[0] + "\t" + third[0]
            if (!(key in table))
                table[key] <- { path = fourth[0], package_name = fourth[1], arch = third[0] }
        }

        this.repo_index_cache[cache_key] <- table
        return table
    }

    function linux_repo_lookup_package_map(opts, files, kind, package_name, arch) {
        local map_table = this.linux_repo_package_map_table(opts, files)
        if (map_table == null) return null

        local key = kind + "\t" + package_name + "\t" + arch
        if (!(key in map_table)) return null

        local match = map_table[key]
        local uri = ""
        foreach (info in files) {
            if (info.path == match.path) {
                uri = info.uri
                break
            }
        }

        return { path = match.path, uri = uri, package_name = match.package_name, arch = match.arch }
    }

    function linux_deb_stanza_fields(stanza) {
        local fields = {}
        local current = null
        foreach (line in stanza.split_lines()) {
            if (line == "") continue
            if ((line.starts_with(" ") || line.starts_with("\t")) && current != null) {
                fields[current] = fields[current] + " " + line.strip(" \t")
                continue
            }

            local parts = this.split_once(line, ":")
            if (parts[1] == null) continue
            current = parts[0]
            fields[current] <- parts[1].strip(" \t")
        }
        return fields
    }

    function linux_deb_stanza_field(stanza, name) {
        return this.table_get(this.linux_deb_stanza_fields(stanza), name, "")
    }

    function linux_repo_find_record_in_files(files, package_name, arch) {
        if (files.len() == 0) return null

        local command = "awk -v pkg=" + this.shell_quote(package_name) +
            " -v arch=" + this.shell_quote(arch) + " " +
            this.shell_quote(
                "BEGIN { RS=\"\"; FS=\"\\n\" }\n" +
                "{ p=\"\"; a=\"\"; for (i=1; i<=NF; i++) { if ($i ~ /^Package: /) p=substr($i, 10); else if ($i ~ /^Architecture: /) a=substr($i, 15); } if (p == pkg && a == arch) { print \"SqgiPkg-Index-File: \" FILENAME; print; exit } }"
            )
        foreach (info in files)
            command += " " + this.shell_quote(info.path)

        local output = this.run_shell_output(command)
        if (output == null || output.len() == 0 || this.split_lines(output).len() == 0)
            return null

        local lines = this.split_lines(output)
        local path = ""
        local stanza = ""
        foreach (i, line in lines) {
            if (i == 0 && line.starts_with("SqgiPkg-Index-File: ")) {
                path = line.slice("SqgiPkg-Index-File: ".len())
                continue
            }
            stanza += line + "\n"
        }

        local uri = ""
        foreach (info in files) {
            if (info.path == path) {
                uri = info.uri
                break
            }
        }

        return stanza + "SqgiPkg-Repo-URI: " + uri + "\n"
    }

    function linux_repo_find_provider_record_in_files(files, package_name, arch) {
        if (files.len() == 0) return null

        local command = "awk -v pkg=" + this.shell_quote(package_name) +
            " -v arch=" + this.shell_quote(arch) + " " +
            this.shell_quote(
                "BEGIN { RS=\"\"; FS=\"\\n\" }\n" +
                "function trim(s) { gsub(/^[ \\t]+|[ \\t]+$/, \"\", s); return s }\n" +
                "function provides_pkg(value,    n, i, item) { n=split(value, items, \",\"); for (i=1; i<=n; i++) { item=trim(items[i]); sub(/[ \\t]*\\(.*/, \"\", item); sub(/:.*/, \"\", item); if (item == pkg) return 1 } return 0 }\n" +
                "{ p=\"\"; a=\"\"; prov=\"\"; inprov=0; for (i=1; i<=NF; i++) { line=$i; if (line ~ /^Package: /) { p=substr(line, 10); inprov=0 } else if (line ~ /^Architecture: /) { a=substr(line, 15); inprov=0 } else if (line ~ /^Provides: /) { prov=substr(line, 11); inprov=1 } else if (inprov && line ~ /^[ \\t]/) { prov=prov \" \" trim(line) } else { inprov=0 } } if (a == arch && provides_pkg(prov)) { print \"SqgiPkg-Index-File: \" FILENAME; print; exit } }"
            )
        foreach (info in files)
            command += " " + this.shell_quote(info.path)

        local output = this.run_shell_output(command)
        if (output == null || output.len() == 0 || this.split_lines(output).len() == 0)
            return null

        local lines = this.split_lines(output)
        local path = ""
        local stanza = ""
        foreach (i, line in lines) {
            if (i == 0 && line.starts_with("SqgiPkg-Index-File: ")) {
                path = line.slice("SqgiPkg-Index-File: ".len())
                continue
            }
            stanza += line + "\n"
        }

        local uri = ""
        foreach (info in files) {
            if (info.path == path) {
                uri = info.uri
                break
            }
        }

        return stanza + "SqgiPkg-Repo-URI: " + uri + "\n"
    }

    function linux_repo_package_show(opts, package_name) {
        if (this.repo_index_cache == null) this.repo_index_cache = {}
        local cache_key = "package:" + this.linux_sysroot_cache_key(opts) + ":" + (opts.linux.deb.refresh ? "1" : "0") + ":" + package_name
        if (cache_key in this.repo_index_cache) {
            local cached = this.repo_index_cache[cache_key]
            return cached == false ? null : cached
        }

        local parts = this.split_once(package_name, ":")
        local package_base = parts[0]
        local arch = parts[1] == null ? this.linux_current_deb_arch(opts) : parts[1]
        local files = this.linux_repo_index_files(opts)

        local match = this.linux_repo_lookup_package_map(opts, files, "package", package_base, arch)
        if (match == null) match = this.linux_repo_lookup_package_map(opts, files, "package", package_base, "all")
        if (match == null) match = this.linux_repo_lookup_package_map(opts, files, "provide", package_base, arch)
        if (match == null) match = this.linux_repo_lookup_package_map(opts, files, "provide", package_base, "all")

        local record = null
        if (match != null) {
            record = this.linux_repo_find_record_in_files([match], match.package_name, match.arch)
            if (record == null && match.arch != "all")
                record = this.linux_repo_find_record_in_files([match], match.package_name, "all")
        }

        this.repo_index_cache[cache_key] <- record == null ? false : record
        return record
    }

    function linux_deb_package_show(opts, package_name) {
        if (opts.linux.deb.download) {
            local output = this.linux_repo_package_show(opts, package_name)
            if (output != null) return output
        }

        local output = this.linux_apt_package_show(package_name)
        if (output != null) return output

        if (package_name.find(":") != null) {
            local package_base = this.split_once(package_name, ":")[0]
            output = this.linux_apt_package_show(package_base)
            if (this.linux_apt_package_architecture_from_output(output) == "all")
                return output
        }

        return null
    }

    function linux_split_dependency_list(value) {
        local out = []
        local item = ""
        local paren_depth = 0
        for (local i = 0; i < value.len(); i++) {
            local ch = value.slice(i, i + 1)
            if (ch == "(") paren_depth++
            else if (ch == ")" && paren_depth > 0) paren_depth--

            if (ch == "," && paren_depth == 0) {
                local trimmed = item.strip(" \t")
                if (trimmed != "") out.push(trimmed)
                item = ""
            } else {
                item += ch
            }
        }

        local trimmed = item.strip(" \t")
        if (trimmed != "") out.push(trimmed)
        return out
    }

    function linux_deb_package_depends_from_stanza(stanza) {
        local fields = this.linux_deb_stanza_fields(stanza)
        local out = this.linux_deb_stanza_field(stanza, "Package") + "\n"
        foreach (field in ["Pre-Depends", "Depends"]) {
            local value = this.table_get(fields, field, "")
            if (value == "") continue
            foreach (dep in this.linux_split_dependency_list(value))
                out += "  Depends: " + dep + "\n"
        }
        return out
    }

    function linux_deb_package_depends(opts, package_name) {
        if (opts.linux.deb.download) {
            local stanza = this.linux_repo_package_show(opts, package_name)
            if (stanza != null)
                return this.linux_deb_package_depends_from_stanza(stanza)
        }

        return this.linux_apt_package_depends(package_name)
    }

    function linux_deb_package_available(opts, package_name) {
        return this.linux_deb_package_show(opts, package_name) != null
    }

    function default_linux_package_cache_dir() {
        return GLib.build_filenamev([GLib.get_user_cache_dir(), "sqgipkg", "linux-debs"])
    }

    function linux_package_cache(opts) {
        return opts.linux.deb.package_cache == ""
            ? this.default_linux_package_cache_dir()
            : opts.linux.deb.package_cache
    }

    function default_linux_sysroot_cache_dir() {
        return GLib.build_filenamev([GLib.get_user_cache_dir(), "sqgipkg", "linux-sysroots"])
    }

    function linux_sysroot_cache(opts) {
        return opts.linux.deb.sysroot_cache == ""
            ? this.default_linux_sysroot_cache_dir()
            : this.abs_path(opts.linux.deb.sysroot_cache)
    }

    function linux_os_release_value(key) {
        local path = "/etc/os-release"
        if (!this.path_exists(path)) return ""

        foreach (line in this.split_lines(this.read_file(path))) {
            local parts = this.split_once(line, "=")
            if (parts[1] == null || parts[0] != key) continue
            local value = parts[1]
            if (value.len() >= 2) {
                local first = value.slice(0, 1)
                local last = value.slice(value.len() - 1)
                if ((first == "\"" && last == "\"") || (first == "'" && last == "'"))
                    value = value.slice(1, value.len() - 1)
            }
            return value
        }

        return ""
    }

    function linux_sysroot_cache_key(opts) {
        local distro = this.linux_os_release_value("ID")
        if (this.table_get(opts.linux.deb, "suite", "") != "") distro = "ubuntu"
        if (distro == "") distro = "apt"

        local release = this.table_get(opts.linux.deb, "suite", "")
        if (release == "") release = this.linux_os_release_value("VERSION_CODENAME")
        if (release == "") release = this.linux_os_release_value("UBUNTU_CODENAME")
        if (release == "") release = this.linux_os_release_value("VERSION_ID")

        local key = distro
        if (release != "") key += "-" + release
        key += "-" + this.linux_current_deb_arch(opts)
        return this.sanitize_id(key)
    }

    function linux_deb_sysroot_metadata_dir(opts) {
        local sysroot = this.linux_current_sysroot(opts)
        if (sysroot == "") return ""
        return GLib.build_filenamev([sysroot, "var", "lib", "sqgipkg", "debs"])
    }

    function linux_deb_sysroot_package_metadata(opts, package_name) {
        local dir = this.linux_deb_sysroot_metadata_dir(opts)
        if (dir == "") return ""
        return GLib.build_filenamev([dir, package_name.replace("/", "_")])
    }

    function linux_deb_sysroot_package_installed(opts, package_name) {
        local dir = this.linux_deb_sysroot_package_metadata(opts, package_name)
        if (dir == "") return false
        if (!this.path_exists(GLib.build_filenamev([dir, "files"]))) return false

        local metadata = this.linux_deb_archive_metadata(opts, package_name)
        if (metadata == null) return false

        local archive_path = GLib.build_filenamev([dir, "archive"])
        if (!this.path_exists(archive_path)) return false

        foreach (line in this.split_lines(this.read_file(archive_path)))
            return line == metadata.basename
        return false
    }

    function linux_deb_sysroot_package_files(opts, package_name) {
        local dir = this.linux_deb_sysroot_package_metadata(opts, package_name)
        if (dir == "") return null
        local path = GLib.build_filenamev([dir, "files"])
        if (!this.path_exists(path)) return null

        local out = []
        foreach (line in this.split_lines(this.read_file(path))) {
            local normalized = this.normalize_package_path(line)
            if (normalized != "") out.push(normalized)
        }
        return out
    }

    function linux_download_sysroot_root(opts) {
        local sysroot = this.linux_current_sysroot(opts)
        if (sysroot != "") return sysroot

        local root = GLib.build_filenamev([this.linux_sysroot_cache(opts), this.linux_sysroot_cache_key(opts)])
        local config = this.linux_current_config(opts)
        if (config != null) config.sysroot = root
        else opts.linux.sysroot = root
        return root
    }

    function linux_deb_archive_metadata(opts, package_name) {
        if (this.locked_inputs != null) {
            local key = "deb:" + package_name
            if (!(key in this.locked_inputs)) this.fail("Linux package absent from lock: " + package_name)
            return this.locked_inputs[key].metadata
        }
        local output = this.linux_deb_package_show(opts, package_name)
        if (output == null) return null
        return this.linux_deb_archive_metadata_from_output(package_name, output)
    }

    function linux_deb_archive_metadata_from_output(requested_package, output) {
        local package_field = ""
        local version = ""
        local architecture = ""
        local filename = ""
        local repo_uri = ""
        local sha256 = ""

        foreach (line in this.split_lines(output)) {
            if (line.starts_with("Package: "))
                package_field = line.slice("Package: ".len())
            else if (line.starts_with("Version: "))
                version = line.slice("Version: ".len())
            else if (line.starts_with("Architecture: "))
                architecture = line.slice("Architecture: ".len())
            else if (line.starts_with("Filename: "))
                filename = line.slice("Filename: ".len())
            else if (line.starts_with("SqgiPkg-Repo-URI: "))
                repo_uri = line.slice("SqgiPkg-Repo-URI: ".len())
            else if (line.starts_with("SHA256: "))
                sha256 = line.slice("SHA256: ".len())
        }

        local basename = null
        if (package_field != "" && version != "" && architecture != "")
            basename = package_field + "_" + version.replace(":", "%3a") + "_" + architecture + ".deb"
        else if (filename != "")
            basename = this.basename(filename)
        if (basename == null) return null

        local download_package = requested_package
        if (architecture == "all")
            download_package = this.split_once(requested_package, ":")[0]

        return {
            requested_package = requested_package,
            package_name = package_field,
            version = version,
            architecture = architecture,
            filename = filename,
            repo_uri = repo_uri,
            basename = basename,
            download_package = download_package,
            sha256 = sha256,
            download_url = repo_uri == "" || filename == "" ? null : (this.strip_trailing_slashes(repo_uri) + "/" + filename)
        }
    }

    function linux_deb_archive_basename_from_output(output) {
        local metadata = this.linux_deb_archive_metadata_from_output("", output)
        return metadata == null ? null : metadata.basename
    }

    function linux_deb_archive_url_from_output(output) {
        local metadata = this.linux_deb_archive_metadata_from_output("", output)
        return metadata == null ? null : metadata.download_url
    }

    function linux_deb_expected_hash(package_name, metadata) {
        if (this.locked_inputs != null) return this.locked_inputs["deb:" + package_name].sha256
        return this.table_get(metadata, "sha256", "")
    }

    function linux_deb_cache_path(opts, metadata) {
        local arch = this.linux_current_deb_arch(opts)
        local cache_dir = GLib.build_filenamev([this.linux_package_cache(opts), metadata.architecture == "all" ? "all" : arch])
        this.mkdir_p(cache_dir)
        local archive = GLib.build_filenamev([cache_dir, metadata.basename])
        // Existing per-architecture caches remain usable after the upgrade.
        if (metadata.architecture == "all" && !opts.linux.deb.refresh && !this.path_exists(archive)) {
            local root = Gio.File.new_for_path(this.linux_package_cache(opts))
            local dirs = root.enumerate_children("standard::name,standard::type", Gio.FileQueryInfoFlags.none, null)
            local info = null
            while ((info = dirs.next_file(null)) != null) {
                if (info.get_file_type() != Gio.FileType.directory || info.get_name() == "all") continue
                local legacy = GLib.build_filenamev([this.linux_package_cache(opts), info.get_name(), metadata.basename])
                if (this.path_exists(legacy)) {
                    this.download_file("file://" + legacy, archive, "migrating cached Linux package")
                    break
                }
            }
            dirs.close(null)
        }
        return archive
    }

    function prefetch_linux_debs(opts, ordered) {
        local queue = [], seen = {}, selected = []
        opts.linux_downloaded_archives <- {}
        foreach (name in ordered) {
            if (!opts.locked && !opts.write_lock && !opts.linux.deb.refresh && this.linux_deb_sysroot_package_installed(opts, name)) continue
            local metadata = this.linux_deb_archive_metadata(opts, name)
            if (metadata == null) this.fail("cannot find apt metadata for Linux package: " + name)
            local archive = this.linux_deb_cache_path(opts, metadata)
            if (archive in seen) continue
            seen[archive] <- true
            if (metadata.download_url == null || (!opts.linux.deb.refresh && this.path_exists(archive))) continue
            this.info("downloading Linux package " + name)
            queue.push({ url = metadata.download_url, dest = archive,
                description = "downloading Linux package " + name,
                sha256 = this.linux_deb_expected_hash(name, metadata) })
            selected.push(archive)
        }
        this.download_files(queue)
        foreach (archive in selected) opts.linux_downloaded_archives[archive] <- true
    }

    function linux_download_deb(opts, package_name) {

        local metadata = this.linux_deb_archive_metadata(opts, package_name)
        if (metadata == null)
            this.fail("cannot find apt metadata for Linux package: " + package_name)
        local arch = this.linux_current_deb_arch(opts)
        local archive = this.linux_deb_cache_path(opts, metadata), cache_dir = this.dirname(archive)
        if (!("linux_downloaded_archives" in opts)) opts.linux_downloaded_archives <- {}
        local refresh = opts.linux.deb.refresh && !(archive in opts.linux_downloaded_archives)
        if (refresh || !this.path_exists(archive)) {
            this.info("downloading Linux package " + package_name)
            if (metadata.download_url != null) {
                this.download_files([{ url = metadata.download_url, dest = archive,
                    description = "downloading Linux package " + package_name,
                    sha256 = this.linux_deb_expected_hash(package_name, metadata) }])
            } else {
                this.run_shell_in_dir("apt-get download " + this.shell_quote(metadata.download_package), cache_dir,
                    "downloading Linux package " + package_name)
            }
            opts.linux_downloaded_archives[archive] <- true
        }
        if (!this.path_exists(archive) && metadata.download_url == null)
            archive = this.linux_find_cached_deb(cache_dir, package_name, arch, archive)
        if (!this.path_exists(archive))
            this.fail("downloaded Linux package archive was not found: " + archive)
        local expected = this.linux_deb_expected_hash(package_name, metadata)
        if (expected != "" && this.file_sha256(archive) != expected)
            this.fail((opts.locked ? "locked input changed: deb:" : "Linux package checksum mismatch: ") + package_name)
        if (this.active_inputs != null)
            this.record_input("deb:" + package_name, { metadata = metadata, sha256 = this.file_sha256(archive) })
        return archive
    }

    function linux_find_cached_deb(cache_dir, package_name, arch, fallback) {
        local package_base = this.split_once(package_name, ":")[0]
        local hits = this.optional_command_output(
            "find " + this.shell_quote(cache_dir) + " -maxdepth 1 -type f \\( " +
            "-name " + this.shell_quote(package_base + "_*_" + arch + ".deb") + " -o " +
            "-name " + this.shell_quote(package_base + "_*_all.deb") + " -o " +
            "-name " + this.shell_quote(package_base + "_*.deb") + " \\) | sort"
        )
        return hits.len() > 0 ? hits[hits.len() - 1] : fallback
    }

    function normalize_package_entry(entry) {
        local changed = true
        while (changed) {
            changed = false
            while (entry.len() >= 3 && entry.slice(0, 3) == "/./") {
                entry = entry.slice(3)
                changed = true
            }
            while (entry.len() > 0 && entry.slice(0, 1) == "/") {
                entry = entry.slice(1)
                changed = true
            }
            while (entry.len() >= 2 && entry.slice(0, 2) == "./") {
                entry = entry.slice(2)
                changed = true
            }
        }
        return entry
    }

    function normalize_package_path(path) {
        local entry = this.normalize_package_entry(path)
        return entry == "" ? "" : ("/" + entry)
    }

    function linux_deb_archive_files(archive) {
        local out = []
        local output = this.run_shell_output("dpkg-deb -c " + this.shell_quote(archive))
        if (output == null) this.fail("listing Debian package archive failed: " + archive)

        foreach (line in this.split_lines(output)) {
            local link_pos = line.find(" -> ")
            if (link_pos != null) line = line.slice(0, link_pos)
            // dpkg-deb -c columns: perms owner/group size date time path
            local field = 0
            local in_space = true
            local path_pos = null
            for (local i = 0; i < line.len(); i++) {
                local ch = line.slice(i, i + 1)
                local sp = ch == " " || ch == "\t"
                if (in_space && !sp) {
                    field++
                    if (field == 6) { path_pos = i; break }
                    in_space = false
                } else if (!in_space && sp) {
                    in_space = true
                }
            }
            local path = path_pos == null ? line : line.slice(path_pos)
            path = this.normalize_package_path(path)
            if (path.len() == 0 || path.ends_with("/")) continue
            out.push(path)
        }

        return out
    }

    function write_linux_deb_sysroot_metadata(opts, package_name, file_list, metadata) {
        local dir = this.linux_deb_sysroot_package_metadata(opts, package_name)
        this.mkdir_p(dir)
        local files = ""
        foreach (path in file_list)
            files += path + "\n"
        this.write_file(GLib.build_filenamev([dir, "files"]), files)
        this.write_file(GLib.build_filenamev([dir, "archive"]), metadata.basename + "\n")

        local details = ""
        foreach (entry in [
            ["requested_package", package_name],
            ["resolved_package", metadata.package_name],
            ["version", metadata.version],
            ["architecture", metadata.architecture],
            ["archive", metadata.basename],
            ["filename", metadata.filename],
            ["repo_uri", metadata.repo_uri],
            ["download_url", metadata.download_url == null ? "" : metadata.download_url],
            ["extracted_at_unix_usec", "" + GLib.get_real_time()]
        ]) {
            details += entry[0] + ": " + entry[1] + "\n"
        }
        this.write_file(GLib.build_filenamev([dir, "metadata"]), details)
    }

    function linux_usrmerge_links() {
        return [
            ["bin", "usr/bin"],
            ["lib", "usr/lib"],
            ["lib64", "usr/lib64"],
            ["sbin", "usr/sbin"]
        ]
    }

    function normalize_linux_sysroot_usrmerge_links(sysroot) {
        if (sysroot == "") return

        foreach (entry in this.linux_usrmerge_links()) {
            local link = GLib.build_filenamev([sysroot, entry[0]])
            local target = GLib.build_filenamev([sysroot, entry[1]])
            this.mkdir_p(target)

            if (this.run_shell_status("[ -L " + this.shell_quote(link) + " ]") == 0)
                continue

            if (this.path_exists(link)) {
                this.run_shell(
                    "if [ -d " + this.shell_quote(link) + " ] && [ ! -L " + this.shell_quote(link) + " ]; then " +
                    "(cd " + this.shell_quote(link) + " && tar -cf - .) | " +
                    "tar -x --skip-old-files --warning=no-existing-file -f - -C " + this.shell_quote(target) + " && " +
                    "rm -rf " + this.shell_quote(link) + "; " +
                    "else exit 1; fi",
                    "normalizing Linux sysroot usrmerge path")
            }

            if (!this.path_exists(link))
                this.create_linux_sysroot_symlink(entry[1], link)
        }
    }

    function linux_deb_extract_transform_args() {
        local out = " --no-wildcards-match-slash"
        foreach (entry in this.linux_usrmerge_links()) {
            out += " --exclude=" + this.shell_quote("./" + entry[0] + "/")
        }
        foreach (entry in this.linux_usrmerge_links()) {
            out += " --transform=" + this.shell_quote("s#^\\./" + entry[0] + "/#./" + entry[1] + "/#")
        }
        return out
    }

    function extract_linux_deb_archive_to_sysroot(archive, sysroot) {
        this.mkdir_p(sysroot)
        this.normalize_linux_sysroot_usrmerge_links(sysroot)

        local tmp = GLib.build_filenamev([GLib.get_tmp_dir(), "sqgipkg-deb-data-" + GLib.get_monotonic_time() + ".tar"])
        this.run_shell(
            "status=0; " +
            "dpkg-deb --fsys-tarfile " + this.shell_quote(archive) + " > " + this.shell_quote(tmp) + " && " +
            "tar -x --keep-directory-symlink -f " + this.shell_quote(tmp) + " -C " + this.shell_quote(sysroot) +
                this.linux_deb_extract_transform_args() + " || status=$?; " +
            "rm -f " + this.shell_quote(tmp) + "; " +
            "exit $status",
            "extracting Linux Debian package")
    }

    function extract_linux_deb_to_sysroot(opts, package_name) {
        local metadata = this.linux_deb_archive_metadata(opts, package_name)
        if (metadata == null)
            this.fail("cannot find apt metadata for Linux package: " + package_name)

        local archive = this.linux_download_deb(opts, package_name)
        local file_list = this.linux_deb_archive_files(archive)
        local sysroot = this.linux_download_sysroot_root(opts)

        this.extract_linux_deb_archive_to_sysroot(archive, sysroot)
        this.write_linux_deb_sysroot_metadata(opts, package_name, file_list, metadata)
        this.info("installed Linux package into sysroot: " + package_name)
    }

    function linux_dependency_package_name(opts, dep) {
        dep = dep.strip(" \t")
        if (dep.len() == 0) return null
        if (dep.starts_with("|")) dep = dep.slice(1).strip(" \t")
        if (dep.len() == 0) return null
        if (dep.starts_with("<")) return null

        local out = ""
        for (local i = 0; i < dep.len(); i++) {
            local ch = dep.slice(i, i + 1)
            if (ch == " " || ch == "\t" || ch == "(" || ch == "<" || ch == ">" || ch == "=") break
            out += ch
        }
        if (out.len() == 0) return null
        if (out.ends_with(":any")) out = out.slice(0, out.len() - ":any".len())
        local arch_pos = out.find(":")
        if (arch_pos != null) {
            local explicit_arch = out.slice(arch_pos + 1)
            if (explicit_arch != this.linux_current_deb_arch(opts)) return null
        }
        return this.linux_arch_package(out, this.linux_current_deb_arch(opts))
    }

    function linux_dependency_alternatives(expr) {
        local out = []
        local item = ""
        for (local i = 0; i < expr.len(); i++) {
            local ch = expr.slice(i, i + 1)
            if (ch == "|") {
                local trimmed = item.strip(" \t")
                if (trimmed != "") out.push(trimmed)
                item = ""
            } else {
                item += ch
            }
        }

        local trimmed = item.strip(" \t")
        if (trimmed != "") out.push(trimmed)
        return out
    }

    function linux_dependency_package_candidates(opts, expr) {
        local out = []
        foreach (alternative in this.linux_dependency_alternatives(expr)) {
            local dep = this.linux_dependency_package_name(opts, alternative)
            if (dep != null) this.append_unique(out, dep)
        }
        return out
    }

    function linux_select_dependency_package(opts, expr, available, require_available = false) {
        local fallback = null
        foreach (dep in this.linux_dependency_package_candidates(opts, expr)) {
            if (fallback == null) fallback = dep
            if (this.linux_dependency_package_available(opts, dep, available))
                return dep
        }
        return require_available ? null : fallback
    }

    function linux_dependency_line_is_alternative(line) {
        line = line.strip(" \t")
        return line.starts_with("|")
    }

    function linux_dependency_expr(line) {
        line = line.strip(" \t")
        if (line.starts_with("|")) line = line.slice(1).strip(" \t")
        if (line.starts_with("Depends:")) return line.slice("Depends:".len()).strip(" \t")
        if (line.starts_with("PreDepends:")) return line.slice("PreDepends:".len()).strip(" \t")
        return null
    }

    function linux_dependency_ignored_marker(line) {
        line = line.strip(" \t")
        if (line.starts_with("|")) line = line.slice(1).strip(" \t")
        foreach (marker in [
            "Recommends:",
            "Suggests:",
            "Conflicts:",
            "Breaks:",
            "Replaces:",
            "Enhances:"
        ]) {
            if (line.starts_with(marker)) return true
        }
        return false
    }

    function linux_dependency_is_virtual(dep) {
        dep = dep.strip(" \t")
        if (dep.starts_with("|")) dep = dep.slice(1).strip(" \t")
        return dep.len() >= 2 && dep.starts_with("<")
    }

    function linux_dependency_package_available(opts, package_name, available) {
        if (available != null) return this.table_get(available, package_name, false)
        return this.linux_deb_package_available(opts, package_name)
    }

    function linux_deb_dependency_packages_from_output(opts, output, available = null) {
        local out = []
        local pending_virtual = false
        local pending_virtual_ends_alternative_group = false
        local alternative_group_active = false
        local alternative_group_satisfied = false

        foreach (line in this.split_lines(output)) {
            local trimmed = line.strip(" \t")
            local expr = this.linux_dependency_expr(trimmed)
            if (expr != null) {
                if (pending_virtual) {
                    pending_virtual = false
                    if (pending_virtual_ends_alternative_group) {
                        alternative_group_active = false
                        alternative_group_satisfied = false
                        pending_virtual_ends_alternative_group = false
                    }
                }

                local alternative_line = this.linux_dependency_line_is_alternative(trimmed)
                local final_alternative = alternative_group_active && !alternative_line
                if (alternative_line && !alternative_group_active) {
                    alternative_group_active = true
                    alternative_group_satisfied = false
                }

                if (alternative_group_satisfied) {
                    if (final_alternative) {
                        alternative_group_active = false
                        alternative_group_satisfied = false
                    }
                    continue
                }

                if (this.linux_dependency_is_virtual(expr)) {
                    pending_virtual = true
                    pending_virtual_ends_alternative_group = final_alternative
                    continue
                }

                local dep = this.linux_select_dependency_package(opts, expr, available, alternative_group_active)
                if (dep != null) this.append_unique(out, dep)
                if (dep != null && alternative_group_active)
                    alternative_group_satisfied = true
                if (final_alternative) {
                    alternative_group_active = false
                    alternative_group_satisfied = false
                }
                continue
            }

            if (this.linux_dependency_ignored_marker(trimmed)) {
                pending_virtual = false
                pending_virtual_ends_alternative_group = false
                alternative_group_active = false
                alternative_group_satisfied = false
                continue
            }

            if (pending_virtual) {
                local provider = this.linux_dependency_package_name(opts, trimmed)
                if (provider != null && this.linux_dependency_package_available(opts, provider, available)) {
                    this.append_unique(out, provider)
                    if (alternative_group_active)
                        alternative_group_satisfied = true
                    pending_virtual = false
                    if (pending_virtual_ends_alternative_group) {
                        alternative_group_active = false
                        alternative_group_satisfied = false
                        pending_virtual_ends_alternative_group = false
                    }
                }
            }
        }

        return out
    }

    function resolve_linux_deb_package(opts, package_name, resolved, visiting, ordered) {
        package_name = this.linux_arch_package(package_name, this.linux_current_deb_arch(opts))
        if (this.table_get(resolved, package_name, false)) return
        if (this.table_get(visiting, package_name, false)) return

        if (!this.linux_deb_package_available(opts, package_name))
            this.fail("cannot find Linux package " + package_name +
                " in sqgipkg's configured Debian/Ubuntu package indexes for architecture " +
                this.linux_current_deb_arch(opts))

        visiting[package_name] <- true
        local output = this.linux_deb_package_depends(opts, package_name)
        if (output != null) {
            foreach (dep in this.linux_deb_dependency_packages_from_output(opts, output))
                this.resolve_linux_deb_package(opts, dep, resolved, visiting, ordered)
        }

        visiting[package_name] <- false
        resolved[package_name] <- true
        ordered.push(package_name)
    }

    function resolve_linux_deb_packages(opts, packages) {
        if (this.locked_inputs != null) {
            foreach (package_name in packages) {
                local key = "deb:" + this.linux_arch_package(package_name, this.linux_current_deb_arch(opts))
                if (!(key in this.locked_inputs)) this.fail("Linux package absent from lock: " + package_name)
            }
            local ordered = []
            foreach (key, value in this.locked_inputs) if (key.starts_with("deb:")) ordered.push(key.slice(4))
            ordered.sort()
            return ordered
        }
        local resolved = {}
        local visiting = {}
        local ordered = []

        foreach (package_name in packages)
            this.resolve_linux_deb_package(opts, package_name, resolved, visiting, ordered)

        return ordered
    }

    function linux_deb_sysroot_seed_packages(opts) {
        local out = []
        if ("linux_ooblerg" in opts) foreach (package_name in opts.linux_ooblerg.build_packages)
            this.linux_append_install_package(out, package_name, this.linux_current_deb_arch(opts))
        foreach (package_name in opts.linux.deb.packages)
            this.linux_append_install_package(out, package_name, this.linux_current_deb_arch(opts))

        if (this.linux_has_cross_build_work(opts)) {
            foreach (module in this.linux_required_pkg_config_modules(opts))
                this.linux_append_install_package(out, this.linux_pkg_config_module_package(module, opts), this.linux_current_deb_arch(opts))
        }

        if (opts.runtime_recipe && opts.linux.runtime != "package" && opts.entry_type == "sqgi" && !this.handwritten_runtime(opts))
            this.linux_append_install_package(out, "llvm-18-dev", this.linux_current_deb_arch(opts))

        return out
    }

    function ensure_linux_deb_sysroot_packages(opts) {
        if (!opts.linux.deb.download) {
            if ((opts.locked || opts.write_lock) && opts.linux.deb.packages.len() > 0)
                this.fail("package locking requires private Linux package downloads")
            return
        }
        local seeds = this.linux_deb_sysroot_seed_packages(opts)
        if (seeds.len() == 0) return

        if (!this.executable_available("dpkg-deb")) this.fail("Debian package download requires dpkg-deb")

        local sysroot = this.linux_download_sysroot_root(opts)
        this.info("Linux Debian sysroot: " + sysroot)

        this.info("resolving Debian sysroot packages for " + this.linux_current_arch(opts) +
            " from " + seeds.join(", "))
        local ordered = this.resolve_linux_deb_packages(opts, seeds)
        this.info("Debian sysroot package closure for " + this.linux_current_arch(opts) +
            ": " + ordered.len() + " package(s)")

        this.begin_dependency_progress("Preparing Linux " + this.linux_current_arch(opts) + " dependencies", ordered.len())
        try {
            this.prefetch_linux_debs(opts, ordered)
            foreach (package_name in ordered) {
                // Frozen builds re-extract the verified archive into their private
                // sysroot instead of trusting a previously modified extraction.
                if (opts.locked || opts.linux.deb.refresh || !this.linux_deb_sysroot_package_installed(opts, package_name))
                    this.extract_linux_deb_to_sysroot(opts, package_name)
                if (opts.write_lock) this.linux_download_deb(opts, package_name)
                this.advance_dependency_progress()
            }
        } catch (e) {
            this.info("Dependency preparation failed: " + e)
            this.finish_dependency_progress("failed")
            throw e
        }
        this.finish_dependency_progress("complete")

        this.ensure_linux_sysroot_compat_links(opts)
    }

    function ensure_linux_sysroot_compat_links(opts) {
        local sysroot = this.linux_current_sysroot(opts)
        if (sysroot == "") return

        local usr_lib64 = GLib.build_filenamev([sysroot, "usr", "lib64"])
        local lib64 = GLib.build_filenamev([sysroot, "lib64"])
        if (this.path_exists(usr_lib64) && !this.path_exists(lib64))
            this.create_linux_sysroot_symlink("usr/lib64", lib64)

        local arch = this.linux_current_arch(opts)
        if (arch == "aarch64")
            this.ensure_linux_sysroot_loader_link(opts, "ld-linux-aarch64.so.1")
        else if (arch == "i386" || arch == "i686")
            this.ensure_linux_sysroot_loader_link(opts, "ld-linux.so.2")

        this.ensure_linux_sysroot_triplet_file_link(opts, "libc.so.6")
        if (arch == "x86_64")
            this.ensure_linux_sysroot_triplet_file_link(opts, "ld-linux-x86-64.so.2")
        else if (arch == "aarch64")
            this.ensure_linux_sysroot_triplet_file_link(opts, "ld-linux-aarch64.so.1")
        else if (arch == "i386" || arch == "i686")
            this.ensure_linux_sysroot_triplet_file_link(opts, "ld-linux.so.2")
    }

    function create_linux_sysroot_symlink(target, link) {
        this.mkdir_p(this.dirname(link))
        this.run_shell(
            "[ ! -L " + this.shell_quote(link) + " ] || rm -f " + this.shell_quote(link) + "; " +
            "ln -s " + this.shell_quote(target) + " " + this.shell_quote(link),
            "creating Linux sysroot compatibility link"
        )
    }

    function linux_sysroot_lib_is_usrmerge(sysroot) {
        return this.run_shell_status("[ -L " + this.shell_quote(GLib.build_filenamev([sysroot, "lib"])) + " ]") == 0
    }

    function ensure_linux_sysroot_loader_link(opts, loader_name) {
        local sysroot = this.linux_current_sysroot(opts)
        local link = GLib.build_filenamev([sysroot, "lib", loader_name])
        if (this.path_exists(link)) return

        local triplet = this.linux_current_triplet(opts)
        local usrmerge_lib = this.linux_sysroot_lib_is_usrmerge(sysroot)
        foreach (entry in [
            { source = GLib.build_filenamev([sysroot, "usr", "lib", loader_name]),
              target = usrmerge_lib ? loader_name : "../usr/lib/" + loader_name },
            { source = GLib.build_filenamev([sysroot, "usr", "lib", triplet, loader_name]),
              target = usrmerge_lib ? (triplet + "/" + loader_name) : ("../usr/lib/" + triplet + "/" + loader_name) }
        ]) {
            if (this.path_exists(entry.source)) {
                this.create_linux_sysroot_symlink(entry.target, link)
                return
            }
        }
    }

    function ensure_linux_sysroot_triplet_file_link(opts, name) {
        local sysroot = this.linux_current_sysroot(opts)
        local triplet = this.linux_current_triplet(opts)
        local src = GLib.build_filenamev([sysroot, "usr", "lib", triplet, name])
        local link = GLib.build_filenamev([sysroot, "lib", triplet, name])
        if (!this.path_exists(src) || this.path_exists(link)) return

        this.create_linux_sysroot_symlink("../../usr/lib/" + triplet + "/" + name, link)
    }

    function linux_unavailable_apt_packages(opts, packages) {
        local out = []

        foreach (package_name in packages) {
            if (!this.linux_deb_package_available(opts, package_name))
                out.push(package_name)
        }

        return out
    }

    function linux_arch_package(package_name, deb_arch) {
        return package_name.find(":") == null ? (package_name + ":" + deb_arch) : package_name
    }

    function linux_append_install_package(out, package_name, deb_arch) {
        if (package_name == null || package_name == "") return
        this.append_unique(out, this.linux_arch_package(package_name, deb_arch))
    }

    function linux_cross_requirement_message(opts, missing_tools, missing_modules, missing_pkg_config_deps, pkg_config_errors, missing_packages, install_packages, deb_arch_enabled, unavailable_apt_packages) {
        local arch = this.linux_current_arch(opts)
        local deb_arch = this.linux_current_deb_arch(opts)
        local message = "missing Linux " + arch + " build requirements; refusing to run cross build.\n"
        message += "Target Debian architecture: " + deb_arch + "\n"
        message += "PKG_CONFIG_SYSROOT_DIR: " + this.linux_current_sysroot(opts) + "\n"
        message += "PKG_CONFIG_LIBDIR: " + this.linux_pkg_config_libdir(opts) + "\n"

        if (missing_tools.len() > 0) {
            message += "\nMissing tools:\n"
            foreach (tool in missing_tools)
                message += "  - " + tool + "\n"
        }

        if (missing_modules.len() > 0) {
            message += "\nMissing target pkg-config modules:\n"
            foreach (module in missing_modules)
                message += "  - " + module + "\n"
        }

        if (missing_pkg_config_deps.len() > 0) {
            message += "\nMissing transitive pkg-config dependencies:\n"
            foreach (module in missing_pkg_config_deps)
                message += "  - " + module + "\n"
        }

        if (pkg_config_errors.len() > 0) {
            message += "\npkg-config diagnostics:\n"
            foreach (line in pkg_config_errors)
                message += "  " + line + "\n"
        }

        if (missing_packages.len() > 0) {
            message += "\nMissing target Debian packages requested by the manifest:\n"
            foreach (package_name in missing_packages)
                message += "  - " + package_name + "\n"
        }

        if (install_packages.len() > 0) {
            local host_packages = []
            local target_packages = []
            foreach (package_name in install_packages) {
                if (package_name.find(":" + deb_arch) != null)
                    this.append_unique(target_packages, package_name)
                else
                    this.append_unique(host_packages, package_name)
            }

            if (host_packages.len() > 0) {
                message += "\nOn Ubuntu, install the missing host build tools with:\n"
                message += "  sudo apt install " + host_packages.join(" ") + "\n"
            }

            if (target_packages.len() > 0) {
                if (opts.linux.deb.download) {
                    message += "\nThe Debian sysroot backend is enabled, so sqgipkg should fetch target packages into the private sysroot instead of installing them on the host.\n"
                    message += "Check the private repository index cache and sysroot resolver for:\n"
                    foreach (package_name in target_packages)
                        message += "  - " + package_name + "\n"
                } else {
                    message += "\nOn Ubuntu, install the target architecture and likely packages with:\n"
                    message += "  sudo dpkg --add-architecture " + deb_arch + "\n"
                    message += "  sudo apt update\n"
                    message += "  sudo apt install " + target_packages.join(" ") + "\n"
                }
            }
        }

        if (!deb_arch_enabled && !opts.linux.deb.download) {
            message += "\nApt is not configured for " + deb_arch + " packages yet. Run the dpkg --add-architecture and apt update commands above before apt install.\n"
        } else if (unavailable_apt_packages.len() > 0) {
            if (opts.linux.deb.download)
                message += "\nThe private Debian/Ubuntu repository indexes do not currently contain these suggested packages:\n"
            else
                message += "\nApt cannot currently see these suggested packages:\n"
            foreach (package_name in unavailable_apt_packages)
                message += "  - " + package_name + "\n"
            if (opts.linux.deb.download) {
                message += "For the private sysroot workflow, retry with --refresh-linux-deb-packages to refresh cached repository indexes, or check network access to Ubuntu package repositories.\n"
                message += "This workflow does not require adding " + deb_arch + " to host apt.\n"
            } else {
                message += "If apt says 'Unable to locate package', run `sudo apt update` after adding " + deb_arch + ".\n"
                local host_deb_arch = this.deb_arch_for_appimage_arch(this.machine_arch())
                message += "If it still fails, check that your Ubuntu sources provide " + deb_arch + " package indexes; third-party sources may need architecture filters so host and target repos do not conflict.\n"
                if (deb_arch == "arm64" && host_deb_arch == "amd64") {
                    message += "\nOn Ubuntu amd64 hosts, arm64 packages normally come from ports.ubuntu.com. Keep your normal archive.ubuntu.com/security.ubuntu.com sources limited to host architectures such as amd64/i386, then add an arm64-only source such as:\n"
                    message += "  /etc/apt/sources.list.d/ubuntu-arm64.sources\n"
                    message += "  Types: deb\n"
                    message += "  URIs: http://ports.ubuntu.com/ubuntu-ports/\n"
                    message += "  Suites: noble noble-updates noble-backports noble-security\n"
                    message += "  Components: main restricted universe multiverse\n"
                    message += "  Architectures: arm64\n"
                    message += "  Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg\n"
                    message += "Then run `sudo apt update` again.\n"
                } else if (deb_arch == "amd64" && host_deb_arch == "arm64") {
                    message += "\nOn Ubuntu arm64 hosts, amd64 packages normally come from archive.ubuntu.com/security.ubuntu.com while arm64 host packages normally come from ports.ubuntu.com. Keep ports sources limited to arm64, then add an amd64-only source such as:\n"
                    message += "  /etc/apt/sources.list.d/ubuntu-amd64.sources\n"
                    message += "  Types: deb\n"
                    message += "  URIs: http://archive.ubuntu.com/ubuntu/\n"
                    message += "  Suites: noble noble-updates noble-backports noble-security\n"
                    message += "  Components: main restricted universe multiverse\n"
                    message += "  Architectures: amd64\n"
                    message += "  Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg\n"
                    message += "Then run `sudo apt update` again.\n"
                }
            }
        }

        return message
    }

    function require_linux_cross_build_requirements(opts) {
        if (!this.linux_has_cross_build_work(opts)) return

        local deb_arch = this.linux_current_deb_arch(opts)
        local triplet = this.linux_current_triplet(opts)
        local missing_tools = []
        local missing_modules = []
        local missing_pkg_config_deps = []
        local pkg_config_errors = []
        local missing_packages = []
        local install_packages = []

        foreach (tool in [
            triplet + "-gcc",
            triplet + "-g++",
            triplet + "-ar",
            triplet + "-strip"
        ]) {
            if (!this.executable_available(tool)) {
                missing_tools.push(tool)
                local package_name = this.linux_tool_package(tool)
                if (package_name != null) this.append_unique(install_packages, package_name)
            }
        }

        if (!this.executable_available("pkg-config")) {
            missing_tools.push("pkg-config")
            this.append_unique(install_packages, "pkg-config")
        } else {
            foreach (module in this.linux_required_pkg_config_modules(opts)) {
                if (!this.linux_pkg_config_module_exists(opts, module)) {
                    missing_modules.push(module)
                    local error_text = this.linux_pkg_config_module_error(opts, module)
                    foreach (missing in this.linux_pkg_config_missing_modules(error_text))
                        this.append_unique(missing_pkg_config_deps, missing)
                    foreach (line in this.split_lines(error_text)) {
                        line = line.strip(" \t")
                        if (line != "" && !pkg_config_errors.contains(module + ": " + line))
                            pkg_config_errors.push(module + ": " + line)
                    }
                    this.linux_append_install_package(install_packages, this.linux_pkg_config_module_package(module, opts), deb_arch)
                }
            }
        }

        if (opts.linux.deb.packages.len() > 0 && !this.executable_available("dpkg-query")) {
            local all_in_sysroot = true
            foreach (package_name in opts.linux.deb.packages) {
                local package_for_arch = this.linux_package_name_for_arch(opts, package_name)
                if (!this.linux_deb_sysroot_package_installed(opts, package_for_arch))
                    all_in_sysroot = false
            }
            if (!all_in_sysroot) missing_tools.push("dpkg-query")
        } else {
            foreach (package_name in opts.linux.deb.packages) {
                local package_for_arch = this.linux_package_name_for_arch(opts, package_name)
                if (!this.linux_deb_sysroot_package_installed(opts, package_for_arch) &&
                        !this.linux_dpkg_package_installed(package_for_arch)) {
                    missing_packages.push(package_for_arch)
                    this.append_unique(install_packages, package_for_arch)
                }
            }
        }

        if (missing_tools.len() > 0 || missing_modules.len() > 0 || missing_packages.len() > 0) {
            local deb_arch_enabled = this.linux_deb_arch_enabled(deb_arch)
            local unavailable_apt_packages = this.linux_unavailable_apt_packages(opts, install_packages)
            this.fail(this.linux_cross_requirement_message(opts, missing_tools, missing_modules, missing_pkg_config_deps, pkg_config_errors, missing_packages, install_packages, deb_arch_enabled, unavailable_apt_packages))
        }
    }

    function linux_package_name_for_arch(opts, package_name) {
        if (package_name.find(":") != null) return package_name
        local deb_arch = this.linux_current_deb_arch(opts)
        return deb_arch == "" ? package_name : (package_name + ":" + deb_arch)
    }

    function linux_package_dest_for_file(opts, path) {
        path = this.normalize_package_path(path)
        if (path.ends_with(".a") || path.ends_with(".la")) return null

        local triplet = this.linux_current_triplet(opts)
        local usr_lib_triplet = "/usr/lib/" + triplet + "/"
        local lib_triplet = "/lib/" + triplet + "/"
        if (path.starts_with(usr_lib_triplet))
            return GLib.build_filenamev(["usr", "lib", path.slice(usr_lib_triplet.len())])
        if (path.starts_with(lib_triplet))
            return GLib.build_filenamev(["usr", "lib", path.slice(lib_triplet.len())])

        if (path.starts_with("/usr/lib/"))
            return GLib.build_filenamev(["usr", "lib", path.slice("/usr/lib/".len())])
        if (path.starts_with("/lib/"))
            return GLib.build_filenamev(["usr", "lib", path.slice("/lib/".len())])

        if (path.starts_with("/usr/share/")) {
            local rel = path.slice("/usr/share/".len())
            if (rel.starts_with("doc/") ||
                    rel.starts_with("man/") ||
                    rel.starts_with("info/") ||
                    rel.starts_with("lintian/"))
                return null
            return GLib.build_filenamev(["usr", "share", rel])
        }

        if (path.starts_with("/etc/"))
            return GLib.build_filenamev(["usr", "etc", path.slice("/etc/".len())])

        return null
    }

    function copy_file_to_appdir_dest(src, appdir, dest_rel, description) {
        dest_rel = this.relative_dest(dest_rel)
        local dest_abs = GLib.build_filenamev([appdir, dest_rel])
        this.mkdir_p(this.dirname(dest_abs))
        this.run_shell(
            "cp -aL " + this.shell_quote(src) + " " + this.shell_quote(dest_abs),
            "copying " + description
        )
    }

    function report_linux_package_dest(opts, dest_rel) {
        dest_rel = this.relative_dest(dest_rel)
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "lib", "gstreamer-1.0"]) + "/")) {
            if (dest_rel.ends_with(".so")) this.report_inc(opts, "gstreamer_plugins")
            return
        }
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "lib", "girepository-1.0"]) + "/")) {
            if (dest_rel.ends_with(".typelib")) this.report_inc(opts, "typelibs")
            return
        }
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "share", "glib-2.0", "schemas"]) + "/")) {
            if (dest_rel.ends_with(".xml")) this.report_inc(opts, "gsettings_schemas")
            return
        }
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "lib", "gio", "modules"]) + "/")) {
            if (dest_rel.ends_with(".so")) this.report_inc(opts, "gio_modules")
            return
        }
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "lib", "gdk-pixbuf-2.0"]) + "/")) {
            if (dest_rel.ends_with(".so")) this.report_inc(opts, "gdk_pixbuf_loaders")
            return
        }
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "share", "themes"]) + "/") ||
                dest_rel.starts_with(GLib.build_filenamev(["usr", "share", "icons"]) + "/") ||
                dest_rel.starts_with(GLib.build_filenamev(["usr", "share", "gtk-4.0"]) + "/") ||
                dest_rel.starts_with(GLib.build_filenamev(["usr", "lib", "gtk-4.0"]) + "/")) {
            this.report_inc(opts, "gtk_data")
        }
    }

    function linux_dependency_package_dest_selected(dest_rel, include_libraries) {
        dest_rel = this.relative_dest(dest_rel)
        local lib_prefix = GLib.build_filenamev(["usr", "lib"]) + "/"
        if (include_libraries && dest_rel.starts_with(lib_prefix)) {
            local lib_name = dest_rel.slice(lib_prefix.len())
            if (lib_name.find("/") == null &&
                    (lib_name.ends_with(".so") || lib_name.find(".so.") != null) &&
                    !this.linux_system_library(lib_name))
                return true
        }
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "lib", "girepository-1.0"]) + "/"))
            return dest_rel.ends_with(".typelib")
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "share", "glib-2.0", "schemas"]) + "/"))
            return dest_rel.ends_with(".xml")
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "lib", "gio", "modules"]) + "/"))
            return dest_rel.ends_with(".so")
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "lib", "gdk-pixbuf-2.0"]) + "/"))
            return true
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "lib", "gstreamer-1.0"]) + "/"))
            return dest_rel.ends_with(".so")
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "lib", "gstreamer1.0"]) + "/"))
            return true
        if (dest_rel.starts_with(GLib.build_filenamev(["usr", "share", "mime"]) + "/"))
            return true
        return false
    }

    function linux_development_file(path) {
        if (path.starts_with("/")) path = path.slice(1)
        if (path.starts_with("usr/include/")) return true
        foreach (suffix in [".h", ".hpp", ".a", ".la", ".pc", ".vapi", ".gir"])
            if (path.ends_with(suffix)) return true
        foreach (directory in ["/pkgconfig/", "/cmake/", "/gir-1.0/", "/vala/"])
            if (path.find(directory) != null) return true
        return false
    }

    function linux_package_dest_for_staging(opts, path, dependency_package, dependency_libraries) {
        local dest = this.linux_package_dest_for_file(opts, path)
        if (dest == null) return null
        if ("linux_ooblerg" in opts && this.linux_development_file(dest)) return null
        if (dependency_package && !this.linux_dependency_package_dest_selected(dest, dependency_libraries)) return null
        return dest
    }

    function stage_linux_package(opts, appdir, package_name, dependency_package = false, dependency_libraries = false) {
        local package_for_arch = this.linux_package_name_for_arch(opts, package_name)
        local file_list = this.linux_deb_sysroot_package_files(opts, package_for_arch)
        if (file_list == null) {
            local output = this.run_shell_output("dpkg-query -L " + this.shell_quote(package_for_arch))
            if (output == null)
                this.fail("Linux package is not installed or has no file list: " + package_for_arch)
            file_list = this.split_lines(output)
        }

        local sysroot = this.linux_current_sysroot(opts)
        if (sysroot != "") sysroot = this.strip_trailing_slashes(sysroot)

        local copied = 0
        foreach (path in file_list) {
            local dest = this.linux_package_dest_for_staging(opts, path, dependency_package, dependency_libraries)
            if (dest == null) continue
            local src = sysroot == "" ? path : GLib.build_filenamev([sysroot, this.normalize_package_entry(path)])
            if (Gio.File.new_for_path(src).query_file_type(Gio.FileQueryInfoFlags.none, null) != Gio.FileType.regular) continue

            this.copy_file_to_appdir_dest(src, appdir, dest, "Linux package file")
            this.report_linux_package_dest(opts, dest)
            copied++
        }

        if (copied == 0 && !dependency_package)
            this.report_warn(opts, "Linux package had no selected runtime files: " + package_for_arch)
        else if (copied > 0)
            this.info("copied " + copied + " file(s) from " + package_for_arch)
    }

    function stage_linux_packages(opts, appdir) {
        local packages = opts.linux.deb.packages
        local explicit_packages = {}
        local dependency_library_packages = {}
        if (opts.linux.deb.download) {
            foreach (package_name in packages)
                explicit_packages[this.linux_package_name_for_arch(opts, package_name)] <- true
        }
        if (opts.linux.deb.download && packages.len() > 0)
            packages = this.resolve_linux_deb_packages(opts, packages)

        if (opts.linux.deb.download) {
            foreach (package_name in packages) {
                local package_for_arch = this.linux_package_name_for_arch(opts, package_name)
                local package_base = this.split_once(package_for_arch, ":")[0]
                if (!package_base.starts_with("gir1.2-")) continue

                local output = this.linux_deb_package_depends(opts, package_for_arch)
                if (output == null) continue
                foreach (dep in this.linux_deb_dependency_packages_from_output(opts, output))
                    dependency_library_packages[this.linux_package_name_for_arch(opts, dep)] <- true
            }
        }

        foreach (package_name in packages) {
            local package_for_arch = this.linux_package_name_for_arch(opts, package_name)
            local dependency_package = opts.linux.deb.download &&
                !this.table_get(explicit_packages, package_for_arch, false)
            this.stage_linux_package(opts, appdir, package_name,
                dependency_package,
                dependency_package && this.table_get(dependency_library_packages, package_for_arch, false))
        }
    }

    function linux_system_library(name) {
        return name == "libc.so.6" ||
            name == "libm.so.6" ||
            name == "libdl.so.2" ||
            name == "libpthread.so.0" ||
            name == "librt.so.1" ||
            name == "libresolv.so.2" ||
            name == "libutil.so.1" ||
            name == "libanl.so.1" ||
            name.starts_with("ld-linux") ||
            name.starts_with("linux-vdso") ||
            name.starts_with("libnss_")
    }

    function linux_elf_needed(path) {
        local output = this.run_shell_output("LC_ALL=C readelf -d " + this.shell_quote(path))
        if (output == null) return []

        local out = []
        foreach (line in this.split_lines(output)) {
            local marker = "Shared library: ["
            local pos = line.find(marker)
            if (pos == null) continue
            local rest = line.slice(pos + marker.len())
            local end = rest.find("]")
            if (end == null) continue
            local name = rest.slice(0, end)
            if (name != "" && !out.contains(name)) out.push(name)
        }
        return out
    }

    function linux_bundled_library(appdir, name) {
        local libdir = GLib.build_filenamev([appdir, "usr", "lib"])
        if (!this.path_exists(libdir)) return null
        local output = this.run_shell_output("find " + this.shell_quote(libdir) + " -maxdepth 1 -name " + this.shell_quote(name) + " -print -quit")
        if (output == null) return null
        local lines = this.split_lines(output)
        return lines.len() == 0 ? null : lines[0]
    }

    function linux_library_search_dirs(opts) {
        local out = this.array_copy(opts.linux.library_dirs)
        local triplet = this.linux_current_triplet(opts)

        local roots = []
        if ("native_sdk" in opts) roots.push(opts.native_sdk)
        local config = this.table_get(opts, "linux_current", null)
        local sysroot = config == null ? "" : this.table_get(config, "sysroot", "")
        if (sysroot == "") sysroot = opts.linux.sysroot
        if (sysroot != "") roots.push(this.strip_trailing_slashes(this.abs_path(sysroot)))
        if (!("linux_ooblerg" in opts) && !this.linux_current_is_cross(opts)) roots.push("")

        foreach (root in roots) {
            foreach (rel in [
                "/usr/lib/" + triplet,
                "/usr/lib/" + triplet + "/blas",
                "/usr/lib/" + triplet + "/lapack",
                "/usr/lib/" + triplet + "/openblas-pthread",
                "/usr/lib/" + triplet + "/pulseaudio",
                "/usr/lib/" + triplet + "/libproxy",
                "/lib/" + triplet,
                "/lib/" + triplet + "/pulseaudio",
                "/usr/" + triplet + "/lib",
                "/usr/local/lib",
                "/usr/lib",
                "/lib"
            ]) {
                local dir = root + rel
                if (this.path_exists(dir) && !out.contains(dir)) out.push(dir)
            }
        }

        return out
    }

    function resolve_linux_library(opts, name) {
        foreach (dir in this.linux_library_search_dirs(opts)) {
            local candidate = GLib.build_filenamev([dir, name])
            if (this.path_exists(candidate)) return candidate
        }
        return null
    }

    function linux_elf_files(appdir) {
        local dirs = []
        foreach (rel in [
            GLib.build_filenamev(["usr", "bin"]),
            GLib.build_filenamev(["usr", "lib"])
        ]) {
            local dir = GLib.build_filenamev([appdir, rel])
            if (this.path_exists(dir)) dirs.push(this.shell_quote(dir))
        }
        if (dirs.len() == 0) return []
        local command = "find"
        foreach (dir in dirs)
            command += " " + dir
        command += " -type f -print"
        return this.optional_command_output(command)
    }

    function copy_linux_dependency_library(opts, appdir, name, src) {
        local dest = GLib.build_filenamev([appdir, "usr", "lib", name])
        if (this.path_exists(dest)) return dest
        this.require_elf_appimage_arch(src, opts.appimage_arch, "Linux library dependency " + name)
        this.mkdir_p(this.dirname(dest))
        this.run_shell(
            "cp -aL " + this.shell_quote(src) + " " + this.shell_quote(dest),
            "copying Linux shared library dependency"
        )
        this.report_inc(opts, "libraries")
        return dest
    }

    function copy_linux_elf_dependencies(opts, appdir) {
        if (!opts.linux.copy_dependencies) return
        if (!this.executable_available("readelf")) {
            this.report_warn(opts, "readelf not found; Linux ELF dependency copy skipped")
            return
        }

        local queue = this.linux_elf_files(appdir)
        local scanned = {}
        local missing = []
        local copied = 0

        while (queue.len() > 0) {
            local path = queue[0]
            queue.remove(0)

            if (this.table_get(scanned, path, false)) continue
            scanned[path] <- true

            foreach (needed in this.linux_elf_needed(path)) {
                if (this.linux_system_library(needed)) continue

                local bundled = this.linux_bundled_library(appdir, needed)
                if (bundled != null) {
                    if (!this.table_get(scanned, bundled, false)) queue.push(bundled)
                    continue
                }

                local resolved = this.resolve_linux_library(opts, needed)
                if (resolved != null) {
                    local copied_path = this.copy_linux_dependency_library(opts, appdir, needed, resolved)
                    copied++
                    queue.push(copied_path)
                } else if (!missing.contains(needed)) {
                    missing.push(needed)
                }
            }
        }

        if (copied > 0)
            this.info("copied " + copied + " recursively resolved Linux ELF dependency/dependencies")

        if (missing.len() && "linux_ooblerg" in opts)
            this.fail("Linux Ooblerg dependencies are missing from the Ubuntu 24.04 SDK: " + missing.join(", ") + "; add the corresponding Ubuntu packages to linux.packages")
        foreach (name in missing)
            this.report_warn(opts, "Linux ELF dependency could not be resolved for " + opts.appimage_arch + ": " + name)
    }

}

return { SqgiPkgLinuxDeps = SqgiPkgLinuxDeps }

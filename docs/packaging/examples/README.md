# Example apps for sqgipkg3

Each example has its own `sqgipkg.json`. Download the two files for one app
and keep the paths below. From a checkout you can also copy the `hello` or
`window` directory out of `docs/packaging/examples/`. Run the commands from
the directory containing that app's manifest.

## Console greeting

Save [main.nut](hello/main.nut) and [sqgipkg.json](hello/sqgipkg.json)
in the same directory. This example prints a line and exits. Its Windows
target keeps a console open for standard output.

```sh
sqgi main.nut
sqgipkg3 explain -p linux --json
sqgipkg3 check -p windows --json
```

The Linux plan lists two AppImages. The Windows plan selects a portable
directory. Follow [Build and launch](../README.md#build-and-launch) for
the commands to run one of them.

## GTK window

Save [sqgipkg.json](window/sqgipkg.json) at the project root and
[main.nut](window/src/main.nut) in its `src` subdirectory. The app opens
a GTK 4 window with a **Close** button. Keep the application ID in the
manifest and `Gtk.Application.new` in sync when adapting the example.

```text
window/
  sqgipkg.json
  src/
    main.nut
```

With GTK 4 and its introspection data installed, check and run it locally.

```sh
sqgicheck src/main.nut
sqgi src/main.nut
```

Choose the build that matches your destination.

| Destination | Build command | Expected output |
| --- | --- | --- |
| Linux x86-64 | `sqgipkg3 build -p linux -a x86_64` | AppImage in `dist-linux-x86_64/` |
| Linux ARM64 | `sqgipkg3 build -p linux -a aarch64` | AppImage in `dist-linux-aarch64/` |
| Windows x86-64 | `sqgipkg3 build -p windows` | NSIS installer in `dist-windows-x86_64/` |
| Android phone | `sqgipkg3 build -p android -a arm64-v8a` | Debug APK in `dist-android-arm64-v8a/` |
| Android emulator | `sqgipkg3 build -p android -a x86_64` | Debug APK in `dist-android-x86_64/` |

See the [desktop requirements](../desktop.md) or
[Android setup](../android.md#first-app-on-ubuntu-2404) before building.
For a Windows folder, change `targets.windows.format` to `"dir"`. For one
bundle containing both Android ABIs, set `targets.android.format` to `"aab"`
and omit `-a`.

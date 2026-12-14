# Images, translations, icons and themes

A picture on a button, the icon beside the application in a launcher and a
named GTK icon can all use the same artwork. Each has a different lookup
path. Choose the setting based on who will read the file.

| What you want | Where to declare it | How it gets used |
| --- | --- | --- |
| A photo, SVG, UI file, stylesheet or translation catalog | `assets` | Your app opens a path under the packaged app root. |
| An AppImage or Android launcher icon | Top-level `icon` | The packager prepares the platform icon during the build. |
| A Windows launcher or NSIS icon | `targets.windows.installer.icon` | The Windows resource compiler and installer use an ICO file. |
| A named icon such as `document-open-symbolic` | `gtk.icon_theme` or an icon search path | GTK looks up the icon by name. |
| A GTK theme or dark preference | `gtk.theme`, `gtk.dark` or `targets.windows.gtk` | The desktop launcher and GTK settings select an available theme. |
| App-specific colors, spacing and typography | CSS in `assets` | Load a CSS provider and add style classes to your widgets. |

## Run the Postcard example

Postcard displays a sunrise, selects a greeting from a JSON catalog and
loads a stylesheet. The SVG also serves as the Linux and Android app icon.

![Postcard preview showing the sunrise and French greeting Bonjour !](postcard-fr.png)

Copy `docs/packaging/examples/postcard/` from a checkout, or download these
files into a new directory, keeping the paths shown.

| File | Purpose |
| --- | --- |
| [sqgipkg.json](examples/postcard/sqgipkg.json) | Complete schema v3 manifest |
| [src/main.nut](examples/postcard/src/main.nut) | GTK 4 application |
| [images/sunrise.svg](examples/postcard/images/sunrise.svg) | Square artwork |
| [i18n/labels.json](examples/postcard/i18n/labels.json) | English, French and Spanish greetings |
| [styles/postcard.css](examples/postcard/styles/postcard.css) | Styles for the card and its label |

From the directory containing `sqgipkg.json`, try the source version on
Linux with GTK 4 and SVG support installed. Then build and run the AppImage.

```sh
sqgicheck src/main.nut
LANGUAGE=fr_CA:en sqgi src/main.nut
sqgipkg3 check -p linux -a x86_64 --json
sqgipkg3 build -p linux -a x86_64
LANGUAGE=es_MX:en APPIMAGE_EXTRACT_AND_RUN=1 ./dist-linux-x86_64/Postcard.AppImage
```

Close each window before starting the next one. The first greeting should
be **Bonjour !** and the packaged one **¡Buenos días!**. Use `LANGUAGE=de`
to try the English fallback. See [Linux and Windows](desktop.md) and
[Android setup](android.md#first-app-on-ubuntu-2404) for host requirements.

## Map source files to package paths

The example's manifest uses three forms of asset rule.

```json
{
  "schema_version": 3,
  "name": "Postcard",
  "id": "org.example.postcard",
  "entry": "src/main.nut",
  "features": ["gtk4", "svg"],
  "icon": "images/sunrise.svg",
  "assets": [
    { "from": "images", "include": ["*.svg", "*.png"], "exclude": ["draft-*"] },
    "i18n",
    { "from": "styles/postcard.css", "to": "styles" }
  ],
  "gtk": { "icon_theme": "Adwaita" },
  "targets": {
    "linux": { "arches": ["x86_64", "aarch64"] },
    "windows": { "format": "dir", "gtk": { "dark": true } },
    "android": { "arches": ["arm64-v8a", "x86_64"], "format": "apk" }
  }
}
```

`from` is relative to the manifest directory, even when `entry` is under
`src/`. The packager adds the platform's app root to `to`. Leave off
prefixes such as `usr/share/sqgi/app`.

| Input | Result relative to the app root |
| --- | --- |
| `images/sunrise.svg` | `images/sunrise.svg` |
| `images/draft-banner.svg` | Excluded by `draft-*` |
| `images/photos/dawn.png` | Skipped because `*.png` matches one level |
| `i18n/labels.json` | `i18n/labels.json` and any other files below `i18n/` |
| `styles/postcard.css` | `styles/postcard.css`. Other files in `styles/` are skipped. |

- **Directory shorthand** such as `"i18n"` copies the entire directory tree.
  Keep source-only material out of that directory or add a filter.
- **Filters** match relative paths below `from`. Use `**/*.png` to include
  nested images and `drafts/**` to skip a subtree. An exclusion wins over an
  inclusion. The default include list is `["**"]`.
- **Single files** keep their basename. Set `to` to the destination
  **directory**. For example, `{"from": "art/logo.png", "to": "images"}`
  produces `images/logo.png`. Omitting `to` uses the input path as a
  directory, which can produce `art/logo.png/logo.png`.
- **Optional inputs** can use `{"from": "extras", "optional": true}`.
  A required rule with a missing source or zero matching files fails.
  Keep essential images, CSS and catalogs required.

If you rename a directory with `to`, use the **destination** path in packaged
code. Keep the same layout in your source tree or handle the difference in
your development launcher.

## Load an image at runtime

A desktop shortcut may start the app outside its installation directory.
Resolve assets against `import("system").paths.app_share`. When running the
source directly, Postcard expects the project root as its working directory.

```squirrel
local GLib = import("GLib")
local Gtk = import("Gtk", "4.0")
local root = import("system").paths.app_share
if (!root) root = GLib.get_current_dir()

local function asset(folder, name) {
    return GLib.build_filenamev([root, folder, name])
}
```

Inside the GTK activation handler, load the picture by filename.

```squirrel
local picture = Gtk.Picture.new_for_filename(asset("images", "sunrise.svg"))
picture.set_vexpand(true)
card.append(picture)
```

The same call works with a PNG. `gtk4` includes desktop SVG loading support.
Add `svg` for Android SVG decoding. The build host also needs a working
GdkPixbuf SVG loader to convert a vector **launcher** icon. On Ubuntu,
install `gir1.2-gdkpixbuf-2.0` and `librsvg2-common` if that step fails.

| Where to inspect the package | Example path |
| --- | --- |
| Extracted AppImage | `squashfs-root/usr/share/sqgi/app/images/sunrise.svg` |
| Windows portable directory | `Postcard/share/sqgi/app/images/sunrise.svg` |
| Inside the APK archive | `assets/application/source/images/sunrise.svg` |

On Android the launcher sets the app root to the deployed files. Use the
same helper there. Archive member names are for inspection only. Starting
with SQGI 0.3.22, `sqgipkg3 preview -p android` also points `app_share`
and `app_resources` at the staged Android files. Older installed wrappers
can leave `app_share` pointing at the packager's installation.

## Translations

### Small Squirrel apps

The example ships [labels.json](examples/postcard/i18n/labels.json) as UTF-8.
Each language has the same message keys. Pick the first language present in
the catalog from [GLib's ordered preferences](https://docs.gtk.org/glib/func.get_language_names.html).
Keep an explicit fallback for users whose language is absent.

```squirrel
local labels = sqgi.json.parse(GLib.file_get_contents(asset("i18n", "labels.json")))
local text = labels.en
foreach (lang in GLib.get_language_names()) {
    if (lang in labels) {
        text = labels[lang]
        break
    }
}
```

Use `text.greeting` for both the window title and its label. For example,
a Canadian French preference can match `fr` when the catalog has no
`fr_CA` entry. This example selects a complete set of labels at startup.
If your catalogs are partial, fall back per message too.

### GNU gettext catalogs

If the app already uses gettext, keep the editable `.po` files in your
source tree. Compile each language before invoking `sqgipkg3`. For the
domain `postcard` and French locale, run the following with GNU gettext
installed and a translated `po/fr.po` available.

```sh
mkdir -p locale/fr/LC_MESSAGES
msgfmt --check -o locale/fr/LC_MESSAGES/postcard.mo po/fr.po
```

Add this rule to your existing `assets` array.

```json
{ "from": "locale", "include": ["*/LC_MESSAGES/*.mo"] }
```

The resulting file is `locale/fr/LC_MESSAGES/postcard.mo` under the app
root. Have your gettext integration bind the domain `postcard` to the
absolute **locale directory**, such as `asset("locale", "")`, before
translating messages. In native code use `bindtextdomain("postcard", locale_dir)`.
See the [GNU gettext manual](https://www.gnu.org/software/gettext/manual/gettext.html)
for catalog lookup and plural forms.

Copying a catalog alone does not bind a domain, translate GTK labels or
localize an NSIS installer. If a Meson or CMake project already installs
catalogs under `share/locale`, use [native installation staging](desktop.md#native-entry-apps-and-native-modules)
and bind to that installed location. Avoid shipping a second copy under
the app root.

## Application and widget icons

- **Linux** uses the top-level `icon` in the AppImage desktop entry.
  The packager installs the artwork under the application ID in the
  `hicolor` icon tree. For SVG it also renders a PNG for the AppImage.
- **Android** renders the top-level icon to a PNG resource and references
  it from the Android application manifest. Use square artwork and inspect
  the launcher on a device.
- **Windows** uses `targets.windows.installer.icon` for the NSIS icon and
  for the generated executable launcher when built with MinGW and
  `windres`. Supply a Windows `.ico` file. The top-level SVG does not
  substitute for it.

For an installer, replace the sample's `targets.windows` object with the
following and supply the ICO alongside the SVG.

```json
{
  "format": "installer",
  "installer": { "icon": "images/postcard.ico" }
}
```

If the app displays the launcher artwork in a widget, also include it in
`assets`. Postcard deliberately uses the same SVG in both places.

For a **named GTK icon**, either use an icon provided by the active theme,
or add your own search directory. For example, put `org.example.postcard.svg`
under `icons/hicolor/scalable/apps/`, include `"icons"` in `assets`, and
register the parent of `hicolor` after creating the window.

```squirrel
local icons = Gtk.IconTheme.get_for_display(window.get_display())
icons.add_search_path(GLib.build_filenamev([root, "icons"]))
local badge = Gtk.Image.new_from_icon_name("org.example.postcard")
```

Use the name without its extension. For a complete custom icon theme,
include its `index.theme` and the directories it lists. See
[GTK icon search paths](https://docs.gtk.org/gtk4/method.IconTheme.add_search_path.html)
and the [icon theme layout](https://specifications.freedesktop.org/icon-theme/latest/).

## GTK themes and application CSS

Use `gtk.theme` to select an available desktop widget theme and
`gtk.icon_theme` to choose the icon set. `gtk.dark` requests a dark
appearance. `targets.windows.gtk` can specialize the desktop settings.
For example, Postcard requests dark mode only on Windows. With the current
launcher a top-level `dark: true` also enables it on Windows, even if the
Windows value is false.

### Bundle a named desktop theme

The launcher writes GTK settings. The theme itself must be installed or
bundled. Copying `themes/Ocean` as an asset puts it below the app root,
outside the usual GTK theme location.

For example, suppose a native desktop project's source tree contains
`themes/Ocean/gtk-4.0/gtk.css` and the images it uses. In that project's
`CMakeLists.txt` install the entire theme directory.

```cmake
install(DIRECTORY themes/Ocean DESTINATION share/themes)
```

Enable [`install_to_staging`](desktop.md#native-entry-apps-and-native-modules)
on the corresponding `native` entry. The installed theme should appear
under `usr/share/themes/Ocean` on Linux or `share/themes/Ocean` on Windows.
Select it with this top-level manifest fragment.

```json
{ "gtk": { "theme": "Ocean", "icon_theme": "Adwaita" } }
```

### Style a Squirrel app with CSS

For app-specific styling, use a CSS asset on all three platforms.
[Postcard's stylesheet](examples/postcard/styles/postcard.css) scopes its
rules to the Postcard window and card. Inside the activation handler,
after creating the window and the card, load the file and apply the classes.

```squirrel
local css = Gtk.CssProvider.new()
css.load_from_path(asset("styles", "postcard.css"))
Gtk.StyleContext.add_provider_for_display(window.get_display(), css,
    Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
window.add_css_class("postcard-window")
card.add_css_class("postcard")
```

The [provider applies to the display](https://docs.gtk.org/gtk4/type_func.StyleContext.add_provider_for_display.html),
so the classes keep these rules off unrelated widgets. Include any images
and other stylesheets referenced by the CSS and preserve their relative layout.

The sample requests `"DejaVu Sans", sans-serif`. It can use an installed
DejaVu Sans or fall back to the platform's sans-serif font. A CSS family name
does not install a font. If you ship your own font on Windows, see the
[Windows font settings](desktop.md#gtk-settings).

## Check the result

1. Run `sqgipkg3 check -p linux -a x86_64 --json` or select your target.
   Inspect `configurations[].files` and the file diagnostics. A valid rule
   can still omit a file your program needs.
2. Build the package. From a scratch directory run
   `/path/to/Postcard.AppImage --appimage-extract`, inspect the portable
   Windows folder, or list the APK with `unzip -l`. Compare the paths with
   the table above. Check that drafts and editable catalogs stayed out.
3. Launch outside the project tree. Try a translated language and an
   unsupported one. Verify the picture, widget colors and platform launcher
   icon separately. Use [Android deployment](android.md#deploying-and-updating-an-app)
   to check the app on a phone or emulator.

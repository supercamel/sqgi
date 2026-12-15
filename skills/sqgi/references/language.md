# Squirrel and GI

- A script can `return` a value. Use `local helper = import("helper.nut")`. Module imports are cached. Return a factory for independent mutable state.
- Use `local` for locals, `<-` to create a table slot, `=` to update it, `"key" in t` to test presence. A missing member can throw. Use `foreach (i, value in rows)`. Array indices start at zero.
- `@(x) x + 1` is an expression closure. Use `function(x) { return x + 1 }` for statements. Async functions return tasks. Always observe failures with `await` inside an async function or attach a `.catch(function(e) { ... })`.
- `import("Gtk", "4.0")` selects a GI version. Namespaces are case sensitive. Use `Gtk.Box.new(Gtk.Orientation.vertical, 8)`, `widget.set_sensitive(false)`, and `widget.connect("clicked", function() { ... })`. SQGI omits the emitting object. Capture the widget in the closure.
- For `SQGI103`, check the actual Squirrel argument count, including default parameters. GI array lengths may be inferred and OUT parameters can change the return shape. Consult a working SQGI call before copying a C or Python signature.
- Strings can include NUL bytes. `GLib.Bytes.new(data)` copies a binary string. Bound reads and handle both EOF and cancellation.

[Language chapters](https://sqgi.readthedocs.io/en/latest/language/00-chapter-map/) · [Diagnostics](https://sqgi.readthedocs.io/en/latest/sqgicheck/)

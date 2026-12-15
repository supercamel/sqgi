---
name: sqgi
description: Build, edit, test and debug SQGI Squirrel applications (.nut) using GObject Introspection, GLib, Gio, GTK 4, Squeeze or sqsql. Use for SQGI language and binding questions, desktop and HTTP apps, and database integration. For packaging alone prefer sqgipkg.
---

# Develop an SQGI application

Start from the project's entry file, manifest and tests. Keep its existing launch model. A Squeeze CLI module returns a registration function, whereas a standalone executable owns its main loop.

## Find the running environment

Run `sqgi --version`. From a trusted directory, run `sqgi /path/to/this/skill/scripts/doctor.nut` with the relevant selectors, for example `--gtk --squeeze --sqlite`. The JSON report includes the running executable, the actual module root, installed tool paths and requested probes. An empty directory helps distinguish installed modules from checkout copies. The SQLite probe runs a parameterized query in memory. Add `--worker` to verify async SQLite. This executes installed modules.

A bare `import("name.nut")` checks the working directory, the importing script’s directory, then `SQGI_APP_SHARE` before the installed module at `name/name.nut`. Run from a trusted working directory. Use `import("system").paths` for locations. A checkout may have a different SQGI prefix from the one on PATH. Check which interpreter the launcher uses before changing code.

## Choose just the relevant recipe

- [Squirrel and GI](references/language.md) covers syntax, signal arity, task lifetimes and binding differences.
- [GTK and Gio](references/desktop.md) covers activation, main loops and native I/O.
- [HTTP and SQL](references/data.md) covers Squeeze route contracts, placeholders and connection ownership.

Check the installed version and existing examples before assuming a method name. For complete examples, see [Proofsheet](https://github.com/supercamel/sqgi/tree/master/apps/proofsheet) for a local image CLI, [Patchbay](https://github.com/supercamel/squeeze/tree/main/apps/patchbay) for authenticated HTTP and async SQLite, and [Stockroom](https://github.com/supercamel/sqsql/tree/main/apps/stockroom) for GTK, SQLite and HTTP. The [SQGI](https://sqgi.readthedocs.io/en/latest/llms.txt), [Squeeze](https://squeeze.readthedocs.io/en/latest/llms.txt) and [sqsql](https://sqsql.readthedocs.io/en/latest/llms.txt) indexes link to focused topics. Use the matching checkout's `docs/` offline.

## Close the loop

1. Run `sqgicheck --format=json main.nut` with the real entry point. Include files reached by dynamic imports explicitly. Use `--summary` to see unknowns. Fix the first concrete diagnostic and rerun.
2. Exercise the feature through the real launcher. Test one failure path, verify output and check shutdown. For a database write, reopen the store and verify the change. Keep test state separate from user data.
3. When packaging is requested, use the sqgipkg skill if available. For v3, run `sqgipkg3 check --json` and build with the same platform and architecture. Launch the result away from the source tree. A passing static check cannot verify runtime modules or worker discovery.

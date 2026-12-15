# Build an app with a coding agent

Start with a small working program. Give the agent an entry point, an observable change and a way to check it. The [SQGI skill](https://github.com/supercamel/sqgi/tree/master/skills/sqgi) contains Squirrel and GI recipes, a local environment check and pointers to Squeeze and sqsql.

## Install the skill

From a trusted SQGI checkout on Linux or macOS, copy the whole directory once. If the destination exists, compare it with the checkout before updating.

~~~sh
skills="${CODEX_HOME:-$HOME/.codex}/skills"
mkdir -p "$skills"
test -e "$skills/sqgi" || cp -R skills/sqgi "$skills/"
~~~

On Windows, copy `skills\sqgi` into the `skills` directory under `CODEX_HOME`, which defaults to `.codex` in your user profile. Start a new Codex session and mention `$sqgi`. Other assistants can read [SKILL.md](https://github.com/supercamel/sqgi/blob/master/skills/sqgi/SKILL.md) directly.

## Check the environment

Install SQGI and the modules you plan to use first. Run the following from an empty trusted directory to check the installation without local scripts taking precedence.

~~~sh
sqgi --version
sqgi "$skills/sqgi/scripts/doctor.nut"
sqgi "$skills/sqgi/scripts/doctor.nut" --gtk --squeeze --sqlite --worker
~~~

Select only the probes your project needs. Read the JSON on standard output. A failed probe returns a nonzero exit code. Compare `executable` and `modules` with your intended installation. The GTK check loads the namespace without opening a window. The worker check runs a parameterized query in a separate SQGI process. The tool paths are informational.

## Supply focused context

Each repository has an `AGENTS.md` with the local test commands. Each handbook publishes a short topic index and a combined Markdown copy with runnable snippets. For offline use, build the docs and read both files from the site directory.

| Project | Topic index | Combined handbook |
| --- | --- | --- |
| SQGI | [llms.txt](https://sqgi.readthedocs.io/en/latest/llms.txt) | [llms-full.txt](https://sqgi.readthedocs.io/en/latest/llms-full.txt) |
| Squeeze | [llms.txt](https://squeeze.readthedocs.io/en/latest/llms.txt) | [llms-full.txt](https://squeeze.readthedocs.io/en/latest/llms-full.txt) |
| sqsql | [llms.txt](https://sqsql.readthedocs.io/en/latest/llms.txt) | [llms-full.txt](https://sqsql.readthedocs.io/en/latest/llms-full.txt) |

## Try a change

Copy one application to an empty working directory. Read its README and run the baseline tests. Try one prompt per fresh session.

- [Proofsheet](https://github.com/supercamel/sqgi/tree/master/apps/proofsheet) — “Allow two or four columns. Keep the default layout unchanged. Test a partly filled last row, a transparent input and an invalid column count.”
- [Patchbay](https://github.com/supercamel/squeeze/tree/main/apps/patchbay) — “Add a low-priority issue counter. Keep it accurate when I edit, delete or filter issues in either view. Verify it on the disposable board.”
- [Stockroom](https://github.com/supercamel/sqsql/tree/main/apps/stockroom) — “Show the count of items with exactly one unit on both screens. Keep names private. Check the HTTP response before and after an edit.”
- A new `squeeze new notes` project — “Add GET /api/health returning a boolean ok field. Declare the response schema, extend test.nut and verify a real request on loopback.”

Run [sqgicheck](sqgicheck.md), the app tests and one live interaction. Record the runtime version, first failing command, whether the agent corrected it unaided, and the final pass or failure. Repeat from the same initial files without the skill to see which examples or diagnostics actually help. Turn repeated mistakes into small regression tests before expanding the recipes.

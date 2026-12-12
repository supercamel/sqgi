#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 ]]; then
  echo "Usage: corpus.sh /path/to/sqgicheck SOURCE_DIR" >&2
  exit 2
fi

SQGICHECK="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
SOURCE_DIR="$(cd "$2" && pwd)"
mapfile -t DEMOS < <(find "${SOURCE_DIR}/demo" -type d -name .sqgipkg -prune -o -type f -name '*.nut' -print | sort)
[[ ${#DEMOS[@]} -gt 0 ]] || {
  echo "sqgicheck corpus: no demo files found" >&2
  exit 2
}

WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/sqgicheck-corpus.XXXXXX")"
trap 'rm -rf "${WORK_DIR}"' EXIT
set +e
"${SQGICHECK}" --format=json "${DEMOS[@]}" >"${WORK_DIR}/result.json"
STATUS=$?
set -e
python3 - "${WORK_DIR}/result.json" "${STATUS}" "${#DEMOS[@]}" <<'PY'
import json, pathlib, sys
path, status, count = pathlib.Path(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3])
try:
    diagnostics = json.loads(path.read_text())
except Exception as error:
    raise SystemExit(f"sqgicheck corpus: invalid JSON: {error}")
optional = {"Gtk", "Gdk", "GdkPixbuf", "Gst", "Soup", "cairo"}
skipped = set()
external_imports = 0
unreviewed = []
for item in diagnostics:
    message = item.get("message", "")
    namespace = None
    prefix = "GI namespace '"
    if item.get("code") == "SQGI100" and message.startswith(prefix):
        tail = message[len(prefix):]
        namespace = tail.split("'", 1)[0]
    # These drivers run with an external RouteTastic checkout as their import
    # root. Only its unresolved src/ imports are expected here; retain every
    # other diagnostic, including syntax and compiler-API errors.
    driver = "/demo/benchmarks/routetastic/" in pathlib.Path(item.get("path", "")).as_posix()
    if (driver and item.get("code") == "SQGI110" and
            message.startswith("local import 'src/") and
            message.endswith("' could not be resolved")):
        external_imports += 1
    elif (namespace, pathlib.Path(item.get("path", "")).as_posix().split("/demo/")[-1]) in {
        ("SqAndroid", "gstreamer-camera-android/src/main.nut"),
        ("SqAndroid", "phone-sensors-android/src/main.nut"),
        ("GWorldSceneGtk4", "gworldscene-android/src/world.nut"),
    }:
        skipped.add(namespace)
    elif namespace in optional:
        skipped.add(namespace)
    else:
        unreviewed.append(item)
if unreviewed or (status not in (0, 1)):
    for item in unreviewed:
        print(f"{item['path']}:{item['line']}:{item['column']}: "
              f"{item['code']}: {item['message']}", file=sys.stderr)
    raise SystemExit("sqgicheck corpus: unreviewed demo diagnostic(s)")
suffix = ""
if skipped:
    suffix = "; optional typelibs unavailable: " + ", ".join(sorted(skipped))
if external_imports:
    suffix += f"; {external_imports} external RouteTastic imports require its checkout"
print(f"sqgicheck corpus: {count} demos clean{suffix}")
PY

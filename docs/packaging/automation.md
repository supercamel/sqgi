# Automate sqgipkg3 builds

Run one platform per invocation. Use the same manifest, platform,
architecture and variant for planning, checking and building. The following
POSIX script builds one Linux AppImage using the [console example](examples/README.md#console-greeting).
Save it beside `sqgipkg.json` as `build-linux.sh` and run `sh build-linux.sh`.

```sh
#!/bin/sh
set -eu
cd "$(dirname "$0")"
set -- -p linux -a x86_64
sqgicheck main.nut
sqgipkg3 check "$@" --json
sqgipkg3 build "$@"
test -x dist-linux-x86_64/Hello.AppImage
APPIMAGE_EXTRACT_AND_RUN=1 ./dist-linux-x86_64/Hello.AppImage
```

Update the entry path and launch test for your app. For a GUI, exercise
a window on a graphical runner or under a virtual display. A short-lived
console test is usually easier to run in CI.

## Plan and check

`explain --json` returns the selected `platform` and a `configurations`
array. Each configuration has a `target`, `architecture` and `output`.
Read all entries when building multiple architectures. `check --json`
also provides diagnostics. Inspect `ok`, the exit status, and diagnostic
`path` and `message` fields. An early schema error can omit `configurations`.

`build` prints progress and logs. Use `-v` for additional detail and
`--keep-staging` when inspecting intermediate files. Wait for the process
to exit before collecting results. If an unattended runner needs to poll,
follow the interval printed by the CLI. First builds can spend time fetching
and compiling dependencies without printing progress.

## Lock dependency inputs

For each distributed target, run the initial build with `--write-lock`.
Review and retain `sqgipkg.lock.json` beside the manifest. On later builds
use `--locked` to check the recorded inputs.

```sh
sqgipkg3 build -p linux -a x86_64 --write-lock
sqgipkg3 build -p linux -a x86_64 --locked
```

Add other targets to the same lock sequentially. Concurrent writers can
overwrite one another. The lock records the manifest digest, so even an
edit to formatting can require regeneration. After a manifest change,
review the inputs and regenerate all required targets before turning
`--locked` back on. Pick only one lock flag per build.

`--offline` restricts dependency downloads and needs a prepared cache.
`--refresh` requests updated package metadata. A lock checks recorded
inputs. It cannot guarantee byte-identical packages across hosts.

## Collect the artifacts

After a successful build, read `sqgipkg-build.json` in each resolved output
directory. The singular `artifact` field points to the produced file or
directory. File reports include `artifact_sha256`. For a portable Windows
directory, archive the whole directory. Avoid uploading the entire build
tree, which can include toolchains, caches or intermediate files.

The following Python snippet checks the output of the example above.

```python
import hashlib
import json
from pathlib import Path

report = Path("dist-linux-x86_64/sqgipkg-build.json")
result = json.loads(report.read_text(encoding="utf-8"))
artifact = Path(result["artifact"])
with artifact.open("rb") as stream:
    actual = hashlib.file_digest(stream, "sha256").hexdigest()
if actual != result["artifact_sha256"]:
    raise SystemExit("AppImage digest mismatch")
print(artifact)
```

This snippet uses Python 3.11 or later. Give each CI job a fresh output
directory so a stale report cannot be mistaken for a new build.
The v1/v2 `--build-result` option is unavailable in `sqgipkg3`.

## GitHub Actions example

On a self-hosted Linux x86-64 runner with SQGI and packaging dependencies
installed, these job steps run the example and retain the AppImage.
Check in `build-linux.sh` with the app. Use the project root as the working
directory or adjust the paths to match your repository.

```yaml
steps:
  - uses: actions/checkout@v4
  - name: Build and run the console sample
    run: sh build-linux.sh
  - uses: actions/upload-artifact@v4
    with:
      name: hello-linux-x86_64
      path: dist-linux-x86_64/Hello.AppImage
      if-no-files-found: error
```

Restore executable permissions with `chmod +x Hello.AppImage` after
downloading an artifact if needed. See [Android signing](android.md#signing)
for release variants and CI signing inputs.

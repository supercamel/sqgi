"""Check the installed skill layout and Squirrel recipes from an empty directory."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(sys.argv[1]).resolve()

with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    skill = work / "skills" / "sqgi"
    shutil.copytree(ROOT / "skills" / "sqgi", skill)
    modules = work / "empty"
    modules.mkdir()
    env = dict(os.environ, SQGI_APP_SHARE=str(modules))

    def run(tool, *args, status=0):
        result = subprocess.run([BUILD / tool, *args], cwd=work, env=env,
                                capture_output=True, text=True, timeout=20)
        assert result.returncode == status, result
        return result.stdout

    doctor = skill / "scripts" / "doctor.nut"
    report = json.loads(run("sqgi", doctor, "--gtk"))
    assert report["ok"] and report["probes"] == {"gio": True, "gtk": 4}, report
    assert Path(report["modules"]) == modules, report
    report = json.loads(run("sqgi", doctor, "--sqlite", "--unknown", status=1))
    assert not report["ok"] and not report["probes"]["sqlite"], report
    assert [e["probe"] for e in report["errors"]] == ["sqlite", "arguments"], report

    recipes = []
    for source in (skill / "references").glob("*.md"):
        for index, snippet in enumerate(re.findall(r"^```squirrel\n(.*?)^```$",
                                                    source.read_text(encoding="utf-8"), re.M | re.S)):
            path = work / f"{source.stem}-{index}.nut"
            path.write_text(snippet, encoding="utf-8")
            recipes.append(path)
    assert len(recipes) >= 2
    run("sqgicheck", *recipes)
    print(f"PASS doctor success and failure reports and {len(recipes)} Squirrel recipes")

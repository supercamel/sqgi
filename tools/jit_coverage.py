"""Report GCC coverage of the bytecode JIT linked into sqgi-core."""
import argparse
import json
from collections import defaultdict
from pathlib import Path
import subprocess


def collect(build):
    directory = build / "CMakeFiles/sqgi-core.dir/Squirrel3/squirrel/jit"
    files = defaultdict(lambda: ({}, {}, {}))
    for obj in sorted(directory.glob("*.gcno")):
        report = json.loads(subprocess.check_output(["gcov", "-jbt", obj]))
        for source in report["files"]:
            path = Path(source["file"])
            if path.parent.name != "jit" or path.suffix not in {".cpp", ".inc"}:
                continue
            lines, functions, branches = files[path.name]
            for fn in source["functions"]:
                name = fn["name"]
                functions[name] = functions.get(name, False) or fn["execution_count"] > 0
            for line in source["lines"]:
                n = line["line_number"]
                lines[n] = lines.get(n, False) or line["count"] > 0
                for index, edge in enumerate(line["branches"]):
                    key = (obj.name, line.get("function_name"), n, index)
                    branches[key] = branches.get(key, False) or edge["count"] > 0
    if not files:
        raise SystemExit(f"No GCC bytecode JIT coverage notes in {directory}")
    return files


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    metrics = ("lines", "functions", "branches")
    for metric in metrics:
        parser.add_argument("--min-" + metric, type=float, default=0)
    args = parser.parse_args()
    totals = [[0, 0] for _ in metrics]
    print(f"{'Source':38} {'Lines':>14} {'Functions':>14} {'Branch outcomes':>16}")
    for name, counters in sorted(collect(args.build).items()):
        counts = []
        for total, counter in zip(totals, counters):
            hits, size = sum(counter.values()), len(counter)
            total[0] += hits
            total[1] += size
            counts.append(f"{hits}/{size}")
        print(f"{name:38} {counts[0]:>14} {counts[1]:>14} {counts[2]:>16}")
    passed = True
    for metric, (hits, size) in zip(metrics, totals):
        percent = 100 * hits / size if size else 0
        minimum = getattr(args, "min_" + metric)
        print(f"{metric}: {hits}/{size} ({percent:.2f}%, minimum {minimum:.2f}%)")
        passed &= percent >= minimum
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())

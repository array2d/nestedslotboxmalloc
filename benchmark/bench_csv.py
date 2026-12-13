#!/usr/bin/env python3
import argparse
import csv
import platform
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build" / "benchmark"

BENCHES = [
    "07_bench_concurrent",
    "08_bench_pure",
    "10_bench_diag",
    "11_bench_shallow",
    "12_bench_lock",
    "13_bench_diag2",
    "14_bench_alloc_only",
    "15_bench_dedicated",
]

ROW = re.compile(
    r"^(?P<case>.*?)\s*(?:thr|threads)=(?P<thr>\d+)\s+"
    r"ops=(?P<ops>\d+)\s+time=(?P<time>[\d.]+)s\s+"
    r"(?:rate|throughput|total_throughput)=\s*(?P<rate>[\d,]+)\s*ops/s"
)

FIELDS = ["bench", "case", "threads", "ops", "time_s", "mops", "env"]

def main() -> int:
    ap = argparse.ArgumentParser(description="tutorial bench → CSV")
    ap.add_argument("-o", "--out", default=BUILD / "samples.csv")
    args = ap.parse_args()

    env = f"{platform.system()} {platform.machine()}"
    rows = []
    for name in BENCHES:
        exe = BUILD / name
        proc = subprocess.run([str(exe)], capture_output=True, text=True, check=True, timeout=300)
        for line in (proc.stdout + proc.stderr).splitlines():
            m = ROW.match(line.strip())
            if not m:
                continue
            case = (m.group("case") or name).strip().replace(" ", "_") or name
            rows.append({
                "bench": name,
                "case": case,
                "threads": int(m.group("thr")),
                "ops": int(m.group("ops")),
                "time_s": f"{float(m.group('time')):.6f}",
                "mops": f"{int(m.group('rate').replace(',', '')) / 1e6:.3f}",
                "env": env,
            })

    with open(args.out, "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=FIELDS)
        w.writeheader()
        w.writerows(rows)
    print(f"{len(rows)} rows -> {args.out}")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())

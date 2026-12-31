"""Mede champion_seq no tempo oficial (1,8 s por cliente), um processo por núcleo físico.

  ./build.sh && python research/report_runs/run.py
"""
import hashlib
import json
import platform
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from queue import Queue

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from harness import verify  # noqa: E402

OUT = Path(__file__).resolve().parent
SIZES = (1048, 1094, 1141, 1188, 1234)  # n1281 é lacrada (sealed/sealed.json): não rodar
SEED = 1
CORES = (0, 2, 4, 6, 8, 10)  # primeiro CPU lógico de cada núcleo físico nesta máquina

free = Queue()
for c in CORES:
    free.put(c)


def run(n):
    name = f"XLTW-Test-n{n}"
    path = ROOT / f"data/xltw_test/{name}.vrp"
    limit = 1.8 * (n - 1)
    core = free.get()
    try:
        start = time.monotonic()
        p = subprocess.run(["taskset", "-c", str(core), str(ROOT / "solver"), str(path), str(limit), str(SEED)],
                           capture_output=True, text=True, timeout=limit + 60)
        real = time.monotonic() - start
    finally:
        free.put(core)
    (OUT / f"{name}_s{SEED}.sol").write_text(p.stdout)
    (OUT / f"{name}_s{SEED}.log").write_text(p.stderr)
    inst = verify.read_instance(path)
    ok, routes, dist, why = verify.check(inst, verify.parse_solutions(p.stdout))
    fim = re.findall(r"virtual=([\d.]+) real=([\d.]+)", p.stderr)
    row = {"instance": name, "seed": SEED, "limit_s": round(limit, 1), "real_s": round(real, 1), "ok": ok,
           "routes": routes, "distance": dist, "why": why, "returncode": p.returncode,
           "virtual_real": fim[-1] if fim else None}
    print(json.dumps(row), flush=True)
    return row


with ThreadPoolExecutor(len(CORES)) as pool:
    rows = list(pool.map(run, SIZES))
(OUT / "summary.json").write_text(json.dumps({
    "cpu": next((l.split(":", 1)[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")),
                platform.processor()),
    "solver_source_sha256": hashlib.sha256((ROOT / "workspace/exp/champion_seq.cpp").read_bytes()).hexdigest(),
    "rows": rows}, indent=1))

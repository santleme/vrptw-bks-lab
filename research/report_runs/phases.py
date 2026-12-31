"""Reprodução histórica da Tabela 2 com o solver de 0aa9833.

A trajetória é fixa para o mesmo executável, limite e semente, então cada execução para ao fim da fase 1.
Falha se a fase 1 não repetir a primeira solução do .sol versionado.
Para medições novas, use os campos phases do resumo emitido por run.py.

  ./build.sh && python research/report_runs/phases.py [dir_das_instancias]
"""
import hashlib
import json
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from threading import Timer

ROOT = Path(__file__).resolve().parents[2]
OUT = Path(__file__).resolve().parent
DATA = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "data/xltw_test"
SIZES = (1048, 1094, 1141, 1188, 1234)  # as da Tabela 2; n1281 é lacrada
SEED = 1


historico = json.loads((OUT / "summary.json").read_text())
fonte = ROOT / "workspace/exp/champion_seq.cpp"
if hashlib.sha256(fonte.read_bytes()).hexdigest() != historico["solver_source_sha256"]:
    sys.exit("o solver atual emite checkpoints diferentes; use research.report_runs.run para medir as fases")


def phase(line):
    return [int(x) for x in re.search(r"rotas=(\d+) dist=(\d+)", line).groups()]


def run(job):
    i, n = job
    name = f"XLTW-Test-n{n}"
    row = {"instance": name, "seed": SEED, "limit_s": round(1.8 * (n - 1), 1)}
    p = subprocess.Popen(["taskset", "-c", str(2 * i), str(ROOT / "solver"), str(DATA / f"{name}.vrp"),
                          str(1.8 * (n - 1)), str(SEED)], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    watchdog = Timer(row["limit_s"] + 5, p.kill)
    watchdog.start()
    try:
        for line in p.stderr:
            if line.startswith("inicio "):
                row["construction"] = phase(line)
            elif line.startswith("frota "):
                row["phase1"] = phase(line)
                p.terminate()
                break
        p.communicate(timeout=5)
    finally:
        watchdog.cancel()
        if p.poll() is None:
            p.kill()
            p.communicate(timeout=5)
    first = (OUT / f"{name}_s{SEED}.sol").read_text().split("Cost:")
    saved = [first[0].count("Route #"), int(first[1].split()[0])]
    row["matches_sol"] = row.get("phase1") == saved
    return row


with ThreadPoolExecutor(len(SIZES)) as pool:
    rows = list(pool.map(run, enumerate(SIZES)))
(OUT / "phases.json").write_text(json.dumps(rows, indent=1) + "\n")
for r in rows:
    print(r)
sys.exit(not all(r["matches_sol"] for r in rows))

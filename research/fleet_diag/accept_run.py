"""Teste da regra de aceitação (docs/PREREGISTRO_ACEITACAO.md).

  python research/fleet_diag/accept_run.py --data DADOS --out PASTA_NOVA
"""
import argparse
import json
import os
import queue
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from harness import verify  # noqa: E402

ARMS = {"controle": [], "teto": ["-DFLEET_TETO=1"], "norma": ["-DFLEET_NORMA=1"]}
CUT = {"xtw/XTW-n701": 25, "xtw/XTW-n1001": 35}
MECH = ["xltw_test/XLTW-Test-n2028", "xltw_test/XLTW-Test-n2727"]


def growth(rows):
    by = {}
    for r in rows:
        if r["tipo"] == "janela":
            by.setdefault(r["tent"], []).append(r["sobra_media"])
    long = [v for v in by.values() if len(v) > 10]
    late = [x for v in long for x in v[10:]]
    return (sum(late) / len(late)) / (sum(v[1] for v in long) / len(long)) if long else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--scale", type=float, default=1.0, help="só para ensaio: fração do tempo oficial")
    ap.add_argument("--first", type=int, default=41)
    a = ap.parse_args()
    a.out.mkdir(parents=True)  # recusa sobrescrever
    base = ["g++", "-O3", "-march=x86-64-v3", "-std=c++17", "-DFLEET_DIAG", "-DFLEET_ONLY"]
    for arm, extra in ARMS.items():
        subprocess.run([*base, *extra, ROOT / "workspace/exp/champion_seq.cpp", "-o", a.out / arm], check=True, timeout=300)
    cores = queue.Queue()
    for c in range(0, 16, 2):
        cores.put(c)
    env = {k: v for k, v in os.environ.items() if not k.startswith("DIAG_")}

    def run(job):
        name, seed, arm = job
        path = a.data / f"{name}.vrp"
        n = int(re.search(r"^DIMENSION\s*:\s*(\d+)", path.read_text(), re.M)[1]) - 1
        d = a.out / f"{path.stem}_{arm}_{seed}"
        d.mkdir()
        limit, core, t = 1.8 * n * a.scale, cores.get(), time.monotonic()
        try:
            with open(d / "out.sol", "w") as out, open(d / "err.log", "w") as err:
                p = subprocess.run(["taskset", "-c", str(core), a.out / arm, path, f"{limit:g}", str(seed)],
                                   env={**env, "TEL_OUT": str(d / "tel.jsonl")}, stdout=out, stderr=err, timeout=limit + 60)
        finally:
            cores.put(core)
        real = time.monotonic() - t
        ok, k, dist, why = verify.check(verify.read_instance(path), verify.parse_solutions((d / "out.sol").read_text()))
        line = re.search(r"^frota .*?it=(\d+) virtual=([\d.]+)", (d / "err.log").read_text(), re.M)
        assert p.returncode == 0 and ok and line, (job, p.returncode, why)
        rows = [json.loads(l) for l in open(d / "tel.jsonl")]
        r = {"inst": path.stem, "seed": seed, "arm": arm, "k": k, "dist": dist, "it": int(line[1]), "virtual": float(line[2]),
             "real": real, "limite": limit, "cresc": growth(rows),
             "min_final": min((x["min"] for x in rows if x["tipo"] == "tentativa" and x["k"] == k), default=None)}
        print(json.dumps(r), flush=True)
        return r

    seeds = range(a.first, a.first + 8)
    jobs = [(i, s, arm) for i in MECH for s in seeds[:2] for arm in ARMS]  # as longas primeiro
    jobs += [(i, s, arm) for i in reversed(CUT) for s in seeds for arm in ARMS]
    with ThreadPoolExecutor(8) as ex:
        res = list(ex.map(run, jobs))
    (a.out / "summary.json").write_text(json.dumps(res, indent=1))
    wins = dict.fromkeys(ARMS, 0)
    for name in [*CUT, *MECH]:
        print(f"\n{name}" + (f" (recorde {CUT[name]})" if name in CUT else ""))
        for arm in ARMS:
            v = [r for r in res if r["arm"] == arm and name.endswith(r["inst"])]
            extra = ""
            if name in CUT:
                w = sum(r["k"] <= CUT[name] for r in v)
                wins[arm] += w
                extra = f"sucessos {w}/{len(v)}  "
            g = [r["cresc"] and round(r["cresc"], 2) for r in v]
            print(f"  {arm:9} {extra}rotas {[r['k'] for r in v]}  menor sobra no K final {[r['min_final'] for r in v]}  "
                  f"crescimento {g}  virtual medio {sum(r['virtual'] for r in v) / len(v):.0f} s")
    print("\nsucessos em 16:", wins, " passa (>= controle + 4):",
          [x for x in ("teto", "norma") if wins[x] >= wins["controle"] + 4])


if __name__ == "__main__":
    main()

"""Diagnóstico de fechamento na n701 (docs/PREREGISTRO_FECHAMENTO.md). Motor: PyVRP, independente do nosso solver.

  python closure.py controle --data DADOS --out PASTA --known SOLUCAO_25.sol   # blocos que têm solução
  python closure.py estados  --data DADOS --out PASTA                          # estados com até 3 sem lugar
"""
import argparse
import json
import os
import random
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from harness import verify  # noqa: E402

K, SIZES, PER_SIZE = 25, (4, 6, 8), 12


def pick(inst, routes, fora, m):
    """As m rotas mais próximas: distância média aos 3 clientes mais próximos, do cliente de fora mais perto."""
    xy = inst["xy"]
    near = lambda r: min(sum(sorted(verify.dist(xy[u], xy[c]) for c in r)[:3]) for u in fora)
    return sorted(range(len(routes)), key=lambda i: near(routes[i]))[:m]


def rebuild(job):
    """Refaz do zero os clientes dados com m rotas; devolve as rotas viáveis ou None."""
    inst, clients, m, seed, budget, nodist = job
    from pyvrp import read, solve
    from pyvrp.stop import FirstFeasible, MaxRuntime, MultipleCriteria
    ids = [0, *clients]
    sec = lambda name, f: name + "\n" + "".join(f"{i + 1} {f(c)}\n" for i, c in enumerate(ids))
    text = (f"NAME : sub\nTYPE : VRPTW\nDIMENSION : {len(ids)}\nVEHICLES : {m}\nCAPACITY : {inst['Q']}\n"
            "EDGE_WEIGHT_TYPE : EUC_2D\n" + sec("NODE_COORD_SECTION", lambda c: "%d %d" % tuple(inst["xy"][c]))
            + sec("DEMAND_SECTION", lambda c: inst["q"][c]) + sec("SERVICE_TIME_SECTION", lambda c: inst["s"][c])
            + sec("TIME_WINDOW_SECTION", lambda c: "%d %d" % tuple(inst["tw"][c])) + "DEPOT_SECTION\n1\n-1\nEOF\n")
    with tempfile.NamedTemporaryFile("w", suffix=".vrp", delete=False) as f:
        f.write(text)
    data = read(f.name, round_func="round")
    os.unlink(f.name)
    vt = data.vehicle_type(0).replace(num_available=m, **({"unit_distance_cost": 0} if nodist else {}))
    data = data.replace(vehicle_types=[vt])
    t = time.monotonic()
    res = solve(data, MultipleCriteria([FirstFeasible(), MaxRuntime(budget)]), seed=seed, collect_stats=False)
    ok = res.is_feasible()
    routes = [[ids[a.idx + 1] for a in r if a.is_client()] for r in res.best.routes()] if ok else None
    return routes and [r for r in routes if r], time.monotonic() - t


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("modo", choices=["controle", "estados"])
    ap.add_argument("--data", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--known", type=Path)
    ap.add_argument("--budget", type=float, default=40)
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("--nodist", action="store_true", help="objetivo só de viabilidade, sem distância")
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    path = a.data / "xtw/XTW-n701.vrp"
    inst = verify.read_instance(path)
    rng = random.Random(20261229)
    if a.modo == "controle":
        base = verify.parse_solutions(a.known.read_text())
        assert verify.check(inst, base)[:2] == (True, K)
        near = lambda c: sorted(range(1, inst["n"] + 1), key=lambda x: verify.dist(inst["xy"][c], inst["xy"][x]))[:2]
        cases = [(base, near(rng.randint(1, inst["n"])), None) for _ in range(PER_SIZE)]
    else:
        exe = a.out / "solver"
        subprocess.run(["g++", "-O3", "-march=x86-64-v3", "-std=c++17", "-DFLEET_DIAG", "-DFLEET_ONLY",
                        ROOT / "workspace/exp/champion_seq.cpp", "-o", exe], check=True, timeout=300)

        def collect(seed):
            f = a.out / f"estados_{seed}.jsonl"
            subprocess.run([exe, path, "1260", str(seed)], env={**os.environ, "TEL_STATES": str(f)}, check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=600)
            return [(seed, json.loads(line)) for line in open(f)]

        with ThreadPoolExecutor(a.jobs) as ex:
            found = list(ex.map(collect, range(51, 51 + a.jobs)))
        print("estados por semente:", [len(v) for v in found], flush=True)
        cases = []
        for v in found:  # por semente: os com menos clientes de fora; empate por sorteio
            v = [x for x in v if len(x[1]["rotas"]) == K]
            rng.shuffle(v)
            v.sort(key=lambda x: len(x[1]["fora"]))
            seen = {}  # primeiro um estado de cada tentativa, para não repetir quase o mesmo
            rank = {id(x): seen.setdefault(x[1]["tent"], []).append(0) or len(seen[x[1]["tent"]]) for x in v}
            v.sort(key=lambda x: rank[id(x)])
            cases += [(s["rotas"], s["fora"], seed) for seed, s in v[: 2 * PER_SIZE // a.jobs]]
    for routes, fora, _ in cases:  # o estado tem de ser viável pelo verificador independente
        ok, _, _, why = verify.check(inst, [*routes, *([c] for c in fora)])
        assert ok, why
    jobs, meta = [], []
    for i, (routes, fora, seed) in enumerate(cases):
        for m in SIZES:
            sel = pick(inst, routes, fora, m)
            clients = sorted({c for j in sel for c in routes[j]} | set(fora))
            jobs.append((inst, clients, m, 1000 + i, a.budget, a.nodist))
            meta.append((i, seed, m, sel, len(fora), len(clients)))
    with ProcessPoolExecutor(a.jobs) as ex:
        res = list(ex.map(rebuild, jobs))
    out = []
    for (i, seed, m, sel, nf, nc), (new, sec) in zip(meta, res):
        if new:
            full = [r for j, r in enumerate(cases[i][0]) if j not in sel] + new
            ok, k, _, why = verify.check(inst, full)
            assert ok and k <= K, (i, m, k, why)
        out.append({"caso": i, "semente": seed, "m": m, "fora": nf, "clientes": nc, "fechou": bool(new), "s": round(sec, 1)})
    (a.out / f"{a.modo}{'_nodist' if a.nodist else ''}.json").write_text(json.dumps(out, indent=0))
    for m in SIZES:
        v = [r for r in out if r["m"] == m]
        print(f"{a.modo} m={m}: fechou {sum(r['fechou'] for r in v)}/{len(v)}  clientes ~{sum(r['clientes'] for r in v) // len(v)}"
              f"  tempos {sorted(r['s'] for r in v if r['fechou'])}")
    if a.modo == "estados":
        hit = {(r["caso"], r["semente"]) for r in out if r["fechou"]}
        print(f"estados que fecham: {len(hit)}/{len(cases)}, em {len({s for _, s in hit})} sementes")


if __name__ == "__main__":
    main()

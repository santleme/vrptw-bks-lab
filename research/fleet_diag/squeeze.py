"""Avalia o squeeze com time-warp do champion_seq.cpp nos estados travados da n701 (e em controles que têm solução).

  python squeeze.py prepara|motor|pyvrp|tabela --data DADOS --states PASTA --known SOL_25 --out PASTA
"""
import argparse
import json
import random
import statistics as st
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from harness import verify  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("modo", choices=["prepara", "motor", "pyvrp", "um_pyvrp", "tabela"])
for x in ("data", "states", "known", "out"):
    ap.add_argument(f"--{x}", type=Path, required=True)
ap.add_argument("--caso", type=int)
a = ap.parse_args()
a.out.mkdir(parents=True, exist_ok=True)
VRP = a.data / "xtw/XTW-n701.vrp"
inst = verify.read_instance(VRP)
xy, q, s, tw, H = inst["xy"], inst["q"], inst["s"], inst["tw"], inst["tw"][0][1]
CORES, K = (0, 2, 4), 25
D = [[verify.dist(p, r) for r in xy] for p in xy]


def warp(r):
    """Atraso total (time-warp) da rota, por simulação direta."""
    t, w, prev = tw[0][0], 0, 0
    for c in [*r, 0]:
        t = max(t + s[prev] + D[prev][c], tw[c][0])
        if t > tw[c][1]:
            w, t = w + t - tw[c][1], tw[c][1]
        prev = c
    return w


viable = lambda r: sum(q[c] for c in r) <= inst["Q"] and warp(r) == 0
near = [sorted(range(1, len(xy)), key=lambda c, p=p: D[p][c])[1:41] for p in range(len(xy))]
edges = lambda R: {e for r in R for e in zip([0, *r], [*r, 0])}


def min_insert(R, c):
    """(atraso, rota, posição) da inserção de menor atraso com capacidade."""
    return min((warp(r[:i] + [c] + r[i:]), k, i) for k, r in enumerate(R) if sum(q[x] for x in r) + q[c] <= inst["Q"]
               for i in range(len(r) + 1))


def control(rng, base, nf, extra):
    """Tira nf clientes e aplica movimentos viáveis sorteados até nenhum caber direto e haver >= extra movimentos."""
    fora = rng.sample(range(1, inst["n"] + 1), nf)
    R = [[c for c in r if c not in fora] for r in base]
    moves = tries = 0
    while True:
        if moves >= extra and all(min_insert(R, c)[0] > 0 for c in fora):
            return fora, R, moves
        goal = moves + 5
        while moves < goal:
            tries += 1
            if tries > 300_000:
                return None  # vizinhança viável pequena demais ou cliente que sempre cabe: sorteia outros
            c = rng.randrange(1, inst["n"] + 1)
            d = rng.choice(near[c])
            i, j = (next((k for k, r in enumerate(R) if z in r), -1) for z in (c, d))
            if i < 0 or j < 0 or i == j:
                continue
            x, y = R[i], R[j]
            u, v = x.index(c), y.index(d) + rng.randrange(2)
            kind = rng.randrange(3)
            if kind == 0:
                nx, ny = x[:u] + x[u + 1:], y[:v] + [x[u]] + y[v:]
            elif kind == 1:
                nx, ny = x[:u] + [d] + x[u + 1:], [c if z == d else z for z in y]
            else:
                nx, ny = x[:u] + y[v:], y[:v] + x[u:]
            if nx and ny and viable(nx) and viable(ny):
                R[i], R[j] = nx, ny
                moves += 1


def prepare():
    rng, cases = random.Random(20261230), []
    for f in sorted(a.states.glob("estados_*.jsonl")):
        v = [x for x in map(json.loads, open(f)) if len(x["rotas"]) == K]
        rng.shuffle(v)
        v.sort(key=lambda x: len(x["fora"]))
        cases += [{"tipo": "real", "semente": int(f.stem.split("_")[1]), "tent": x["tent"], "fora": x["fora"],
                   "rotas": x["rotas"]} for x in v[:4]]
    base = verify.parse_solutions(a.known.read_text())
    assert verify.check(inst, base)[:2] == (True, K)
    for tipo, extra in (("perto", 0), ("longe", 150)):
        for i in range(12):
            skipped = 0
            while not (got := control(rng, base, 1 + i % 3, extra)):
                skipped += 1
            fora, R, moves = got
            print(tipo, i, moves, "descartados", skipped, flush=True)
            cases.append({"tipo": tipo, "semente": 100 + i, "fora": fora, "rotas": R, "movimentos": moves, "sorteios_descartados": skipped,
                          "arestas_novas": len(edges(R) - edges(base))})
    for i, c in enumerate(cases):
        ok, _, _, why = verify.check(inst, [*c["rotas"], *([x] for x in c["fora"])])
        assert ok and len(c["rotas"]) == K, why
        ins = [min_insert(c["rotas"], x)[0] for x in c["fora"]]
        assert min(ins) > 0  # nenhum cabe direto
        c.update(id=i, atraso_min=ins, dist=sum(D[u][v] for u, v in edges(c["rotas"])))
        print(i, c["tipo"], c["semente"], "fora", len(c["fora"]), "atraso", ins, "dist", c["dist"],
              "mov", c.get("movimentos"), "arestas novas", c.get("arestas_novas"),
              "descartados", c.get("sorteios_descartados"), flush=True)
    print("dist da solução conhecida", verify.check(inst, base)[2])
    (a.out / "casos.json").write_text(json.dumps(cases))


def checked(c, R):
    ok, k, _, why = verify.check(inst, R)
    assert ok and k <= K, (c["id"], k, why)


def engine(cases):
    src = (ROOT / "workspace/exp/champion_seq.cpp").read_text()
    for old, new in (("      tick(OP_TABU);\n", "      tick(OP_TABU);\n      g_steps++;\n"),
                     ("      if (curNorm < bestNorm) bestNorm = curNorm;\n",
                      "      if (curNorm < bestNorm) bestNorm = curNorm;\n      if (!pTotCapV) g_minTw = std::min(g_minTw, pTotTwV);\n")):
        assert src.count(old) == 1
        src = src.replace(old, new)
    (a.out / "champion_instr.cpp").write_text(src)
    exe = a.out / "squeeze"
    subprocess.run(["g++", "-O3", "-march=native", "-std=c++17", f"-I{a.out}", ROOT / "research/fleet_diag/squeeze.cpp",
                    "-o", exe], check=True, timeout=300)

    def go(i):
        body = "\n".join(" ".join(map(str, [c["id"], c["semente"], len(c["fora"]), *c["fora"], len(c["rotas"]),
                                            *(t for r in c["rotas"] for t in (len(r), *r))])) for c in cases[i::3])
        p = subprocess.run(["taskset", "-c", str(CORES[i]), exe, VRP], input=body, capture_output=True, text=True, timeout=1500)
        assert p.returncode == 0, (p.returncode, p.stderr[-500:])
        return [json.loads(x) for x in p.stdout.splitlines()]

    with ThreadPoolExecutor(3) as ex:
        res = sorted((r for v in ex.map(go, range(3)) for r in v), key=lambda r: r["id"])
    assert len(res) == 6 * len(cases)
    for r in res:
        if r["ok"]:
            checked(cases[r["id"]], r["rotas"])
    (a.out / "motor.json").write_text(json.dumps(res))


def one_pyvrp(c):
    from pyvrp import Solution, read, solve
    from pyvrp.stop import FirstFeasible, MaxRuntime, MultipleCriteria
    data = read(VRP, round_func="round")
    data = data.replace(vehicle_types=[data.vehicle_type(0).replace(num_available=K)])
    R = [list(r) for r in c["rotas"]]
    for x in c["fora"]:
        _, k, i = min_insert(R, x)
        R[k].insert(i, x)
    init = Solution(data, [[x - 1 for x in r] for r in R])
    t = time.monotonic()
    res = solve(data, MultipleCriteria([FirstFeasible(), MaxRuntime(120)]), seed=c["id"], collect_stats=False, initial_solution=init)
    sec, ok = time.monotonic() - t, res.is_feasible()
    if ok:
        checked(c, [[v.idx + 1 for v in r if v.is_client()] for r in res.best.routes()])
    print(json.dumps({"id": c["id"], "ok": ok, "s": round(sec, 1), "iter": res.num_iterations, "tw_ini": init.time_warp(),
                      "tw_fim": res.best.time_warp(), "excesso": sum(res.best.excess_load()), "rotas": res.best.num_routes(),
                      "faltam": res.best.num_missing_clients()}))


def pyvrp(cases):
    pick = [next(c for c in cases if c["semente"] == k) for k in range(51, 57)] + [c for c in cases if c["tipo"] == "longe"][:3]
    base = [sys.executable, __file__, "um_pyvrp", *(t for x in ("data", "states", "known", "out") for t in (f"--{x}", str(getattr(a, x))))]

    def go(i):
        out = []
        for c in pick[i::3]:
            p = subprocess.run(["taskset", "-c", str(CORES[i]), *base, "--caso", str(c["id"])], capture_output=True, text=True, timeout=200)
            assert p.returncode == 0, p.stderr[-800:]
            out.append({**json.loads(p.stdout.splitlines()[-1]), "tipo": c["tipo"], "semente": c["semente"], "fora": len(c["fora"])})
            print(out[-1], flush=True)
        return out

    with ThreadPoolExecutor(3) as ex:
        res = sorted((r for v in ex.map(go, range(3)) for r in v), key=lambda r: r["id"])
    (a.out / "pyvrp.json").write_text(json.dumps(res, indent=0))


def table(cases):
    res = json.loads((a.out / "motor.json").read_text())
    for modo, orc in dict.fromkeys((r["modo"], r["orc"]) for r in res):
        for tipo in ("real", "perto", "longe"):
            v = [r for r in res if (r["modo"], r["orc"]) == (modo, orc) and cases[r["id"]]["tipo"] == tipo]
            hit = [r for r in v if r["ok"]]
            md = lambda k, w=v: st.median(r[k] for r in w) if w else None
            print(f"{modo:7}{orc:5} {tipo:6} fechou {len(hit):2}/{len(v)} sementes {len({cases[r['id']]['semente'] for r in hit})}"
                  f" virt {md('virt')} real {md('real'):.3f} passos {md('passos')} chamadas {md('chamadas')} tw_ini {md('tw_ini')}"
                  f" tw_min(falhas) {md('tw_min', [r for r in v if not r['ok']])} t_fechou {[round(r['virt'], 3) for r in hit]}")
    print("capTight:", {r["capTight"] for r in res}, "deltas errados:", sum(r["delta_errado"] for r in res))


if a.modo == "prepara":
    prepare()
else:
    cases = json.loads((a.out / "casos.json").read_text())
    if a.modo == "um_pyvrp":
        one_pyvrp(cases[a.caso])
    else:
        {"motor": engine, "pyvrp": pyvrp, "tabela": table}[a.modo](cases)

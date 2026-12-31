"""O que mudou entre um recorde e o seguinte (histórico público da CVRPLib)?
Bloco = menor conjunto de rotas que precisa ser trocado junto: rotas antigas e novas ligadas por clientes."""
import json, sys
from collections import defaultdict
from pathlib import Path
R = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(R / "harness"))
import verify as v
H = Path(sys.argv[1])

def blocks(I, A, B):
    D = lambda r: sum(v.dist(I["xy"][a], I["xy"][b]) for a, b in zip([0] + r, r + [0]))
    As, Bs = {tuple(r) for r in A}, {tuple(r) for r in B}
    old = [list(r) for r in As - Bs]; new = [list(r) for r in Bs - As]
    par = list(range(len(old) + len(new)))
    def f(a):
        while par[a] != a:
            par[a] = par[par[a]]; a = par[a]
        return a
    owner = {c: i for i, r in enumerate(old) for c in r}
    for j, r in enumerate(new):
        for c in r:
            par[f(len(old) + j)] = f(owner[c])
    g = defaultdict(lambda: ([], []))
    for i, r in enumerate(old): g[f(i)][0].append(r)
    for j, r in enumerate(new): g[f(len(old) + j)][1].append(r)
    edges = lambda rs: {(a, b) for r in rs for a, b in zip([0] + r, r + [0])}
    out = []
    for o, n in g.values():
        assert sorted(c for r in o for c in r) == sorted(c for r in n for c in r)
        out.append(dict(rotas=max(len(o), len(n)), dr=len(n) - len(o), delta=sum(map(D, n)) - sum(map(D, o)),
                        clientes=sum(map(len, o)), arcos=len(edges(n) - edges(o))))
    return out

names = sorted({p.name.rsplit("_", 1)[0] for p in H.glob("*.sol")})
steps = []
for name in names:
    I = v.read_instance(R / f"data/xtw/{name}.vrp")
    sols = []
    k = 0
    while (p := H / f"{name}_{k}.sol").exists():
        s = v.parse_solutions(p.read_text()); ok, K, d, why = v.check(I, s)
        assert ok, (name, k, why)
        sols.append((s, K, d)); k += 1
    for new, old in zip(sols, sols[1:]):
        if (new[1], new[2]) < (old[1], old[2]):
            steps.append(dict(inst=name, n=I["n"], frota=new[1] - old[1], ganho=old[2] - new[2], rotas_total=old[1],
                              blocos=blocks(I, old[0], new[0])))
json.dump(steps, open(sys.argv[2] if len(sys.argv) > 2 else R / "research/steps.json", "w"))
import statistics as st
def show(title, S):
    if not S: return
    B = [b for s in S for b in s["blocos"]]
    good = [b for b in B if b["delta"] < 0 or b["dr"] < 0]
    q = lambda x, p: sorted(x)[min(len(x) - 1, int(p * len(x)))]
    print(f"\n== {title}: {len(S)} passos, {len(B)} blocos independentes ({len(good)} que melhoram)")
    print("blocos por passo (mediana):", st.median(len(s["blocos"]) for s in S))
    for key in ("rotas", "clientes", "arcos"):
        x = [b[key] for b in good]
        print(f"  {key:9s} por bloco que melhora: mediana {q(x,.5):4}  p75 {q(x,.75):4}  p90 {q(x,.9):4}  máx {max(x)}")
    print("  blocos que melhoram com ≤2 rotas: %.0f%% | ≤5: %.0f%% | ≤16 (alcance da decomposição): %.0f%% | >16: %.0f%%" % tuple(
        100 * sum(f(b["rotas"]) for b in good) / len(good) for f in (lambda r: r <= 2, lambda r: r <= 5, lambda r: r <= 16, lambda r: r > 16)))
    print("  parcela do ganho de distância vinda de blocos >16 rotas: %.0f%%" % (100 * sum(min(0, b["delta"]) for b in good if b["rotas"] > 16) / min(-1, sum(min(0, b["delta"]) for b in good))))
    print("  ganho por passo: mediana", st.median(s["ganho"] for s in S))
show("passos sem mudança de frota", [s for s in steps if s["frota"] == 0])
show("passos de refinamento final (frota igual, ganho < 0,1% )", [s for s in steps if s["frota"] == 0 and 0 < s["ganho"] < 100])
show("passos que eliminam rota", [s for s in steps if s["frota"] < 0])

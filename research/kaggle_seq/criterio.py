"""Reverifica as soluções baixadas do Kaggle e aplica o critério. Uso: criterio.py PASTA DADOS_XTW"""
import json, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
R = Path(__file__).resolve().parents[2]
O, D = map(Path, sys.argv[1:])
rs = [dict(json.loads(l), p=p) for p in "ab" for l in open(O / p / "resultados.jsonl")]
def ver(r):
    i = r["instancia"]
    o = subprocess.run([sys.executable, R / "harness/verify.py", D / f"XTW-n{i}.vrp", O / r["p"] / f"n{i}.{r['motor']}.{r['semente']}.sol"],
                       capture_output=True, text=True, timeout=60).stdout
    m = re.search(r"viavel=(\w+) rotas=(\d+) distancia=(\d+)", o)
    assert m and m[1] == "True" and (int(m[2]), int(m[3])) == (r["rotas"], r["distancia"]), (r, o)
    return (i, r["motor"], r["semente"]), (int(m[2]), int(m[3]))
with ThreadPoolExecutor(4) as ex:
    K = dict(ex.map(ver, rs))
assert len(K) == 24
print("24 de 24 conferidas; códigos", {r["codigo"] for r in rs}, "segundos máx", {i: max(r["segundos"] for r in rs if r["instancia"] == i) for i in (701, 895, 957, 1001)})
L = {}
for l in (R / "research/fleet_pen/results/placar_oficial.txt").read_text().splitlines():
    p = l.split()
    if p[1] == "antigo":
        L[int(p[0][1:]), int(p[2])] = tuple(int(re.search(k + r"=(\d+)", l)[1]) for k in ("rotas", "distancia"))
dk, dl = [], []
for i in (701, 895, 957, 1001):
    s, a, l = ([f(x) for x in (71, 72, 73)] for f in (lambda x: K[i, "sequencia", x], lambda x: K[i, "antigo", x], lambda x: L[i, x]))
    rot = [sum(x[0] for x in v) for v in (l, a, s)]
    m = [sum(x[1] for x in v) / 3 for v in (l, a, s)]
    k, lo = 100 * (m[2] / m[1] - 1), 100 * (m[2] / m[0] - 1)
    if rot[2] == rot[0]: dk.append(k); dl.append(lo)
    print(f"n{i} rotas local/antigo/seq {rot} dist media {[round(x) for x in m]} seq vs antigo Kaggle {k:+.2f}% vs local {lo:+.2f}%")
print(f"empatadas: vs antigo Kaggle {sum(dk)/len(dk):+.3f}%  vs local {sum(dl)/len(dl):+.3f}%")

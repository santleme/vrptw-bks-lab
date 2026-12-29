"""Audita inserções nos estados travados (docs/PREREGISTRO_AUDITORIA.md): python audit.py --data D --states PASTA --known SOL --out PASTA"""
import argparse
import json
import random
import subprocess
import sys
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from harness import verify  # noqa: E402

ap = argparse.ArgumentParser()
for x in ("data", "states", "known", "out"):
    ap.add_argument(f"--{x}", type=Path, required=True)
ap.add_argument("--max", type=int, default=600, help="estados por semente")
a = ap.parse_args()
a.out.mkdir(parents=True, exist_ok=True)
inst = verify.read_instance(a.data / "xtw/XTW-n701.vrp")
exe = a.out / "audit"
subprocess.run(["g++", "-O3", "-std=c++17", ROOT / "research/fleet_diag/audit.cpp", "-o", exe], check=True, timeout=120)
head = f"{inst['n']} {inst['Q']}\n" + "".join(
    "%d %d %d %d %d %d\n" % (*inst["xy"][i], inst["q"][i], inst["s"][i], *inst["tw"][i]) for i in range(inst["n"] + 1))


def audit(states):
    body = "".join(" ".join(map(str, [len(s["fora"]), *s["fora"], len(s["rotas"]), *(t for r in s["rotas"] for t in (len(r), *r))]))
                   + "\n" for s in states)
    out = subprocess.run([exe], input=head + body, capture_output=True, text=True, check=True, timeout=900).stdout
    res = [json.loads(line) for line in out.splitlines()]
    assert len(res) == len(states)
    return res


def check_partial(s):
    """Confere com o verificador independente que as rotas do estado são viáveis (só faltam os de fora)."""
    ok, _, _, why = verify.check(inst, [*s["rotas"], *([c] for c in s["fora"])])
    assert ok, why


def rank(s, c, k):
    near = lambda r: sum(sorted(verify.dist(inst["xy"][c], inst["xy"][x]) for x in r)[:3])
    return sorted(range(len(s["rotas"])), key=lambda i: near(s["rotas"][i])).index(k) + 1


# Controle: tirar 1 a 3 clientes de uma solução completa; todos têm de caber de volta, juntos.
rng = random.Random(20261229)
base = verify.parse_solutions(a.known.read_text())
ctl = []
for i in range(60):
    out = rng.sample(range(1, inst["n"] + 1), 1 + i % 3)
    ctl.append({"fora": out, "rotas": [[c for c in r if c not in out] for r in base]})
r = audit(ctl)
print(f"controle: conjunta {sum(x['conjunta'] for x in r)}/60, individual {sum(all(c['posicoes'] for c in x['fora']) for x in r)}/60")

files = sorted(a.states.glob("estados_*.jsonl"))


def one(f):
    v = [s for s in map(json.loads, open(f)) if len(s["rotas"]) == 25]
    v.sort(key=lambda s: len(s["fora"]))
    few = [s for s in v if len(s["fora"]) == len(v[0]["fora"])]
    r = random.Random(1)
    few = r.sample(few, min(len(few), a.max // 2))
    v = few + r.sample(v[len(few):], min(len(v) - len(few), a.max - len(few)))
    for s in v[:20]:
        check_partial(s)
    return v, audit(v)


with ThreadPoolExecutor(6) as ex:
    res = list(ex.map(one, files))
summary = {}
for f, (v, r) in zip(files, res):
    out = [c for x in r for c in x["fora"]]
    ranks = sorted(rank(s, c["c"], c["rota_min"]) for s, x in zip(v[:100], r) for c in x["fora"])
    late = sorted(c["atraso_min"] for c in out)
    seed = f.stem.split("_")[1]
    summary[seed] = d = {
        "estados": len(v), "fora": dict(Counter(len(s["fora"]) for s in v)),
        "c1_todos_juntos": sum(x["conjunta"] for x in r),
        "c2_individual_sim_juntos_nao": sum(all(c["posicoes"] for c in x["fora"]) and not x["conjunta"] for x in r),
        "algum_cabe": sum(any(c["posicoes"] for c in x["fora"]) for x in r),
        "c3_nenhum_cabe": sum(not any(c["posicoes"] for c in x["fora"]) for x in r),
        "atraso_min": [late[0], late[len(late) // 2], late[-1]], "rotas_com_capacidade": min(c["rotas_cap"] for c in out),
        "posto_da_rota_menos_atrasada": [ranks[0], ranks[len(ranks) // 2], ranks[-1]],
        "transferiveis_mediana": sorted(x["transferiveis"] for x in r)[len(r) // 2],
        "alcancaveis_mediana": sorted(x["alcancaveis"] for x in r)[len(r) // 2],
        "cadeia": {str(k): c for k, c in sorted(Counter(x["cadeia"] for x in r).items())},
        "cadeia_valida": sum(x["cadeia_valida"] for x in r)}
    print(f"\nsemente {seed}:", json.dumps(d, ensure_ascii=False))
    (a.out / f"auditoria_{seed}.jsonl").write_text("".join(json.dumps(x) + "\n" for x in r))
    (a.out / f"amostra_{seed}.jsonl").write_text("".join(json.dumps(s) + "\n" for s in v))
(a.out / "auditoria.json").write_text(json.dumps(summary, indent=1, ensure_ascii=False))

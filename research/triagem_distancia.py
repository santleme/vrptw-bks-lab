import argparse
import hashlib
import itertools
import json
import queue
import statistics
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

trial = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description="Repete a triagem ou a ablação do solver sequencial.")
parser.add_argument("--data", type=Path, required=True, help="diretório data/xtw")
parser.add_argument("--out", type=Path, required=True, help="diretório novo para os resultados")
parser.add_argument("--cores", type=int, nargs="+", default=list(range(0, 16, 2)),
                    help="IDs de CPUs, um por núcleo físico")
parser.add_argument("--ablacao", action="store_true", help="executa o pré-registro de ablação")
args = parser.parse_args()
data, out = args.data.resolve(), args.out.resolve()
out.mkdir(parents=True)
sys.path.insert(0, str(trial / "harness"))
from safefs import read_bytes
import verify

candidate = "45f13b5"
if args.ablacao:
    prereg = "9a2dc83"
    control = "completo"
    arms = {
        "completo": (candidate, []),
        "sem_memetico": (candidate, ["-DMEM_STACK=0"]),
        "sem_escala": (candidate, ["-DT_SCALE=0"]),
        "sem_banco": (candidate, ["-DDIST_BANK=0"]),
    }
    instances, seeds = [837, 895, 1001], [77, 78]
else:
    prereg = "a0e693e"
    control = "controle"
    arms = {"controle": ("c4b9c32", []), "candidato": (candidate, [])}
    instances, seeds = [701, 837, 895, 957, 1001], [74, 75, 76]

flags = ["-O3", "-march=x86-64-v3", "-std=c++17"]
cores = args.cores
limit = 60


def git(*args):
    return subprocess.check_output(["git", "-C", trial, *args], timeout=20)

def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n")

def compile_arm(name, config):
    revision, options = config
    src = out / f"{name}.cpp"
    src.write_bytes(git("show", f"{revision}:workspace/exp/champion_seq.cpp"))
    subprocess.run(["g++", *flags, *options, src, "-o", out / name], timeout=120, check=True)

manifest = {
    "preregistro": git("rev-parse", prereg).decode().strip(),
    "revisoes": {name: git("rev-parse", rev).decode().strip() for name, (rev, _) in arms.items()},
    "opcoes": {name: options for name, (_, options) in arms.items()},
    "gcc": subprocess.check_output(["g++", "-dumpfullversion"], timeout=10).decode().strip(),
    "flags": flags,
    "limite": limit,
    "cpus": cores,
    "instancias": {n: hashlib.sha256(read_bytes(data, f"XTW-n{n}.vrp")).hexdigest() for n in instances},
    "sementes": seeds,
}
write_json(out / "manifest.json", manifest)

with ThreadPoolExecutor(len(arms)) as pool:
    list(pool.map(lambda item: compile_arm(*item), arms.items()))

available = queue.Queue()
for core in cores:
    available.put(core)

def run_pair(job):
    index, (n, seed) = job
    path = data / f"XTW-n{n}.vrp"
    inst = verify.read_instance(path)
    core = available.get()
    order = list(arms)
    offset = index % len(order)
    order = order[offset:] + order[:offset]
    pair = {"n": n, "semente": seed, "cpu": core, "ordem": order}
    try:
        for name in order:
            base = f"n{n}-s{seed}-{name}"
            start = time.monotonic()
            with (out / f"{base}.sol").open("wb") as sol, (out / f"{base}.log").open("wb") as log:
                p = subprocess.run(
                    ["taskset", "-c", str(core), out / name, path, str(limit), str(seed)],
                    stdout=sol, stderr=log, timeout=limit + 15,
                )
            seconds = time.monotonic() - start
            raw = read_bytes(out, f"{base}.sol")
            ok, k, d, reason = verify.check(inst, verify.parse_solutions(raw.decode()))
            pair[name] = {
                "viavel": ok, "rotas": k, "distancia": d, "motivo": reason,
                "codigo": p.returncode, "segundos": round(seconds, 3),
                "sha256": hashlib.sha256(raw).hexdigest(),
            }
    finally:
        available.put(core)
    write_json(out / f"n{n}-s{seed}.json", pair)
    print(json.dumps(pair), flush=True)
    return pair

with ThreadPoolExecutor(len(cores)) as pool:
    pairs = list(pool.map(run_pair, enumerate(itertools.product(instances, seeds))))

def compare(name):
    valid = all(p[a]["viavel"] and p[a]["codigo"] == 0 for p in pairs for a in arms)
    fleet = [p[name]["rotas"] - p[control]["rotas"] for p in pairs]
    tied = [
        100 * (p[name]["distancia"] / p[control]["distancia"] - 1)
        for p, change in zip(pairs, fleet) if change == 0
    ]
    mean_delta = statistics.mean(tied) if tied else None
    passes = valid and max(fleet) <= 0 and (
        (min(fleet) < 0 and (mean_delta is None or mean_delta <= 0.3))
        or (min(fleet) == 0 and mean_delta is not None and mean_delta <= -0.1)
    )
    return {
        "todas_validas": valid, "menos_rotas": sum(d < 0 for d in fleet),
        "mais_rotas": sum(d > 0 for d in fleet), "saldo_rotas": sum(fleet),
        "distancia_media_empatados_pct": mean_delta, "passa": passes,
    }


comparisons = {name: compare(name) for name in arms if name != control}
accepted = [name for name, row in comparisons.items() if row["passa"]]
winner = min(accepted, key=lambda name: (
    comparisons[name]["saldo_rotas"],
    comparisons[name]["distancia_media_empatados_pct"] or 0.0,
), default=control)
verdict = {"comparacoes": comparisons, "selecionado": winner}
write_json(out / "summary.json", {"manifesto": manifest, "pares": pairs, **verdict})
print(json.dumps(verdict), flush=True)

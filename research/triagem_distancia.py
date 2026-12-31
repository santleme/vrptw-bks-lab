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
parser = argparse.ArgumentParser(description="Repete a triagem pareada do solver sequencial.")
parser.add_argument("--data", type=Path, required=True, help="diretório data/xtw")
parser.add_argument("--out", type=Path, required=True, help="diretório novo para os resultados")
parser.add_argument("--cores", type=int, nargs="+", default=list(range(0, 16, 2)),
                    help="IDs de CPUs, um por núcleo físico")
args = parser.parse_args()
data, out = args.data.resolve(), args.out.resolve()
out.mkdir(parents=True)
sys.path.insert(0, str(trial / "harness"))
from safefs import read_bytes
import verify

arms = {"controle": "c4b9c32", "candidato": "45f13b5"}
flags = ["-O3", "-march=x86-64-v3", "-std=c++17"]
instances = [701, 837, 895, 957, 1001]
seeds = [74, 75, 76]
cores = args.cores
limit = 60

def git(*args):
    return subprocess.check_output(["git", "-C", trial, *args], timeout=20)

def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n")

def compile_arm(name, revision):
    src = out / f"{name}.cpp"
    src.write_bytes(git("show", f"{revision}:workspace/exp/champion_seq.cpp"))
    subprocess.run(["g++", *flags, src, "-o", out / name], timeout=120, check=True)

manifest = {
    "preregistro": git("rev-parse", "a0e693e").decode().strip(),
    "revisoes": {name: git("rev-parse", rev).decode().strip() for name, rev in arms.items()},
    "gcc": subprocess.check_output(["g++", "-dumpfullversion"], timeout=10).decode().strip(),
    "flags": flags,
    "limite": limit,
    "cpus": cores,
    "instancias": {n: hashlib.sha256(read_bytes(data, f"XTW-n{n}.vrp")).hexdigest() for n in instances},
    "sementes": seeds,
}
write_json(out / "manifest.json", manifest)

with ThreadPoolExecutor(2) as pool:
    list(pool.map(lambda item: compile_arm(*item), arms.items()))

available = queue.Queue()
for core in cores:
    available.put(core)

def run_pair(job):
    index, (n, seed) = job
    path = data / f"XTW-n{n}.vrp"
    inst = verify.read_instance(path)
    core = available.get()
    order = list(arms) if index % 2 == 0 else list(reversed(arms))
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

valid = all(p[a]["viavel"] and p[a]["codigo"] == 0 for p in pairs for a in arms)
fleet = [p["candidato"]["rotas"] - p["controle"]["rotas"] for p in pairs]
tied = [
    100 * (p["candidato"]["distancia"] / p["controle"]["distancia"] - 1)
    for p, change in zip(pairs, fleet) if change == 0
]
mean_delta = statistics.mean(tied) if tied else None
passes = valid and max(fleet) <= 0 and (
    (min(fleet) < 0 and (mean_delta is None or mean_delta <= 0.3))
    or (min(fleet) == 0 and mean_delta is not None and mean_delta <= -0.1)
)
summary = {
    "manifesto": manifest, "pares": pairs, "todas_validas": valid,
    "menos_rotas": sum(d < 0 for d in fleet), "mais_rotas": sum(d > 0 for d in fleet),
    "distancia_media_empatados_pct": mean_delta, "passa": passes,
}
write_json(out / "summary.json", summary)
print({k: v for k, v in summary.items() if k not in ("manifesto", "pares")}, flush=True)

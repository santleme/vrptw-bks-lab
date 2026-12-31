"""Piloto da fase de frota: CONTROLE x F3 x CICLO x RECOMECO (FLEET_ARM em champion_seq.cpp).

  python research/fleet_diag/pilot_run.py --data DADOS --out PASTA --first 61 --seeds 4
  (etapa 2, mesma PASTA)  ... --first 65 --seeds 4 --arms controle,ciclo

Cada execução terminada fica em PASTA/*/result.json; repetir o comando retoma de onde parou. Sementes e braços podem
mudar de uma chamada para a outra; o resumo cobre tudo o que está na pasta.
"""
import argparse
import fcntl
import hashlib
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

ARMS = ["controle", "f3", "ciclo", "recomeco"]  # índice = FLEET_ARM
INST = {"xtw/XTW-n1001": 35, "xtw/XTW-n701": 25}  # rotas do recorde
PAIRS, MARGIN = 16, 4  # o critério vale com 16 execuções por braço
FLAGS = ["-O3", "-march=x86-64-v3", "-std=c++17", "-DFLEET_ONLY"]


def fields(line):
    return dict(re.findall(r"(\w+)=(\S+)", line))


def parse_log(text):
    """Telemetria do solver: cortes [v, k, novo recorde da execução?, origem], contadores e tempos virtuais."""
    cuts = [fields(x) for x in text.splitlines() if x.startswith("corte ")]
    end = fields(re.search(r"^piloto .*", text, re.M)[0])
    out = {k: int(end[k]) for k in ("travamentos", "perturbacoes", "recomecos", "parada")}
    out |= {k: float(end[k]) for k in ("B", "v", "frac_frota", "frac_pert")}
    out["it"] = int(fields(re.search(r"^frota .*", text, re.M)[0])["it"])
    out["cortes"] = [[float(c["v"]), int(c["k"]), int(c["global"]), c["em"]] for c in cuts]
    out["ultimo_corte"] = max((c[0] for c in out["cortes"] if c[2]), default=0.0)
    return out


def summary(res):
    wins = {arm: {} for arm in ARMS}  # (instância, semente) -> chegou ao recorde
    for name, rec in INST.items():
        print(f"\n{name} (recorde {rec})")
        for arm in ARMS:
            v = [r for r in res if r["arm"] == arm and name.endswith(r["inst"])]
            wins[arm] |= {(r["inst"], r["seed"]): r["k"] <= rec for r in v}
            print(f"  {arm:9} sucessos {sum(r['k'] <= rec for r in v)}/{len(v)}  rotas {[r['k'] for r in v]}  "
                  f"sementes {[r['seed'] for r in v]}\n"
                  f"            ultimo corte (s virtuais) {[round(r['ultimo_corte'], 1) for r in v]}  "
                  f"uso do orçamento {[round(r['v'] / r['B'], 3) for r in v]}\n"
                  f"            travamentos {[r['travamentos'] for r in v]}  "
                  f"fração em perturbação {[round(r['frac_pert'], 3) for r in v]}")
    print("\ntotal, contra o controle nas mesmas instâncias e sementes:")
    ctl = wins["controle"]
    print(f"  controle  {sum(ctl.values())}/{len(ctl)}")
    for arm in ARMS[1:]:
        both = wins[arm].keys() & ctl.keys()
        w, c = sum(wins[arm][x] for x in both), sum(ctl[x] for x in both)
        verdict = ("PASSA" if w >= c + MARGIN else "não passa") if len(both) == PAIRS else f"parcial, faltam {PAIRS - len(both)}"
        print(f"  {arm:9} {w}/{len(both)} contra {c}/{len(both)}: {verdict} (critério: >= controle + {MARGIN} em {PAIRS})")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--first", type=int, required=True, help="primeira semente")
    ap.add_argument("--seeds", type=int, default=8, help="quantas sementes a partir de --first")
    ap.add_argument("--arms", default=",".join(ARMS), help="braços a executar")
    ap.add_argument("--scale", type=float, default=1.0, help="só para ensaio: fração do tempo oficial")
    ap.add_argument("--jobs", type=int, default=6, help="execuções simultâneas, uma por núcleo físico")
    ap.add_argument("--cores", help="núcleos a usar, ex. 6,8,10 (padrão: 0,2,4... até --jobs)")
    a = ap.parse_args()
    arms = a.arms.split(",")
    if not set(arms) <= set(ARMS):
        ap.error(f"braços válidos: {ARMS}")
    cpus = [int(c) for c in a.cores.split(",")] if a.cores else list(range(0, 2 * a.jobs, 2))
    a.out.mkdir(parents=True, exist_ok=True)
    lock = open(a.out / "lock", "w")
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)  # dois executores na mesma pasta se atrapalhariam
    src = ROOT / "workspace/exp/champion_seq.cpp"
    sha = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()  # noqa: E731
    conf = json.dumps({"fonte": sha(src), "flags": FLAGS, "scale": a.scale,
                       "gcc": subprocess.check_output(["g++", "-dumpfullversion"], text=True, timeout=30).strip(),
                       "dados": {i: sha(a.data / f"{i}.vrp") for i in INST}})
    mark = a.out / "config.json"
    if mark.exists():
        if mark.read_text() != conf:
            sys.exit("pasta de outro teste ou de outra versão do solver")
    elif any(p.name != "lock" for p in a.out.iterdir()):
        sys.exit("a pasta já tem outros arquivos")
    mark.write_text(conf)
    for i, arm in enumerate(ARMS):
        subprocess.run(["taskset", "-c", str(cpus[0]), "g++", *FLAGS, f"-DFLEET_ARM={i}", src, "-o", a.out / arm],
                       check=True, timeout=300)
    cores = queue.Queue()
    for c in cpus:
        cores.put(c)

    def run(job):
        seed, name, arm = job
        path = a.data / f"{name}.vrp"
        d = a.out / f"{path.stem}_{arm}_{seed}"
        d.mkdir(exist_ok=True)
        if (d / "result.json").exists():
            return json.loads((d / "result.json").read_text())
        inst = verify.read_instance(path)
        limit, core, t = 1.8 * inst["n"] * a.scale, cores.get(), time.monotonic()
        try:
            with open(d / "out.sol", "w") as out, open(d / "err.log", "w") as err:
                # pdeathsig: se o executor morrer, o solver morre junto e não escreve por cima da retomada
                p = subprocess.run(["setpriv", "--pdeathsig", "KILL", "taskset", "-c", str(core), a.out / arm, path,
                                    f"{limit:g}", str(seed)], stdout=out, stderr=err, timeout=limit + 60)
        finally:
            cores.put(core)
        real = time.monotonic() - t
        ok, k, dist, why = verify.check(inst, verify.parse_solutions((d / "out.sol").read_text()))
        if p.returncode or not ok:
            raise RuntimeError(f"{job}: código {p.returncode}, {why}")
        log = parse_log((d / "err.log").read_text())
        if log["parada"]:  # sinal ou relógio real: a trajetória foi cortada no meio e não vale
            raise RuntimeError(f"{job}: parou pelo relógio real ou por sinal")
        r = {"inst": path.stem, "seed": seed, "arm": arm, "k": k, "dist": dist, "real": real, "limite": limit, **log}
        (d / "result.tmp").write_text(json.dumps(r))
        (d / "result.tmp").replace(d / "result.json")
        print(json.dumps({x: r[x] for x in r if x != "cortes"}), flush=True)
        return r

    jobs = [(s, i, arm) for s in range(a.first, a.first + a.seeds) for i in INST for arm in ARMS if arm in arms]
    with ThreadPoolExecutor(len(cpus)) as ex:
        try:
            list(ex.map(run, jobs))
        except KeyboardInterrupt:
            os._exit(130)  # sem esperar a fila; os solvers morrem pelo pdeathsig
    res = sorted((json.loads(p.read_text()) for p in a.out.glob("*/result.json")), key=lambda r: r["seed"])
    (a.out / "summary.json").write_text(json.dumps(res, indent=1))
    summary(res)


if __name__ == "__main__":
    main()

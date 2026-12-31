"""Mede o solver sequencial em instâncias públicas XLTW-Test."""

import argparse
import hashlib
from itertools import product
import json
import math
import platform
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from harness import safefs, verify
from research.competition.export_results import MAX_SHEET_SEED
from research.report_runs.protocol import measure_solver, physical_cpu_groups

SOURCE = ROOT / "workspace/exp/champion_seq.cpp"
VERIFIER = ROOT / "harness/verify.py"
PUBLIC_NAME = re.compile(r"XLTW-Test-n([1-9][0-9]*)")
PHASE = re.compile(r"(\S+) rotas=(\d+) dist=(\d+) it=(\d+) virtual=([\d.]+) real=([\d.]+)")


def public_inputs(data, names):
    data = data.resolve(strict=True)
    if "sealed" in data.parts:
        raise ValueError("use somente dados públicos de XLTW-Test")
    for name in names:
        match = PUBLIC_NAME.fullmatch(name)
        if not match or name == "XLTW-Test-n1281":
            raise ValueError(f"instância indisponível para este fluxo: {name}")
        path = data / f"{name}.vrp"
        if path.is_symlink() or not path.is_file():
            raise ValueError(f"arquivo público não encontrado: {path}")
        yield name, int(match[1]), path


def cpu_selection(explicit):
    siblings = physical_cpu_groups()
    if explicit is None:
        return [group[0] for group in siblings]
    selected = [int(part) for part in explicit.split(",")]
    if len(set(selected)) != len(selected) or not set(selected) <= {c for core in siblings for c in core}:
        raise ValueError("CPUs precisam ser distintas e estar na afinidade do processo")
    if any(len(set(selected).intersection(core)) > 1 for core in siblings):
        raise ValueError("selecione no máximo uma CPU lógica por núcleo físico")
    return selected


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def output_json(path, obj):
    with path.open("x", encoding="utf-8") as file:
        json.dump(obj, file, ensure_ascii=False, indent=2, allow_nan=False)
        file.write("\n")


def stage_binary(out, args):
    requested_revision = args.revision or "HEAD"
    revision = subprocess.check_output(
        ["git", "rev-parse", "--verify", "--end-of-options", f"{requested_revision}^{{commit}}"],
        cwd=ROOT, text=True, timeout=10,
    ).strip()
    committed = subprocess.check_output(
        ["git", "show", f"{revision}:{SOURCE.relative_to(ROOT).as_posix()}"], cwd=ROOT, timeout=10,
    )
    source = committed if args.revision else SOURCE.read_bytes()
    snapshot = out / SOURCE.name
    snapshot.write_bytes(source)
    compiler = subprocess.check_output([args.cxx, "--version"], text=True, timeout=10).splitlines()[0]
    flags = ["-O3", f"-march={args.march}", "-std=c++17"]
    if args.pace is not None:
        flags.append(f"-DPACE={args.pace}")
    binary = out / "solver"
    subprocess.run([args.cxx, *flags, str(snapshot), "-o", str(binary)], timeout=120, check=True)
    return binary, {
        "git_commit": revision,
        "source_matches_git_commit": source == committed,
        "source_sha256": digest(snapshot),
        "binary_sha256": digest(binary),
        "compiler": compiler,
        "flags": flags,
        "verifier_sha256": digest(VERIFIER),
    }


def stage_inputs(out, files, smoke):
    input_dir = out / "instances"
    input_dir.mkdir()
    inputs = {}
    for name, dimension, path in files:
        input_file = input_dir / path.name
        input_file.write_bytes(safefs.read_bytes(path.parent, path.name))
        instance = verify.read_instance(input_file)
        if instance["n"] != dimension - 1:
            raise ValueError(f"DIMENSION não corresponde ao nome {path.name}")
        official = round(1.8 * instance["n"], 1)
        if smoke is not None and smoke > official:
            raise ValueError("o limite do ensaio precisa caber no prazo oficial")
        inputs[name] = (input_file, instance, official, digest(input_file))
    return inputs


def phase_samples(log):
    samples = []
    raw = safefs.read_bytes(log.parent, log.name).decode("utf-8", errors="replace")
    for line in raw.splitlines():
        match = PHASE.fullmatch(line)
        if match:
            phase, routes, distance, iterations, virtual, elapsed = match.groups()
            samples.append({
                "phase": phase, "routes": int(routes), "distance": int(distance),
                "iterations": int(iterations), "virtual_s": float(virtual), "real_s": float(elapsed),
            })
    return samples


def run_case(out, binary, name, seed, cpu, info, smoke):
    input_file, instance, official, instance_sha256 = info
    limit_s = official if smoke is None else smoke
    prefix = out / f"{name}_s{seed}"
    stdout, stderr = prefix.with_suffix(".stdout"), prefix.with_suffix(".log")
    result = measure_solver(
        ["taskset", "-c", str(cpu), str(binary), str(input_file), str(limit_s), str(seed)],
        instance, limit_s, stdout, stderr,
    )
    solution = result.pop("solution")
    if solution is not None:
        prefix.with_suffix(".sol").write_text(solution, encoding="utf-8")
    phases = phase_samples(stderr)
    return {
        "instance": name,
        "seed": seed,
        "n": instance["n"],
        "cpu": cpu,
        "instance_sha256": instance_sha256,
        "limit_s": limit_s,
        "official_limit_s": official,
        **result,
        "phases": phases,
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, required=True, help="diretório das instâncias públicas XLTW-Test")
    parser.add_argument("--out", type=Path, required=True, help="novo diretório de artefatos")
    parser.add_argument("--instances", nargs="+", required=True, metavar="XLTW-Test-n1048")
    parser.add_argument("--seeds", nargs="+", type=int, default=[1, 2, 3])
    parser.add_argument("--cpus", help="CPUs lógicas separadas por vírgula, uma por núcleo físico")
    parser.add_argument("--smoke-seconds", type=float, help="limite curto para testar o executor")
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--march", default="x86-64-v3")
    parser.add_argument("--revision", help="compila o solver registrado nesse commit em vez do fonte local")
    parser.add_argument("--pace", type=float, help="substitui PACE no binário compilado")
    args = parser.parse_args(argv)
    if len(args.instances) != len(set(args.instances)) or len(args.seeds) != len(set(args.seeds)):
        parser.error("instâncias e sementes não podem se repetir")
    if any(abs(seed) > MAX_SHEET_SEED for seed in args.seeds):
        parser.error(f"sementes precisam caber na faixa da planilha oficial (±{MAX_SHEET_SEED})")
    if args.smoke_seconds is not None and (not math.isfinite(args.smoke_seconds) or args.smoke_seconds <= 0):
        parser.error("--smoke-seconds precisa ser positivo e finito")
    if args.pace is not None and not (0 < args.pace <= 1):
        parser.error("--pace precisa estar no intervalo (0, 1]")

    try:
        files = list(public_inputs(args.data, args.instances))
        cpus = cpu_selection(args.cpus)
        out = args.out.resolve()
        out.mkdir(parents=True)
        inputs = stage_inputs(out, files, args.smoke_seconds)
        binary, provenance = stage_binary(out, args)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.error(str(error))

    def run(cpu, jobs):
        rows = []
        for name, seed in jobs:
            row = run_case(out, binary, name, seed, cpu, inputs[name], args.smoke_seconds)
            output_json(out / f"{name}_s{seed}.json", row)
            print(f"{row['instance']} s{row['seed']}: {row['routes']} / {row['distance']} ({row['why']})", flush=True)
            rows.append(row)
        return rows

    jobs = list(product(args.instances, args.seeds))
    with ThreadPoolExecutor(max_workers=len(cpus)) as pool:
        futures = [pool.submit(run, cpu, jobs[i::len(cpus)]) for i, cpu in enumerate(cpus) if i < len(jobs)]
        rows = [row for future in as_completed(futures) for row in future.result()]

    rows.sort(key=lambda row: (row["instance"], row["seed"]))
    cpu_model = platform.processor()
    for line in Path("/proc/cpuinfo").read_text().splitlines():
        if line.startswith("model name"):
            cpu_model = line.split(":", 1)[1].strip()
            break
    output_json(out / "summary.json", {
        "schema_version": 1,
        "mode": "official" if args.smoke_seconds is None else "smoke",
        "cpu": cpu_model,
        "provenance": provenance,
        "rows": rows,
    })
    return 0 if all(row["ok"] for row in rows) else 1


if __name__ == "__main__":
    sys.exit(main())

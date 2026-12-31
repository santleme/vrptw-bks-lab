"""Prepare verified XLTW improvements against a local CVRPLib BKS snapshot."""

import argparse
import json
import re
from pathlib import Path, PurePosixPath

from harness import safefs, verify


INSTANCE_NAME = re.compile(r"XLTW-(?!Test-)[A-Za-z0-9][A-Za-z0-9_-]*")


def prepare(data_dir, snapshot, candidate_root, attempts):
    best = {}
    counts = {}
    instances = {}
    seen = set()
    for attempt in attempts:
        name = attempt["instance"]
        filename = PurePosixPath(attempt["solution"]).as_posix()
        if (name, filename) in seen:
            raise ValueError(f"tentativa duplicada: {(name, filename)}")
        seen.add((name, filename))
        if not INSTANCE_NAME.fullmatch(name) or name not in snapshot:
            raise ValueError(f"instância fora da tabela BKS: {name}")
        current = snapshot[name]
        incumbent = current["routes"], current["distance"]
        if (
            type(incumbent[0]) is not int or incumbent[0] < 1
            or type(incumbent[1]) is not int or incumbent[1] < 0
        ):
            raise ValueError(f"BKS inválida: {name}")
        if name not in instances:
            path = data_dir / f"{name}.vrp"
            if path.is_symlink():
                raise ValueError(f"atalho para instância não permitido: {path}")
            instances[name] = verify.read_instance(path)
        routes = verify.parse_solutions(safefs.read_bytes(candidate_root, filename).decode("utf-8"))
        ok, vehicles, distance, _ = verify.check(instances[name], routes)
        by_instance = counts.setdefault(name, {"tentativas": 0, "viaveis": 0, "melhoras": 0})
        by_instance["tentativas"] += 1
        by_instance["viaveis"] += int(ok)
        score = (vehicles, distance)
        if not ok or score >= incumbent:
            continue
        by_instance["melhoras"] += 1
        if name not in best or score < best[name]["objective"]:
            best[name] = {
                "instance": name, "source": filename, "bks": incumbent,
                "objective": score, "routes": routes,
            }
    for name, row in counts.items():
        row["taxa_observada"] = row["melhoras"] / row["tentativas"]
    ordered = sorted(best.values(), key=lambda row: (
        row["objective"][0] - row["bks"][0],
        (row["objective"][1] - row["bks"][1]) / max(1, row["bks"][1]),
        row["instance"],
    ))
    return ordered, counts


def write_queue(output, candidates, counts):
    output.mkdir(parents=True)
    queue = []
    for row in candidates:
        routes = row["routes"]
        filename = f"{row['instance']}.sol"
        lines = [f"Route #{index}: {' '.join(map(str, route))}" for index, route in enumerate(routes, 1)]
        lines.append(f"Cost: {row['objective'][1]}")
        (output / filename).write_text("\n".join(lines) + "\n", encoding="utf-8")
        queue.append({key: value for key, value in row.items() if key != "routes"} | {"solution": filename})
    priority = sorted(counts, key=lambda name: (
        -counts[name]["taxa_observada"], -counts[name]["melhoras"], name,
    ))
    report = {"ready": queue, "observed": counts, "priority_by_observed_hit_rate": priority}
    (output / "queue.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, required=True, help="diretório de instâncias autorizadas")
    parser.add_argument("--bks", type=Path, required=True, help="snapshot JSON com routes e distance por instância")
    parser.add_argument("--attempts", type=Path, required=True, help="manifesto JSONL de soluções")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        data = args.data.resolve()
        if "sealed" in data.parts:
            raise ValueError("o holdout lacrado não é entrada da competição")
        snapshot = json.loads(args.bks.read_text(encoding="utf-8"))
        manifest = safefs.read_bytes(args.attempts.parent, args.attempts.name).decode("utf-8")
        attempts = [json.loads(line) for line in manifest.splitlines() if line.strip()]
        candidates, counts = prepare(data, snapshot, args.attempts.parent, attempts)
        write_queue(args.out, candidates, counts)
    except (KeyError, OSError, TypeError, ValueError) as exc:
        parser.exit(2, f"erro: {exc}\n")
    print(f"{len(candidates)} melhorias verificadas: {args.out / 'queue.json'}")


if __name__ == "__main__":
    main()

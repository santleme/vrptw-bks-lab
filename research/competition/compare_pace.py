"""Compare duas campanhas de PACE no protocolo XLTW-Test."""

import argparse
import json
from collections import defaultdict
from pathlib import Path
from statistics import mean


INSTANCES = (1048, 2028, 3975, 5061, 10001)
SEEDS = (81, 82, 83)
EXPECTED = {(f"XLTW-Test-n{n}", seed) for n in INSTANCES for seed in SEEDS}


def index(summary):
    if summary.get("schema_version") != 1 or summary.get("mode") != "official":
        raise ValueError("compare resumos v1 no orçamento oficial")
    pairs = {(row["instance"], row["seed"]): row for row in summary["rows"]}
    if pairs.keys() != EXPECTED or len(pairs) != len(summary["rows"]):
        raise ValueError("resumo não contém exatamente os 15 pares pré-registrados")
    return pairs


def reached_reheat(row):
    return any(p["phase"] == "inicio_reaquece" and p["real_s"] < row["limit_s"] for p in row["phases"])


def compare(control, candidate):
    ref, alt = index(control), index(candidate)
    left, right = control["provenance"], candidate["provenance"]
    same_fields = ("source_sha256", "compiler", "verifier_sha256")
    if control["cpu"] != candidate["cpu"] or any(left[field] != right[field] for field in same_fields):
        raise ValueError("hardware, fonte, compilador ou verificador divergente")
    if "-DPACE=0.6" not in left["flags"] or [
        "-DPACE=0.48" if flag == "-DPACE=0.6" else flag for flag in left["flags"]
    ] != right["flags"]:
        raise ValueError("compare --pace 0.60 contra --pace 0.48 com as demais opções idênticas")

    scores = []
    tied = defaultdict(list)
    for key in sorted(ref):
        a, b = ref[key], alt[key]
        if any(a[field] != b[field] for field in ("cpu", "instance_sha256", "limit_s")):
            raise ValueError(f"afinidade, dados ou prazo divergentes: {key}")
        customers = int(key[0].rsplit("-n", 1)[1]) - 1
        if a["limit_s"] != round(1.8 * customers, 1):
            raise ValueError(f"prazo fora do pré-registro: {key}")
        if a["ok"] is not True or b["ok"] is not True:
            raise ValueError(f"execução inelegível: {key}")
        if a["distance"] <= 0 or b["distance"] <= 0:
            raise ValueError(f"distância inválida: {key}")
        fleet = b["routes"] - a["routes"]
        distance = None
        if fleet == 0:
            distance = 100 * (b["distance"] / a["distance"] - 1)
            tied[key[0]].append(distance)
        scores.append({"instance": key[0], "seed": key[1], "delta_routes": fleet, "delta_distance_pct": distance})

    fewer = sum(row["delta_routes"] < 0 for row in scores)
    more = sum(row["delta_routes"] > 0 for row in scores)
    average = mean(mean(deltas) for deltas in tied.values()) if tied else None
    ref_reheated = sum(reached_reheat(row) for row in ref.values())
    alt_reheated = sum(reached_reheat(row) for row in alt.values())
    passes = not more and alt_reheated > ref_reheated and (
        (fewer > 0 and (average is None or average <= 0.3))
        or (fewer == 0 and average is not None and average <= -0.1)
    )
    return {
        "pares": scores, "menos_rotas": fewer, "mais_rotas": more,
        "distancia_media_por_instancia_pct": average, "reaquecimento_controle": ref_reheated,
        "reaquecimento_candidato": alt_reheated, "passa": passes,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("control", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    try:
        result = compare(*(json.loads(path.read_text(encoding="utf-8")) for path in (args.control, args.candidate)))
    except (KeyError, OSError, TypeError, ValueError) as exc:
        parser.exit(2, f"erro: {exc}\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()

"""Fill a CVRPLib results workbook with verified official-protocol runs."""

import argparse
import json
import math
import re
from pathlib import Path


COLUMNS = ("instance", "seed", "time_limit_s", "vehicles", "distance")
INSTANCE_NAME = re.compile(r"XLTW-Test-n([1-9][0-9]*)")
DIGEST = re.compile(r"[a-f0-9]{64}")
MAX_SHEET_SEED = 999_999_999_999_999


def collect_rows(summaries):
    binary = None
    instance_hashes = {}
    results = {}
    excluded = 0
    for summary in summaries:
        if summary.get("schema_version") != 1 or summary.get("mode") != "official":
            raise ValueError("use apenas resumos v1 de execuções no protocolo oficial")
        digest = summary["provenance"]["binary_sha256"]
        if not DIGEST.fullmatch(digest) or (binary is not None and binary != digest):
            raise ValueError("os resumos devem ter o mesmo SHA-256 de binário")
        binary = digest
        for row in summary["rows"]:
            if row["ok"] is not True:
                excluded += 1
                continue
            name, seed = row["instance"], row["seed"]
            match = INSTANCE_NAME.fullmatch(name)
            if not match or type(seed) is not int or abs(seed) > MAX_SHEET_SEED:
                raise ValueError(f"instância ou semente inválida: {(name, seed)}")
            n, limit, observed = row["n"], row["limit_s"], row["solution_s"]
            vehicles, distance = row["routes"], row["distance"]
            if (
                type(n) is not int or n < 1 or n != int(match[1]) - 1
                or not math.isclose(limit, 1.8 * n, rel_tol=0, abs_tol=1e-6)
                or not 0 <= observed <= limit
            ):
                raise ValueError(f"orçamento ou horário da solução inválido: {(name, seed)}")
            if type(vehicles) is not int or not 1 <= vehicles <= n or type(distance) is not int or distance < 0:
                raise ValueError(f"objetivo inválido: {(name, seed)}")
            instance_hash = row["instance_sha256"]
            if not DIGEST.fullmatch(instance_hash) or instance_hashes.setdefault(name, instance_hash) != instance_hash:
                raise ValueError(f"hash da instância divergente: {name}")
            pair = (name, seed)
            if pair in results:
                raise ValueError(f"par duplicado: {pair}")
            results[pair] = (name, seed, round(limit, 6), vehicles, distance)
    if not results:
        raise ValueError("nenhuma execução elegível")
    return sorted(results.values(), key=lambda row: (int(row[0].split("-n")[-1]), row[1])), excluded


def fill_template(template, output, rows):
    try:
        from openpyxl import load_workbook
    except ImportError as exc:
        raise ValueError("instale openpyxl para preencher o modelo XLSX") from exc

    workbook = load_workbook(template)
    try:
        if "Results" not in workbook.sheetnames:
            raise ValueError("o modelo deve ter a aba Results")
        sheet = workbook["Results"]
        header = tuple(cell.value for cell in sheet[1])
        if header != COLUMNS:
            raise ValueError(f"colunas inesperadas no modelo: {header}")
        accepted = {name for (name,) in sheet.iter_rows(min_row=2, max_col=1, values_only=True)}
        unknown = {row[0] for row in rows} - accepted
        if unknown:
            raise ValueError(f"instâncias ausentes no modelo oficial: {', '.join(sorted(unknown))}")
        if sheet.max_row > 1:
            sheet.delete_rows(2, sheet.max_row - 1)
        for row in rows:
            sheet.append(row)
        bounds = f"A1:E{sheet.max_row}"
        for table in sheet.tables.values():
            table.ref = bounds
            if table.autoFilter is not None:
                table.autoFilter.ref = bounds
        if sheet.auto_filter.ref:
            sheet.auto_filter.ref = bounds
        with output.open("xb") as file:
            workbook.save(file)
    finally:
        workbook.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--template", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("summaries", type=Path, nargs="+")
    args = parser.parse_args()
    if args.template.suffix.lower() != ".xlsx" or args.out.suffix.lower() != ".xlsx":
        parser.error("--template e --out devem ser arquivos .xlsx")
    try:
        rows, excluded = collect_rows(json.loads(path.read_text(encoding="utf-8")) for path in args.summaries)
        fill_template(args.template, args.out, rows)
    except (KeyError, OSError, TypeError, ValueError) as exc:
        parser.exit(2, f"erro: {exc}\n")
    print(f"{len(rows)} resultados exportados, {excluded} execuções inelegíveis omitidas: {args.out}")


if __name__ == "__main__":
    main()

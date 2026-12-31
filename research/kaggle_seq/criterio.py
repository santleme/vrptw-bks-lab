"""Reverifica o teste pareado de frota, a partir dos resultados baixados do Kaggle."""
import argparse
import hashlib
import json
import math
import re
import statistics
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from harness import safefs, verify  # noqa: E402
from research.report_runs.protocol import admissible_exit


PARTES = {"a": (1001, 701), "b": (957, 895)}
SEMENTES = (71, 72, 73)
MOTORES = ("antigo", "sequencia")
PROTOCOLO = "kaggle-seq-deadline-v1"


def limite_oficial(inst):
    return 18 * inst["n"] / 10


def placar_local(path):
    dados = {}
    for linha in path.read_text().splitlines():
        inst, motor, semente, *_ = linha.split()
        if motor == "antigo":
            rotas = int(re.search(r"rotas=(\d+)", linha)[1])
            distancia = int(re.search(r"distancia=(\d+)", linha)[1])
            dados[int(inst[1:]), int(semente)] = rotas, distancia
    return dados


def validar_medicao(row, limite):
    if row.get("viavel") is not True or row.get("protocol_errors") != 0:
        raise ValueError("execução sem solução válida ou com saída fora do protocolo")
    if row.get("limite_s") != limite:
        raise ValueError("orçamento diferente do oficial")
    instante = row.get("solution_s")
    if not isinstance(instante, (int, float)) or not math.isfinite(instante) or not 0 <= instante <= limite:
        raise ValueError("solução registrada fora do prazo")
    duracao = row.get("segundos")
    captura = row.get("capture_s")
    if (
        not isinstance(duracao, (int, float)) or not isinstance(captura, (int, float))
        or not math.isfinite(duracao) or not math.isfinite(captura)
        or not 0 <= duracao <= captura or instante > captura
    ):
        raise ValueError("tempo de processo incoerente")
    if not admissible_exit(row.get("termination"), row.get("codigo"), row.get("timed_out"), row.get("killed")):
        raise ValueError("status de encerramento incoerente com o protocolo")


def avaliar(dados, locais):
    comparacoes = []
    ids = sorted({inst for inst, _, _ in dados})
    for inst in ids:
        sequencia = [dados[inst, "sequencia", s] for s in SEMENTES]
        antigo = [dados[inst, "antigo", s] for s in SEMENTES]
        local = [locais[inst, s] for s in SEMENTES]
        k_local, k_antigo, k_seq = (sum(k for k, _ in grupo) for grupo in (local, antigo, sequencia))
        usa_kaggle = [k for k, _ in local] != [k for k, _ in antigo]
        k_controle = k_antigo if usa_kaggle else k_local
        d_local, d_antigo, d_seq = (statistics.mean(d for _, d in grupo)
                                  for grupo in (local, antigo, sequencia))
        comparacoes.append({
            "instancia": inst, "rotas": (k_local, k_antigo, k_seq),
            "controle_frota": "Kaggle" if usa_kaggle else "local",
            "delta_rotas": k_seq - k_controle,
            "delta_distancia_kaggle_pct": 100 * (d_seq / d_antigo - 1),
            "delta_distancia_local_pct": 100 * (d_seq / d_local - 1),
        })
    empates = [c for c in comparacoes if c["delta_rotas"] == 0]
    media = statistics.mean(c["delta_distancia_kaggle_pct"] for c in empates) if empates else None
    passou = (
        all(c["delta_rotas"] <= 0 for c in comparacoes)
        and any(c["delta_rotas"] < 0 for c in comparacoes)
        and (media is None or media <= 0.3)
    )
    return {"passou": passou, "media_empatadas_pct": media, "instancias": comparacoes}


def reverificar(saida, diretorio_dados):
    dados = {}
    manifesto = None
    for parte, instancias in PARTES.items():
        atual = json.loads(safefs.read_bytes(saida, f"{parte}/manifesto.json"))
        if atual.get("protocolo") != PROTOCOLO or atual.get("teste") is not False:
            raise ValueError(f"{parte}: placar requer execuções oficiais sob {PROTOCOLO}")
        if manifesto is not None and atual != manifesto:
            raise ValueError(f"{parte}: manifesto diverge da outra parte")
        manifesto = atual
        insumos = {}
        for inst in instancias:
            caminho = diretorio_dados / f"XTW-n{inst}.vrp"
            if hashlib.sha256(caminho.read_bytes()).hexdigest() != manifesto["instancias_sha256"][str(inst)]:
                raise ValueError(f"n{inst}: instância diverge do manifesto")
            insumos[inst] = verify.read_instance(caminho)
        esperados = {(inst, motor, semente)
                     for inst in instancias for motor in MOTORES for semente in SEMENTES}
        linhas = safefs.read_bytes(saida, f"{parte}/resultados.jsonl").splitlines()
        for linha in linhas:
            row = json.loads(linha)
            chave = row["instancia"], row["motor"], row["semente"]
            if chave not in esperados:
                raise ValueError(f"{parte}: execução inesperada ou duplicada {chave}")
            esperados.remove(chave)
            inst, motor, semente = chave
            try:
                validar_medicao(row, limite_oficial(insumos[inst]))
            except ValueError as exc:
                raise ValueError(f"{chave}: {exc}") from exc
            blob = safefs.read_bytes(saida, f"{parte}/n{inst}.{motor}.{semente}.sol")
            if hashlib.sha256(blob).hexdigest() != row["solucao_sha256"]:
                raise ValueError(f"{chave}: solução diverge do hash registrado")
            rotas = verify.parse_solutions(blob.decode("utf-8"))
            ok, k, d, motivo = verify.check(insumos[inst], rotas)
            if not ok or (k, d) != (row["rotas"], row["distancia"]):
                raise ValueError(f"{chave}: verificação independente diverge do placar ({motivo})")
            dados[chave] = k, d
        if esperados:
            raise ValueError(f"{parte}: faltam execuções {sorted(esperados)}")
    return dados


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("resultados", type=Path)
    parser.add_argument("dados_xtw", type=Path)
    args = parser.parse_args()
    try:
        dados = reverificar(args.resultados, args.dados_xtw)
        locais = placar_local(ROOT / "research/fleet_pen/results/placar_oficial.txt")
        veredito = avaliar(dados, locais)
    except (OSError, ValueError, KeyError) as exc:
        parser.exit(2, f"placar inválido: {exc}\n")
    print(json.dumps(veredito, ensure_ascii=False, indent=2))
    return 0 if veredito["passou"] else 1


if __name__ == "__main__":
    sys.exit(main())

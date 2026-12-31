"""Prepara o teste pareado XTW de frota. Sem --enviar, apenas gera os pacotes locais."""
import argparse
import base64
import hashlib
import io
import json
import lzma
from pathlib import Path
import subprocess
import sys
import tarfile

AQUI = Path(__file__).resolve().parent
ROOT = AQUI.parents[1]
sys.path.insert(0, str(ROOT))
from research.kaggle_seq.criterio import (
    MOTORES, PARTES, PROTOCOLO, SEMENTES, limite_oficial, placar_local, verify,
)

FONTE = ROOT / "workspace/exp/champion_seq.cpp"
PROTOCOLO_FONTE = ROOT / "research/report_runs/protocol.py"
FLAGS = ["-O3", "-march=x86-64-v3", "-std=c++17", "-static", "-s"]
OPCOES = {
    "sequencia": ["-DFLEET_PEN=1", "-DFLEET_SEQ=1"],
    "antigo": ["-DFLEET_PEN=0"],
}


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def configuracao(build, dados, teste):
    instancias = {i: dados / f"XTW-n{i}.vrp" for grupo in PARTES.values() for i in grupo}
    commit = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True, timeout=20)
    compilador = subprocess.check_output(["g++", "--version"], text=True, timeout=20).splitlines()[0]
    return {
        "protocolo": PROTOCOLO, "teste": teste, "commit": commit.strip(),
        "compilador": compilador, "solver_fonte_sha256": sha256(build / FONTE.name),
        "protocolo_fonte_sha256": sha256(PROTOCOLO_FONTE),
        "verificador_sha256": sha256(ROOT / "harness/verify.py"),
        "flags": {motor: FLAGS + OPCOES[motor] for motor in MOTORES},
        "binarios_sha256": {motor: sha256(build / motor) for motor in MOTORES},
        "instancias_sha256": {str(i): sha256(path) for i, path in instancias.items()},
        "limites_s": {str(i): 20 if teste else limite_oficial(verify.read_instance(path))
                      for i, path in instancias.items()},
        "sementes": SEMENTES,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--data", type=Path, required=True, help="pasta de instâncias públicas XTW")
    ap.add_argument("--out", type=Path, default=AQUI / "build")
    ap.add_argument("--enviar", action="store_true")
    ap.add_argument("--teste", action="store_true", help="limites de 20 s para conferir o pacote")
    args = ap.parse_args()

    arquivos = [FONTE, PROTOCOLO_FONTE, AQUI / "push.py", AQUI / "worker.py.tmpl", AQUI / "criterio.py"]
    if args.enviar:
        sujo = subprocess.check_output(
            ["git", "status", "--porcelain", "--", *arquivos], cwd=ROOT, text=True, timeout=20
        )
        if sujo:
            ap.exit(2, f"registre as mudanças antes de enviar:\n{sujo}")

    build = args.out.resolve()
    build.mkdir(parents=True)
    snapshot = build / FONTE.name
    snapshot.write_bytes(FONTE.read_bytes())
    for motor in MOTORES:
        subprocess.run(["g++", *FLAGS, *OPCOES[motor], snapshot, "-o", build / motor],
                       check=True, timeout=300)
    manifesto = configuracao(build, args.data, args.teste)
    (build / "manifesto.json").write_text(json.dumps(manifesto, indent=2) + "\n")
    local = placar_local(ROOT / "research/fleet_pen/results/placar_oficial.txt")
    (build / "antigo_local.json").write_text(json.dumps({f"{i}.{s}": score for (i, s), score in local.items()}))
    for parte, instancias in PARTES.items():
        buf = io.BytesIO()
        with tarfile.open(fileobj=buf, mode="w") as tar:
            arquivos = [
                *(build / motor for motor in MOTORES), build / "manifesto.json",
                build / "antigo_local.json", ROOT / "harness/verify.py",
                ROOT / "harness/safefs.py", PROTOCOLO_FONTE,
                *(args.data / f"XTW-n{i}.vrp" for i in instancias),
            ]
            for arquivo in arquivos:
                tar.add(arquivo, arquivo.name)
        pac = base64.b85encode(lzma.compress(buf.getvalue(), preset=9 | lzma.PRESET_EXTREME)).decode()
        worker = (AQUI / "worker.py.tmpl").read_text()
        worker = worker.replace("@PARTE@", parte).replace("@INSTANCIAS@", repr(instancias))
        dest = build / parte
        dest.mkdir()
        (dest / "main.py").write_text(f"PACOTE = {pac!r}\n" + worker)
        (dest / "kernel-metadata.json").write_text(json.dumps({
            "id": f"guzzbr/vrptw-seq-{parte}", "title": f"vrptw-seq-{parte}",
            "code_file": "main.py", "language": "python", "kernel_type": "script",
            "is_private": "true", "enable_gpu": "true", "enable_internet": "false",
            "dataset_sources": [], "competition_sources": [], "kernel_sources": [],
            "machine_shape": "NvidiaTeslaT4",
        }, indent=2))
        print(parte, (dest / "main.py").stat().st_size, "bytes")
        if args.enviar:
            result = subprocess.run(["kaggle", "kernels", "push", "-p", str(dest), "--accelerator", "NvidiaTeslaT4"],
                                    capture_output=True, text=True, timeout=180)
            print(result.stdout[-600:], result.stderr[-600:])
            if result.returncode:
                return result.returncode
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

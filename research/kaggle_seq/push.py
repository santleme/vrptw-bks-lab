"""Envia ao Kaggle (kernels privados, T4) o teste da sequência antigo -> novo; ver docs/PREREGISTRO_FROTA_PENALIZADA.md.

  python research/kaggle_seq/push.py --data DADOS_XTW [--enviar] [--teste]     # sem --enviar só monta em build/
  kaggle kernels output guzzbr/vrptw-seq-a -p PASTA                            # e -b: resultados
"""
import argparse, base64, io, json, lzma, re, subprocess, sys, tarfile
from pathlib import Path

AQUI = Path(__file__).resolve().parent
ROOT = AQUI.parents[1]
LIM = {"701": 1261, "895": 1611, "957": 1722, "1001": 1800}
PARTES = {"a": [1001, 701], "b": [957, 895]}

ap = argparse.ArgumentParser()
ap.add_argument("--data", type=Path, required=True)
ap.add_argument("--enviar", action="store_true")
ap.add_argument("--teste", action="store_true", help="limites de 20 s, para conferir o pacote")
a = ap.parse_args()
src = ROOT / "workspace/exp/champion_seq.cpp"
sujo = subprocess.run(["git", "status", "--porcelain", str(src), str(AQUI / "worker.py.tmpl"), str(AQUI / "push.py")],
                      cwd=ROOT, capture_output=True, text=True, check=True).stdout
if a.enviar and sujo:
    sys.exit("commite antes de enviar:\n" + sujo)
commit = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, capture_output=True, text=True, check=True).stdout.strip()
B = AQUI / "build"; B.mkdir(exist_ok=True)
for nome, op in (("sequencia", ["-DFLEET_PEN=1", "-DFLEET_SEQ=1"]), ("antigo", ["-DFLEET_PEN=0"])):
    subprocess.run(["g++", "-O3", "-march=x86-64-v3", "-std=c++17", "-static", "-s", *op, str(src), "-o", str(B / nome)],
                   check=True, timeout=300)
loc = {}
for l in (ROOT / "research/fleet_pen/results/placar_oficial.txt").read_text().splitlines():
    p = l.split()
    if p[1] == "antigo":
        loc[f"{p[0][1:]}.{p[2]}"] = [int(re.search(r"rotas=(\d+)", l)[1]), int(re.search(r"distancia=(\d+)", l)[1])]
(B / "antigo_local.json").write_text(json.dumps(loc))
for parte, inst in PARTES.items():
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w") as t:
        for f in (B / "sequencia", B / "antigo", B / "antigo_local.json", ROOT / "harness/verify.py",
                  *(a.data / f"XTW-n{i}.vrp" for i in inst)):
            t.add(f, f.name)
    pac = base64.b85encode(lzma.compress(buf.getvalue(), preset=9 | lzma.PRESET_EXTREME)).decode()
    w = (AQUI / "worker.py.tmpl").read_text()
    lim = {k: 20 for k in LIM} if a.teste else LIM
    for k, v in {"@PARTE@": parte, "@INSTANCIAS@": str(inst), "@COMMIT@": commit, "@LIMITES@": json.dumps(lim)}.items():
        w = w.replace(k, v)
    d = B / parte; d.mkdir(exist_ok=True)
    (d / "main.py").write_text(f"PACOTE = {pac!r}\n" + w)
    (d / "kernel-metadata.json").write_text(json.dumps(dict(
        id=f"guzzbr/vrptw-seq-{parte}", title=f"vrptw-seq-{parte}", code_file="main.py", language="python",
        kernel_type="script", is_private="true", enable_gpu="true", enable_internet="false", dataset_sources=[],
        competition_sources=[], kernel_sources=[], model_sources=[], machine_shape="NvidiaTeslaT4"), indent=1))
    print(parte, (d / "main.py").stat().st_size, "bytes")
    if a.enviar:
        r = subprocess.run(["kaggle", "kernels", "push", "-p", str(d), "--accelerator", "NvidiaTeslaT4"],
                           capture_output=True, text=True, timeout=180)
        print(r.stdout[-600:], r.stderr[-600:])
        if r.returncode:
            sys.exit(1)

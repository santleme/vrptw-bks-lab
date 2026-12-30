"""Envia ao Kaggle (3 kernels privados, T4, sem internet) o placar de tempo oficial (1.8*n) em 12 XTW abertas.

  python research/kaggle_seq/push_oficial.py --data DADOS [--enviar] [--teste]
"""
import argparse, base64, io, json, lzma, math, subprocess, sys, tarfile
from pathlib import Path

AQUI = Path(__file__).resolve().parent
ROOT = AQUI.parents[1]
PARTES = {
    "p1": [1001, 701, 573, 280],
    "p2": [979, 766, 685, 336],
    "p3": [957, 895, 502, 401],
}
SEMENTE = 71

ap = argparse.ArgumentParser()
ap.add_argument("--data", type=Path, required=True, help="diretório data/ contendo xtw/ e xtw_bks_table.json")
ap.add_argument("--enviar", action="store_true")
ap.add_argument("--teste", action="store_true", help="limites de 15 s para teste de fumaça")
ap.add_argument("--semente", type=int, default=SEMENTE)
a = ap.parse_args()

src = ROOT / "workspace/exp/champion_seq.cpp"
if a.enviar:
    sujo = subprocess.run(["git", "status", "--porcelain", str(src)], cwd=ROOT, capture_output=True, text=True, check=True).stdout
    if sujo:
        sys.exit("commite champion_seq.cpp antes de enviar:\n" + sujo)
commit = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, capture_output=True, text=True, check=True).stdout.strip()

B = AQUI / "build_oficial"
B.mkdir(exist_ok=True)
bin_path = B / "solver"
subprocess.run(["g++", "-O3", "-march=x86-64-v3", "-std=c++17", "-static", "-s", str(src), "-o", str(bin_path)],
               check=True, timeout=300)

bks = json.loads((a.data / "xtw_bks_table.json").read_text())
bks_slim = {f"XTW-n{i}": bks[f"XTW-n{i}"] for insts in PARTES.values() for i in insts}
(B / "bks.json").write_text(json.dumps(bks_slim))

for parte, insts in PARTES.items():
    lim = {str(i): (15 if a.teste else math.ceil(1.8 * i)) for i in insts}
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w") as t:
        for f in (bin_path, B / "bks.json", ROOT / "harness/verify.py", *(a.data / "xtw" / f"XTW-n{i}.vrp" for i in insts)):
            t.add(f, f.name)
    pac = base64.b85encode(lzma.compress(buf.getvalue(), preset=9 | lzma.PRESET_EXTREME)).decode()
    w = (AQUI / "worker_oficial.py.tmpl").read_text()
    for k, v in {
        "@PARTE@": parte,
        "@INSTANCIAS@": str(insts),
        "@SEMENTE@": str(a.semente),
        "@COMMIT@": commit,
        "@LIMITES@": json.dumps(lim),
    }.items():
        w = w.replace(k, v)
    d = B / parte
    d.mkdir(exist_ok=True)
    (d / "main.py").write_text(f"PACOTE = {pac!r}\n" + w)
    (d / "kernel-metadata.json").write_text(json.dumps(dict(
        id=f"guzzbr/vrptw-oficial-{parte}",
        title=f"vrptw-oficial-{parte}",
        code_file="main.py",
        language="python",
        kernel_type="script",
        is_private="true",
        enable_gpu="true",
        enable_internet="false",
        dataset_sources=[],
        competition_sources=[],
        kernel_sources=[],
        model_sources=[],
        machine_shape="NvidiaTeslaT4",
    ), indent=1))
    print(f"{parte} ({insts}, sum={sum(lim.values())}s): {(d / 'main.py').stat().st_size} bytes", flush=True)
    if a.enviar:
        r = subprocess.run(["kaggle", "kernels", "push", "-p", str(d), "--accelerator", "NvidiaTeslaT4"],
                           capture_output=True, text=True, timeout=180)
        print(r.stdout[-600:], r.stderr[-600:], flush=True)
        if r.returncode:
            sys.exit(1)

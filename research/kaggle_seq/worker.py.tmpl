# Roda no Kaggle: fase de frota "sequência" (antiga inteira, depois a penalizada) e o motor antigo como controle,
# lado a lado na mesma máquina. Tudo em /kaggle/working, gravado a cada execução. Gerado por push.py.
import base64, io, json, lzma, os, re, subprocess, sys, tarfile, time
from pathlib import Path

PARTE, INSTANCIAS, SEMENTES = "@PARTE@", @INSTANCIAS@, [71, 72, 73]
W = Path("/kaggle/working"); T = Path("/tmp/pacote"); T.mkdir(exist_ok=True)
tarfile.open(fileobj=io.BytesIO(lzma.decompress(base64.b85decode(PACOTE)))).extractall(T)
ANTIGO_LOCAL = json.loads((T / "antigo_local.json").read_text())
for b in ("sequencia", "antigo"):
    (T / b).chmod(0o755)

def sh(c):
    return subprocess.run(c, shell=True, capture_output=True, text=True, timeout=60).stdout

(W / "ambiente.txt").write_text("commit @COMMIT@\n" + sh("lscpu; nvidia-smi -L; free -g; sha256sum /tmp/pacote/*"))
# um núcleo físico por processo
fis = {}
for c in sorted(os.sched_getaffinity(0)):
    try:
        k = Path(f"/sys/devices/system/cpu/cpu{c}/topology/thread_siblings_list").read_text().strip()
    except OSError:
        k = str(c)
    fis.setdefault(k, c)
nucleos = list(fis.values())[:2] if len(fis) > 1 else sorted(os.sched_getaffinity(0))[:2]
print("nucleos usados:", nucleos, "fisicos:", len(fis), flush=True)
R = []

def resumo():
    L = ["# Parte @PARTE@, commit @COMMIT@", "",
         "| Instância | Semente | Antigo local | Antigo Kaggle | Sequência Kaggle |", "|---|---|---|---|---|"]
    f = lambda r: "-" if not r else f"{r['rotas']} / {r['distancia']}" if r["viavel"] else "INVIÁVEL"
    for i in INSTANCIAS:
        for s in SEMENTES:
            g = {r["motor"]: r for r in R if (r["instancia"], r["semente"]) == (i, s)}
            a = ANTIGO_LOCAL[f"{i}.{s}"]
            L.append(f"| n{i} | {s} | {a[0]} / {a[1]} | {f(g.get('antigo'))} | {f(g.get('sequencia'))} |")
    (W / "resumo.md").write_text("\n".join(L) + "\n")

for s in SEMENTES:
    for i in INSTANCIAS:
        lim = @LIMITES@[str(i)]
        P = []
        for k, b in enumerate(("sequencia", "antigo") if s % 2 else ("antigo", "sequencia")):
            nome = f"n{i}.{b}.{s}"
            o, e = open(W / f"{nome}.sol", "w"), open(W / f"{nome}.log", "w")
            P.append((b, nome, time.monotonic(), subprocess.Popen(
                ["taskset", "-c", str(nucleos[k % len(nucleos)]), str(T / b), str(T / f"XTW-n{i}.vrp"), str(lim), str(s)],
                stdout=o, stderr=e), o, e))
        for b, nome, t0, p, o, e in P:
            try:
                p.wait(max(1, lim + 90 - (time.monotonic() - t0)))
            except subprocess.TimeoutExpired:
                p.kill(); p.wait()
            seg = time.monotonic() - t0
            o.close(); e.close()
            v = subprocess.run([sys.executable, str(T / "verify.py"), str(T / f"XTW-n{i}.vrp"), str(W / f"{nome}.sol")],
                               capture_output=True, text=True, timeout=120)
            saida = (v.stdout + v.stderr).strip()
            (W / f"{nome}.verificacao.txt").write_text(saida + "\n")
            m = re.search(r"viavel=(\w+) rotas=(\d+) distancia=(\d+)", saida)
            log = (W / f"{nome}.log").read_text()
            r = dict(instancia=i, motor=b, semente=s, viavel=bool(m and m[1] == "True"), rotas=int(m[2]) if m else None,
                     distancia=int(m[3]) if m else None, codigo=p.returncode, segundos=round(seg, 1),
                     fases=[x for x in log.splitlines() if re.match(r"frota|dist|fim|corte|sem corte", x)])
            R.append(r)
            with open(W / "resultados.jsonl", "a") as g:
                g.write(json.dumps(r, ensure_ascii=False) + "\n")
            print(nome, saida, f"{seg:.0f}s", flush=True)
        resumo()
print((W / "resumo.md").read_text())

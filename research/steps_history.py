"""Baixa da CVRPLib o histórico público de recordes das XTW abertas, fora o holdout, no formato lido por steps.py.

Refaz os 829 passos do relatório técnico (cerca de 1.000 arquivos):
  python research/steps_history.py DIR 2026/12/28
  python research/steps.py DIR research/steps_2026-12-28.json
"""
import html
import json
import re
import sys
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SITE = "https://galgos.inf.puc-rio.br/cvrplib/en"
PAGES = range(736, 836)  # ids das 100 XTW na CVRPLib


def get(path):
    req = urllib.request.Request(f"{SITE}/{path}", headers={"User-Agent": "research-client"})
    with urllib.request.urlopen(req, timeout=30) as r:
        return r.read().decode()


def history(page):
    """Nome da instância e ids das soluções, da mais nova para a mais antiga, até a data de corte."""
    text = get(f"bounds/{page}")
    ids = []
    for tr in re.findall(r"<tr[^>]*>(.*?)</tr>", text, re.S):
        sol, day = re.search(r"download/bound/(\d+)", tr), re.search(r">(\d{4}/\d\d/\d\d) [\d:]+<", tr)
        if sol and day and day[1] <= last_day:
            ids.append(sol[1])
    return re.search(r"XTW-n\d+", html.unescape(text))[0], ids


out, last_day = Path(sys.argv[1]), sys.argv[2]
out.mkdir(parents=True, exist_ok=True)
table = json.loads((ROOT / "data/xtw_bks_table.json").read_text())
sealed = set(json.loads((ROOT / "sealed/sealed.json").read_text())["instances"])
with ThreadPoolExecutor(4) as pool:
    jobs = [(name, k, i) for name, ids in pool.map(history, PAGES)
            if not table[name]["optimal"] and name not in sealed for k, i in enumerate(ids)]
    for (name, k, _), sol in zip(jobs, pool.map(lambda j: get(f"download/bound/{j[2]}"), jobs)):
        (out / f"{name}_{k}.sol").write_text(sol)
print(len(jobs), "soluções em", out)

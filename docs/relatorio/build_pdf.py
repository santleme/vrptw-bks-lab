"""report.md -> report.pdf, via Typst. Requer: pip install typst (fontes já vêm no pacote).

  python docs/relatorio/build_pdf.py [report.md | report_pt.md]

Markdown aceito: títulos (#, ##, ###), parágrafos, listas com "- ", tabelas com "|" (1a linha é o cabeçalho),
**negrito**, `código`, <<FIGURE>> (orçamento de tempo) e <<FIGURE2>> (função do empacotamento),
<<FIGURE3>> (tamanho das melhorias) e <<FIGURE4>> (tempo por fase).
"""
import re
import sys
import tempfile
from pathlib import Path

import typst

HERE = Path(__file__).resolve().parent
SRC = HERE / (sys.argv[1] if len(sys.argv) > 1 else "report.md")
PT = SRC.stem.endswith("_pt")

# Constantes de workspace/exp/champion_seq.cpp usadas na Figura 1
PACE, P1_SHARE = 0.6, 0.52

PREAMBLE = r"""
#set page(paper: "a4", margin: (x: 17mm, y: 12mm), numbering: "1")
#set text(font: "New Computer Modern", size: 9.8pt, lang: "LANG", hyphenate: true)
#set par(justify: true, leading: 0.55em, spacing: 0.68em)
#set list(indent: 0.8em, spacing: 0.55em)
#show heading: it => block(above: 0.9em, below: 0.55em, it)
#show heading.where(level: 2): set text(size: 12.5pt)
#show heading.where(level: 3): set text(size: 11pt)
#show raw: set text(font: "DejaVu Sans Mono", size: 8.8pt)
#let ink = rgb("#1f5a96")
#let muted = luma(90)
#let grid = luma(220)
#let mid = rgb("#4a86c5")
#let pale = rgb("#a9c8ea")
#let accent = rgb("#c2410c")
#show figure: set block(above: 0.9em, below: 0.9em)
#show figure.caption: it => block(width: 92%, text(size: 9pt, hyphenate: false, par(justify: false, [#strong[#it.supplement #context it.counter.display(it.numbering).] #it.body])))
"""


def inline(s):
    """Escapa a marcação do Typst, preservando `código` e **negrito**."""
    out = []
    for i, part in enumerate(re.split(r"(`[^`]*`)", s)):
        if i % 2:
            out.append(part)
            continue
        part = re.sub(r"([\\#$*_@<>\[\]~/])", r"\\\1", part)
        out.append(re.sub(r"\\\*\\\*(.+?)\\\*\\\*", r"#strong[\1]", part))
    return "".join(out)


def table(lines, title=""):
    rows = [[c.strip() for c in line.strip("|").split("|")] for line in lines]
    n = len(rows[0])
    cols = "(1fr, auto)" if n == 2 else "(1fr, auto, auto, auto, auto)"
    head = ", ".join(f"[*{inline(c)}*]" for c in rows[0])
    body = ",\n  ".join(", ".join(f"[{inline(c)}]" for c in row) for row in rows[1:])
    return (f"#align(center, block(width: 100%, breakable: false, [#align(left)[{title}]\n#text(size: 9pt, table(columns: {cols}, stroke: none, align: left,\n"
            f"  inset: (x: 6pt, y: 2.6pt),\n  table.hline(stroke: 0.8pt), table.header({head}),\n"
            f"  table.hline(stroke: 0.5pt),\n  {body},\n  table.hline(stroke: 0.8pt)))]))\n")


def legend(x, y, items):
    out = []
    for dx, fill, label in items:
        out.append(f'#place(dx: {x + dx}mm, dy: {y}mm, rect(width: 2.8mm, height: 2.8mm, radius: 0.6mm, fill: {fill}))')
        out.append(f"#place(dx: {x + dx + 4.2}mm, dy: {y + 0.2}mm, text(size: 8pt)[{label}])")
    return out


def centered(x, y, width, body, size=8, extra=""):
    """Texto centrado em uma caixa que começa em (x, y), em mm."""
    return (f"#place(dx: {x:.2f}mm, dy: {y:.2f}mm, block(width: {width:.2f}mm, align(center, "
            f"par(justify: false, text(size: {size}pt, hyphenate: false{extra})[{body}]))))")


def figure_budget():
    p1 = PACE * P1_SHARE
    segs = [(0, p1, "Fase 1: frota" if PT else "Phase 1: fleet",
             "conjunto de ejeção, cadeias, tabu, empacotamento" if PT else "ejection pool, chains, tabu, packing", "ink", "white"),
            (p1, PACE, "Fase 2: distância" if PT else "Phase 2: distance",
             "recozimento longo com #box[ruin-and-recreate]" if PT else "long annealing with #box[ruin and recreate]", "mid", "white"),
            (PACE, 1.0, "Fase 3: reaquecimentos" if PT else "Phase 3: reheats",
             "recozimentos curtos a partir da melhor solução" if PT else "short annealing runs from the best solution", "pale", "black")]
    w = 160  # mm
    out = [f"#block(width: {w}mm, height: 27mm)["]
    for a, b, name, ops, fill, color in segs:
        x, dx = a * w, (b - a) * w
        out.append(f"#place(dx: {x:.2f}mm, rect(width: {dx - 0.6:.2f}mm, height: 9mm, fill: {fill}, radius: 1.2mm, "
                   f'align(center + horizon, text(size: 9pt, fill: {color}, weight: "bold")[{name}])))')
        out.append(centered(x + 2, 11, dx - 4, ops, 8, ", fill: muted"))
    out.append(f"#place(line(start: (0mm, 20mm), end: ({w}mm, 20mm), stroke: 0.5pt + muted))")
    for t in (0, p1, PACE, 1.0):
        label = f"{t:.2f}".replace(".", "," if PT else ".")
        out.append(f"#place(line(start: ({t * w:.2f}mm, 20mm), end: ({t * w:.2f}mm, 21.4mm), stroke: 0.5pt + muted))")
        x = min(max(t * w - 6, 0), w - 12)
        side = "left" if t == 0 else "right" if t == 1.0 else "center"
        out.append(f"#place(dx: {x:.2f}mm, dy: 22.5mm, block(width: 12mm, align({side}, text(size: 8pt)[{label}])))")
    out.append("]")
    cap = ("Orçamento de tempo planejado, como fração do limite no relógio virtual. A fase 1 pode terminar antes."
           if PT else "Planned time budget, as a share of the limit on the virtual clock. Phase 1 may end earlier.")
    return figure("\n".join(out), cap)


def figure_packing():
    """g(s) = sqrt(c)*(s div c) + sqrt(s mod c), como em capPack(), em unidades de c."""
    left, top, w, h, smax = 26, 6, 118, 34, 3.0
    g = lambda u: int(u) + (u - int(u)) ** 0.5
    xy = lambda u, v: (left + u / smax * w, top + h - v / smax * h)
    pt = lambda u, v: "({:.2f}mm, {:.2f}mm)".format(*xy(u, v))
    out = [f"#block(width: 160mm, height: {top + h + 11}mm)["]
    for k in range(4):
        out.append(f"#place(line(start: {pt(0, k)}, end: {pt(smax, k)}, stroke: 0.4pt + grid))")
        out.append(f"#place(dx: {left - 5}mm, dy: {xy(0, k)[1] - 1.3:.2f}mm, text(size: 8pt)[{k}])")
        label = ["0", "_c_", "2#emph[c]", "3#emph[c]"][k]
        out.append(centered(xy(k, 0)[0] - 5, top + h + 1.8, 10, label))
    us = [k + (i / 40) ** 2 for k in range(3) for i in range(41)]  # denso onde a raiz é íngreme
    pts = [pt(u, g(u) if u < smax else smax) for u in us]
    out.append(f"#place(curve(stroke: 1.6pt + ink, curve.move({pts[0]}), " + ", ".join(f"curve.line({p})" for p in pts[1:]) + "))")
    half = "0,71" if PT else "0.71"
    one = "1,00" if PT else "1.00"
    for u, label, dx, dy in ((0.5, f"_g_(_c_/2) = {half}", -14, -7), (1.0, f"_g_(_c_) = {one}", 2.5, 1.2)):
        x, y = xy(u, g(u))
        out.append(f"#place(dx: {x - 1.1:.2f}mm, dy: {y - 1.1:.2f}mm, circle(radius: 1.1mm, fill: accent, stroke: 1pt + white))")
        out.append(f"#place(dx: {x + dx:.2f}mm, dy: {y + dy:.2f}mm, text(size: 8pt)[{label}])")
    out.append(f"#place(dx: {left - 14}mm, dy: {top - 1}mm, text(size: 8.5pt)[_g_ / √_c_])")
    out.append(centered(left, top + h + 6.5, w, "folga da rota _s_" if PT else "route slack _s_", 8, ", fill: muted"))
    out.append("]")
    cap = ("Contribuição g de uma rota com folga s: raiz quadrada até o teto c, repetindo o padrão a cada múltiplo. "
           "Dois vãos de c/2 somam 1,41·√c; um vão de c soma 1,00·√c, por isso juntá-los reduz o total." if PT else
           "Contribution g of a route with slack s: square root up to the cap c, the pattern repeating at each multiple. "
           "Two gaps of c/2 add up to 1.41·√c; one gap of c adds 1.00·√c, so merging them lowers the total.")
    return figure("\n".join(out), cap)


def columns(x0, width, title, labels, values, texts, xlabel):
    """Painel de colunas: uma série, um tom, valor escrito sobre cada coluna."""
    h, base, step, top = 28, 41, width / len(labels), max(values)
    out = [centered(x0, 0, width, title, 9, ', weight: "bold"')]
    for i, (label, v, t) in enumerate(zip(labels, values, texts)):
        x, bar = x0 + i * step, v / top * h
        out.append(f"#place(dx: {x + (step - 9) / 2:.2f}mm, dy: {base - bar:.2f}mm, rect(width: 9mm, height: {bar:.2f}mm, "
                   f"fill: ink, radius: (top: 1.2mm)))")
        out.append(centered(x, base - bar - 3.8, step, t))
        out.append(centered(x, base + 1.8, step, label))
    out.append(f"#place(line(start: ({x0}mm, {base}mm), end: ({x0 + width}mm, {base}mm), stroke: 0.6pt + muted))")
    out.append(centered(x0, base + 6, width, xlabel, 8, ", fill: muted"))
    return out


def figure_barrier():
    # research/steps_2026-12-28.json (1051 blocos que melhoram, frota igual); refazer com research/steps_history.py
    out = ["#block(width: 160mm, height: 50mm)["]
    out += columns(35, 90, "Mudanças que melhoram" if PT else "Improving changes",
                   ["1–2", "3–4", "5–8", "9–16", "17+"], [99, 138, 352, 300, 162], [99, 138, 352, 300, 162],
                   "rotas envolvidas" if PT else "routes involved")
    out.append("]")
    cap = ("Número de mudanças que melhoram, por rotas envolvidas (1051 no total)."
           if PT else "Number of improving changes by routes involved (1051 in total).")
    return figure("\n".join(out), cap)


def figure_time():
    # research/report_runs/*.log: tempo real no fim da fase 1 e no fim da execução (s), semente 1
    runs = [("n1048", 620, 1882), ("n1094", 13, 1964), ("n1141", 1061, 2049), ("n1188", 608, 2134), ("n1234", 707, 2216)]
    left, w, row, minutes = 16, 118, 6.2, 40
    x = lambda s: left + s / 60 / minutes * w
    axis = row * len(runs) + 5
    out = [f"#block(width: 160mm, height: {axis + 15}mm)["]
    for m in range(0, minutes + 1, 10):
        xm = x(m * 60)
        out.append(f"#place(line(start: ({xm:.2f}mm, 4mm), end: ({xm:.2f}mm, {axis}mm), stroke: 0.4pt + grid))")
        out.append(centered(xm - 8, axis + 1.5, 16, f"{m} min"))
    out.append(centered(left + w + 6, 0, 18, "Fase 1" if PT else "Phase 1", 8, ', weight: "bold"'))
    for i, (name, p1, total) in enumerate(runs):
        y = 5 + i * row
        out.append(f"#place(dx: 2mm, dy: {y + 0.9:.2f}mm, text(size: 8pt)[{name}])")
        out.append(f"#place(dx: {left}mm, dy: {y}mm, rect(width: {x(p1) - left:.2f}mm, height: 4.4mm, fill: ink))")
        out.append(f"#place(dx: {x(p1) + 0.5:.2f}mm, dy: {y}mm, rect(width: {x(total) - x(p1) - 0.5:.2f}mm, height: 4.4mm, "
                   f"fill: pale, radius: (right: 1.2mm)))")
        out.append(centered(left + w + 6, y + 0.9, 18, f"{round(p1 / total * 100)}%"))
    out += legend(left, axis + 7, ((0, "ink", "Fase 1: frota" if PT else "Phase 1: fleet"),
                                   (38, "pale", "Fase 2: distância" if PT else "Phase 2: distance")))
    out.append("]")
    cap = ("Tempo real em cada fase, por instância. Cada barra termina quando a execução para, cerca de 3 s antes do limite; a coluna à direita é a "
           "parte gasta na fase 1." if PT else
           "Real time in each phase, per instance. Each bar ends when the run stops, about 3 s before the limit; the right column is the share spent "
           "in Phase 1.")
    return figure("\n".join(out), cap)


def figure(body, caption):
    return (f'#figure(supplement: [{"Figura" if PT else "Figure"}], caption: [{inline(caption)}], kind: image)[\n'
            f'#align(left)[\n{body}\n]\n]\n')


def convert(md):
    out = [PREAMBLE.replace("LANG", "pt" if PT else "en")]
    title = ""
    for block in md.split("\n\n"):
        block = block.strip()
        if block.startswith(("**Table ", "**Tabela ")):
            title = inline(block)
            continue
        if block == "<<FIGURE>>":
            out.append(figure_budget())
        elif block == "<<FIGURE3>>":
            out.append(figure_barrier())
        elif block == "<<FIGURE4>>":
            out.append(figure_time())
        elif block == "<<FIGURE2>>":
            out.append(figure_packing())
        elif block.startswith("|"):
            out.append(table(block.splitlines(), title))
        elif block.startswith("# "):
            out.append(f"#align(center, par(justify: false, text(size: 16pt, weight: \"bold\")[{inline(block[2:])}]))")
        elif block.startswith("CVRPLib"):
            out.append(f"#align(center)[{inline(block)}]")
        elif block.startswith("### "):
            out.append("=== " + inline(block[4:]))
        elif block.startswith("## "):
            out.append("== " + inline(block[3:]))
        elif block.startswith("- "):
            out.append("\n".join("- " + inline(x[2:]) for x in block.splitlines()))
        elif re.match(r"\[\d+\] ", block):
            out.append(f"#par(justify: false, hanging-indent: 1.8em)[{inline(block)}]")
        else:
            out.append(inline(block))
    return "\n\n".join(out)


with tempfile.TemporaryDirectory() as tmp:
    typ = Path(tmp) / "report.typ"
    typ.write_text(convert(SRC.read_text()))
    typst.compile(typ, output=SRC.with_suffix(".pdf"))
print(SRC.with_suffix(".pdf"))

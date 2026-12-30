"""Resume os lotes da busca de frota penalizada (docs/AUDITORIA_FROTA.md): python research/fleet_pen/resumo.py"""
import re,os,glob,statistics as st,sys
C=os.path.join(os.path.dirname(os.path.abspath(__file__)),'results')
print("## lotes")
for f in ['kicks','dist0','guia','guia2','morno','oficial','v1001','v701','ini','semini']:
    G={}
    for l in open(f'{C}/{f}.txt'):
        p=l.split(); G.setdefault((p[0],p[1]),[]).append(l)
    for k,L in sorted(G.items()):
        no=[l for l in L if 'sem corte' in l]; cut=[l for l in L if 'corte penal' in l and l not in no]
        g=lambda r,X:[float(re.search(r,l).group(1)) for l in X if re.search(r,l)]
        w=g(r'real=([\d.]+)',no); it=g(r'it=(\d+)',no); v=g(r'virtual=([\d.]+)',no)
        print(f,*k,f'n={len(L)} cortes={len(cut)}','menor:',sorted(map(int,g(r'menor=(\d+)',no))),'final med:',st.median(g(r' tw=(\d+)',no)) if no else '-','passos med:',st.median(it) if it else '-','corte virt:',sorted(g(r'virtual=([\d.]+)',cut)),'virt/real:',round(st.median(a/b for a,b in zip(v,w)),2) if w else '-')

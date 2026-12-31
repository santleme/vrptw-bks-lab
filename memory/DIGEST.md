# Memória do laboratório

## Hipóteses
- **H1** [inconclusiva] Ejeção de trecho (Nagata & Bräysy) dentro do SISR reduz a frota
  - 30 s: -0,08 rota, +0,45% distância, p=0,84. Ver H5 para o regime longo. (ledger 4…51)
- **H2** [inconclusiva] Aceitar platôs (mesma ausência ponderada) na fase de frota ajuda
  - 30 s, validação: p=0,84. Mantido ligado (em n502 acelera a fase de frota, exploratório). (ledger 52…99)
- **H3** [confirmada] Temperatura 300->1 é melhor que 60->0.6
  - -0,84% de distância, 19x5, p=0,0066. Vira padrão. (ledger 100…147)
- **H4** [inconclusiva] Penalizar o push-forward na inserção (wtime=0.3) reduz a frota
  - wtime=0.3 sem ganho (+0,08 rota, p=0,84). Não usar. (ledger 148…195)
- **H5** [inconclusiva] Ejeção reduz a frota em instâncias grandes com mais tempo (90 s)
  - rotas -0.125, distância +0.049%, {'A': 14, 'B': 10, 'empate': 0}, p=0.5413 (ledger 208…243)

## Notas
- Exploratório, fora do juiz (semente 1, n502/n1001): semear a ruína em cliente ausente ajuda pouco; gran=100 piora; cbar=5 arruína a distância. n502 e n1001 foram usados para ajuste e ficam fora da validação.
- Sessão XLTW: novo solver workspace/large.cpp (SISR em listas encadeadas + diário; ~220k it/s independente de n). 60s n10001: 262/461k vs campeão sisr.cpp 262/520k; n3408 212 vs 214; n5406 164 vs 169. Bons: --t0 300 --gran 50 --knn 80 --split 0.75 --beta 0.1 --flmax 50 --fcbar 15. eject=0 piora frota (+7 em 6 inst). PyVRP 60s (workspace/pyvrp_ref.py, só no kernel): n1048 9/49842, n3408 217/331599.
- [fase1, 28/12] ACHADO FORTE: busca local granular (2-opt* + or-opt inter-rota nos clientes reinseridos, gate=5*T) sobre large.cpp => workspace/exp/large_ls.cpp (sha 25917b8a). 90s, seed5, 7 XLTW: vence large v2 em 7/7 (n1701 -4.8%, n5406 -3.9%, n10001 -2.6%, n3408 -1 rota). Triagem antiga sem LS: candidatos gran30, blink0, tf5, scan.05, t100. remote_submit/trace/XLTW não vêm no env do REPL: usar g=run.__globals__; g['remote_submit']. Remotas são mais lentas que locais (comparar só pareado por pair_id).

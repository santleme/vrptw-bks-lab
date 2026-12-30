# Sprint da distância: n895 travada com 21 rotas (registrado antes de rodar)

Ponto de partida: as soluções finais do motor antigo no placar local, sementes 72 (53671) e 73 (55650). Sem refazer a frota.
Código à parte (`research/dist895/sprint.cpp`), que inclui o solver sem alterá-lo. Cada execução: 60 s reais, 1 núcleo físico.

1. `penal`: recozimento da distância com 21 rotas e atraso com preço que se ajusta para manter parte do tempo viável.
2. `memetico` (estágio SREX já existente) e `srex` (filhos das duas soluções travadas).
3. `ruina`: remoção maior de clientes próximos no espaço e no tempo, só em espaço viável.
4. `sub`: 3 a 5 rotas acopladas resolvidas isoladas, com recozimento forte.
Controle: `controle`, o recozimento atual reaquecido, mesmos 60 s.

**Corte:** uma linha sobrevive se baixar pelo menos 200 unidades, na média de 2 sementes, nas duas soluções de partida.
**Confirmação da sobrevivente:** tempo oficial, n895 e as outras instâncias, contra o solver congelado, sem perder rotas.
Toda solução passa por `harness/verify.py`. O recorde publicado serve só para comparar, nunca entra na busca.

**Correção na linha 1 durante o sprint:** o primeiro controle de preço subiu até o teto e congelou a busca com ~190 de
atraso e ~1900 a menos de distância. `penal2` usa o preço que já corta rotas (3 a 8, com parcela por cliente das rotas
atrasadas). Mesmo corte.

**Linha 1c (registrada depois das rampas de preço, que não passaram, e antes de rodar):** com 22 rotas o motor chega a
51887; com 21 a solução nasce longa e sem folga. `abre`: divide uma rota, encurta com 22 em espaço viável, fecha uma com
a busca penalizada e esfria com 21. `fecha`: só o fechamento, a partir das soluções de 22 rotas do placar, como diagnóstico.
Mesmo corte, nas mesmas duas soluções de partida.

**Resultado da 1c:** abrir uma rota leva 55650 a ~52960 em 20 s, mas o fechamento penalizado não zera o atraso (0 em 7).
**Linha 3b (registrada antes de rodar):** `banco`, destruição e reconstrução que pode deixar clientes de fora, com preço.
As 21 rotas ficam sempre viáveis, então os passos continuam baratos. Mesmo corte, mesmas partidas.

**Resultado da 3b:** `banco` com preço de 6 a 20 arestas médias (L0=6, L1=20, TA=1,2, TB=0,07) passa no corte: média de
661 em 53671 (3 de 5 sementes) e 761 em 55650 (2 de 5). O controle ganhou 0. As outras faixas de preço foram piores.
**Escala (registrada antes de rodar):** 180 s, sementes 6 e 7, preço por calendário (`p6_20`) e com realimentação (`o1`).
**Generalização:** mesma configuração escolhida, 180 s, n701, n957 e n1001, contra `controle` nas mesmas partidas.

**Escala, 180 s:** realimentação 3 de 4 (média 746 e 2376), calendário 2 de 4. **Generalização, 180 s:** 0 de 6 em n701,
n957 e n1001 (controle: 13 e 53 em duas, 0 em quatro). Na n701 e na n957 o preço bateu no teto e congelou.
**Última correção (registrada antes de rodar):** teto do preço em 20 arestas médias. Se a n701 e a n957 não melhorarem,
o mecanismo fica restrito a buscas travadas, sem nova tentativa de ajuste.

**Teto de 20:** n895 3 de 4 (média 478 e 2385, 120 s); n701 e n957 seguem em 0. Fica restrito a buscas travadas.
**Integração (`DIST_BANK`, desligada):** se a fase de distância melhorar a solução da frota em menos de 0,1%, a fase 3
alterna banco (15% do limite, em tempo virtual) e reaquecimento. Nos registros já medidos só a n895 fica abaixo de 0,1%
no PC (n701 semente 71 no Kaggle também, com 0,067%, por falta de tempo para esfriar).
**Confirmação (registrada antes de rodar):** n895, 1611 s, sementes 72 e 73 com banco contra o placar, e 74, 75 e 76
inéditas com e sem banco. Vira padrão se nenhuma semente perder rotas, a distância média das 5 cair pelo menos 200 e
nenhuma semente piorar mais de 0,3%. Onde o gatilho não dispara, a busca é a mesma do solver congelado.

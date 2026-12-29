# Pré-registro: diagnóstico de fechamento na n701 (2026-12-29)
Registrado depois da calibração do motor e antes de rodar nos estados reais.
Pergunta: com 25 rotas e até 3 clientes sem lugar, refazer 4 a 8 rotas vizinhas basta para encaixar todos?

## Motor
PyVRP 0.14.1, sem código em comum com o nosso solver: busca local iterada com aceitação tardia, em que todos os clientes
ficam nas rotas e a violação de janela ou capacidade paga penalidade adaptativa. O nosso mantém rotas viáveis e
expulsa clientes. O bloco (rotas escolhidas + clientes de fora) é resolvido **do zero**, com m veículos, 1 thread,
40 s, parando na primeira solução viável. A solução completa é conferida por `harness/verify.py`.

Força medida em blocos que têm solução garantida (12 regiões da nossa solução de 25 rotas, mesma regra de escolha):

| Rotas no bloco | Clientes | Fechou em 40 s |
|---|---|---|
| 4 | ~109 | 12/12 |
| 6 | ~164 | 10/12 |
| 8 | ~219 | 8/12 |

O objetivo só de viabilidade, sem distância, foi pior (3/12 com 4 rotas em 8 s) e ficou de fora.

## Estados
n701, sementes 51 a 56, fase de frota com limite oficial. Até 4 estados por semente com 25 rotas e o menor número de
clientes de fora, priorizando tentativas diferentes. Blocos: as m rotas mais próximas dos clientes de fora.

## Leitura (unidade: semente, porque os estados de uma mesma semente são parecidos)
- **2 ou mais sementes** com algum estado que fecha: vale construir um operador de fechamento.
- **1 semente**: sinal fraco, não decide sozinho.
- **0 sementes**: refazer 4 ou 6 rotas não basta, com motor que resolve >= 75% dos blocos possíveis. Volta-se ao Ciclo.
  O bloco de 8 não conta como prova negativa (67% na calibração); se fechar, conta como sucesso.

## Limites
Os blocos da calibração podem ser mais fáceis que os reais. Vale só para a n701: na n1001 nenhuma execução ficou com
menos de 7 clientes sem lugar, e um operador de fechamento não teria onde agir.
Um sucesso do PyVRP mostra que há solução no bloco, não que o operador caiba no orçamento de 1 thread.

## INVÁLIDO: primeira execução (2026-12-29)
O salvamento dos estados gravou números internos do solver, não os do arquivo. Os blocos misturavam clientes sem relação
com as rotas reais, então o 0 de 24 abaixo **não diz nada sobre fechamento**, e a decisão tirada dele está suspensa. A
calibração (blocos com solução) usou os números certos e continua valendo. Detectado pelo `harness/verify.py` na auditoria
de inserção. Agora todo estado precisa passar no verificador. A repetição usa as mesmas sementes e a mesma regra.

### Texto original, sem valor
| Rotas no bloco | Clientes | Calibração | Estados travados |
|---|---|---|---|
| 4 | ~114 | 12/12 | 0/24 |
| 6 | ~169 | 10/12 | 0/24 |
| 8 | ~225 | 8/12 | 0/24 |

Os 24 estados (6 sementes, 4 por semente) tinham de 1 a 3 clientes de fora. Todos os 72 blocos gastaram os 40 s.
Em cada semente, os estados vieram de uma única tentativa: são 6 amostras independentes, não 24.
Não prova que os blocos são inviáveis nem que o Ciclo funciona; mostra que refazer a vizinhança, com um motor que resolve
blocos possíveis de tamanho parecido, não fecha.

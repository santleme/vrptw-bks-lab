# Busca de frota penalizada (FLEET_PEN) contra o solver atual, execução completa

Registrado antes de rodar.

**Pergunta:** ligar `FLEET_PEN` por padrão melhora o resultado final, incluindo o custo quando ela não corta a rota?

**Desenho:** XTW-n701, n895, n957 e n1001; sementes 61 e 62 (nunca usadas); limite oficial 1,8·n s; 1 thread; 8 processos
por vez, um por núcleo físico. Os dois braços saem do mesmo `champion_seq.cpp` e só diferem em `-DFLEET_PEN=1`.
Os parâmetros foram ajustados na n701 e, em parte, na n1001. Toda solução passa por `harness/verify.py`.

**Liga por padrão se as três valerem:**
1. n701 com 25 rotas nas 2 sementes do braço novo;
2. nenhum par com mais rotas que o solver atual;
3. nos pares com o mesmo número de rotas, distância média no máximo 0,3% pior.

Se só a 3 falhar, reduz-se a fatia de tempo da busca (hoje até 42% do planejado) e repete-se com sementes novas.
São só 2 sementes por instância: serve para decidir o padrão, não para afirmar uma taxa de corte.

**Situação:** interrompido a pedido do usuário após cerca de 1 min, por ser longo demais. Nenhum resultado foi produzido.
Ver `docs/AUDITORIA_FROTA.md`.

## Versão curta (registrada antes de rodar)

Pedido do usuário: motor antigo contra novo até o fim, em n701, n1001, n895 e n957 (as duas últimas fora do ajuste).
Limite de 300 s por execução em vez do oficial, sementes 61 e 62, 8 processos por vez. O braço novo já inclui a
desistência antecipada (`PF_QUIT`). Relata rotas finais, distância final e tempo que sobrou para a distância.
Mesmos critérios 2 e 3 acima. O critério 1 não se aplica: com 300 s a fase de frota tem 24% do tempo oficial da n701.
Um resultado bom aqui não liga o padrão sozinho; pede confirmação no tempo oficial.

### Resultado da versão curta

`research/fleet_pen/results/geral_300s.txt`, 16 soluções aprovadas pelo verificador. Critérios 2 e 3 atendidos: nenhum
par com mais rotas, e distância média 0,02% menor nos 7 pares empatados em rotas (de -0,37% a +0,24%). Um par ganhou
uma rota (n701, semente 62). Fora do ajuste (n895, n957) não houve corte em 300 s.

## Fase de frota no tempo oficial, fora do ajuste (registrada antes de rodar)

n895 (1611 s) e n957 (1722 s), sementes 63 a 66, só a fase de frota. Pergunta: a busca corta alguma vez onde não foi
ajustada? Com 2 ou mais cortes em 4 numa delas, há generalização; com 0 em 8, o ganho em rotas fica só na n701.

### Resultado fora do ajuste

`results/fora_oficial.txt`. **0 cortes em 7 tentativas da busca nova.** Na n895 semente 63 a rota já tinha sido cortada
pela fase antiga do solver, antes da busca nova; não conta. Menor atraso: n957 com 2, 5, 6 e 17; n895 com 69, 86 e 173.
Pelo critério registrado, a generalização do corte não foi demonstrada.

### Ajustes seguintes (60 s de busca, 8 sementes por braço, nenhum corte em nenhum)

- Cobrança de pares impossíveis (`PF_IMP=5`): n1001, menor atraso mediano 203 com, 236 sem; 4 sementes melhores e 4 piores. Desligada.
- Acabamento nas rotas atrasadas (`PF_NEAR=100`): n957, 30 com, 35 sem; 4 a 4. Desligado.
- `PF_QUIT` abandonava tentativas viáveis da n957 em orçamento curto (1 de 8). Passou de 10% do tempo e 35% do atraso
  inicial para 20% e 50%: nenhum abandono em 16 na n957; na n701, 4 de 4 cortes, com 45 a 57 s virtuais gastos depois
  do corte, em vez de 226 a 286. As versões anteriores no tempo oficial não foram afetadas.

## Placar final antigo contra novo (registrado antes de rodar)

Decisão do usuário: frota congelada em 31/12/2026 às 20h com o vencedor medido; até lá, nenhum ajuste fino.
Código do commit `4370751`, tempo oficial, execução completa, sementes 71, 72 e 73 (nunca usadas), n701, n957, n895 e
n1001: 24 execuções, 6 por vez, uma por núcleo físico, braços intercalados. Toda solução passa pelo verificador.

Comparação lexicográfica por instância: soma das rotas nas 3 sementes e, no empate, distância média.
**O novo vence** se a soma de rotas não for maior em nenhuma instância, for menor em pelo menos uma, e a distância média
nas instâncias empatadas em rotas não for mais de 0,3% pior na média delas. Diferença de distância com 3 sementes é
descritiva; não se declara ganho ou perda de distância em uma instância isolada.
A distância de soluções com número diferente de rotas não se compara.

## Aposta estrutural: recombinação de soluções com K-1 rotas (`PF_SREX`)

Quatro soluções independentes com K-1 rotas (40% do tempo da fase), depois filhos: o grupo de rotas em volta de uma rota
atrasada de A dá lugar às rotas de B que compartilham seus clientes, com 1.500 passos de reparo por filho.

Primeira rodada, tempo oficial: n957, sementes 63-66: **1 corte em 4** (semente 66, 74 rotas); busca atual 0 em 4 nas
mesmas sementes. n1001, sementes 131-134: 0 em 4, menor atraso 181 a 249 (busca atual: 171 a 247). Não ajuda a n1001.

**Segunda rodada, registrada antes de rodar (só n957, sem mexer em parâmetro):** recombinação nas sementes 67-74 e
controle nas 63-70, idêntico mas com B = A (só recomeços e reparo). A recombinação entra como candidata se somar 3 ou
mais cortes em 12. Se o controle cortar tanto quanto ela nas sementes comuns (63-70), o mérito é dos recomeços.

### Resultado da recombinação (segunda rodada)

Dados em `results/recombinacao_957.txt`. Recombinação na n957: **1 corte em 12** (mínimo exigido: 3). Controle sem troca
de rotas: 0 em 8. Reprovada; fica desligada.

### Resultado do placar final

`results/placar_oficial.txt`: 24 execuções, todas aprovadas pelo verificador.

| Instância | Antigo: rotas (71, 72, 73) | Novo: rotas | Recorde |
|---|---|---|---|
| n701 | 26, 26, 26 | 26, 25, 25 | 25 |
| n895 | 22, 21, 21 | 22, 22, 22 | 21 |
| n957 | 74, 74, 74 | 75, 75, 74 | 74 |
| n1001 | 36, 36, 36 | 36, 36, 36 | 35 |
| **Soma** | **472** | **474** | |

**O novo não vence**: tem mais rotas na n895 (66 contra 64) e na n957 (224 contra 222). `FLEET_PEN` continua desligado.
Na n1001, única empatada em rotas, a distância média do novo é 0,18% maior.

Explicação provável, não testada: o braço novo reduz a paciência da fase antiga de 25% para 2% do tempo planejado, e é
essa fase que corta a n895 e a n957.

## Sequência antigo -> novo (`FLEET_PEN=1`, `FLEET_SEQ=1`), registrada antes de rodar

A fase de frota antiga roda inteira, como hoje. A busca penalizada só entra se ela terminar antes de 42% do tempo
planejado e ainda houver rota acima do limite de capacidade. Nenhum peso mudou.

Execução no Kaggle (T4 x2, só a CPU é usada), `research/kaggle_seq/`: n701, n895, n957 e n1001, sementes 71, 72 e 73,
tempo oficial. O executável é o mesmo compilado aqui, estático. Dois processos por máquina, um por núcleo físico.

**Critério:** passa se a soma das rotas não for maior que a do antigo em nenhuma instância, for menor em pelo menos uma,
e a distância média nas instâncias empatadas em rotas não for mais de 0,3% pior, na média delas.

**Contra quem:** as rotas se comparam com o placar já medido (`placar_oficial.txt`). A CPU do Kaggle é mais lenta e a
distância depende do tempo real, então o antigo também roda lá, ao lado, e a distância se compara com ele. O relatório
traz também a distância contra o placar local. Se o antigo do Kaggle não repetir as rotas do placar local, a comparação
de rotas usa o par do Kaggle e isso fica dito.

Passando ou não, a frota congela com este resultado (decisão do usuário).

### Resultado (30/12/2026): passou, frota congelada

24 execuções no Kaggle, todas reverificadas aqui (`research/kaggle_seq/criterio.py`, `results/kaggle_seq_criterio.txt`).
Soma das rotas em 3 sementes e distância média:

| Instância | Rotas: antigo local / antigo Kaggle / sequência | Distância da sequência contra o antigo do Kaggle | Contra o placar local |
|---|---|---|---|
| n701 | 78 / 78 / **75** | +1,24% (com uma rota a menos) | +1,50% |
| n895 | 64 / 64 / 64 | +0,18% | +0,25% |
| n957 | 222 / 222 / 222 | -0,11% | +0,04% |
| n1001 | 108 / 108 / 108 | +0,08% | +0,33% |
| Média das empatadas | | **+0,05%** (limite 0,3%) | +0,21% |

O antigo repetiu no Kaggle as rotas do placar local nas 12 execuções. `FLEET_PEN=1` e `FLEET_SEQ=1` viram o padrão.
O ganho de rotas vem de uma única instância: nas outras três a busca nova não cortou em nenhuma das 9 execuções.
As sementes 72 e 73 da n701 já tinham sido cortadas pela busca nova antes; a 71 é corte inédito.

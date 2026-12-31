# Uma busca de uma thread em três fases para o CVRPLib VRPTW BKS Challenge

CVRPLib VRPTW BKS Challenge — Documento de Relatório Técnico. **Rascunho (tradução para validação).**

## 1 Informações da equipe

**Nome da equipe:** Spyglass

**Membros:** Gustavo Moreira¹, Lucas Santleme¹

**Afiliações:** ¹Pesquisador independente

## Resumo

Apresentamos o `champion_seq`, um solver C++17 de uma thread para o VRPTW, projetado para os 1.000 a 10.000 clientes do desafio e testado aqui até 1.280 clientes. Ele segue um projeto em três fases: (i) redução de frota com conjunto de ejeção, cadeias de ejeção e reparo por penalidades, mais um passo de empacotamento de capacidade perto do limite; (ii) minimização da distância com ruin-and-recreate por remoção de sequências e busca local sob recozimento simulado; e (iii) reaquecimentos a partir da melhor solução até o limite de tempo. Um relógio virtual de trabalho contado torna a trajetória da busca reprodutível para um dado executável, limite de tempo e semente.

## 2 Contexto

### 2.1 O desafio

O CVRPLib VRPTW Best Known Solution Challenge dura 30 dias a partir de 24 de fevereiro de 2027. As instâncias XLTW têm de 1.000 a 10.000 clientes; mantêm as localizações e demandas das instâncias XL do CVRP, acrescentam janelas de tempo e tempos de serviço, usam nova capacidade e ficam em sigilo até o início. Uma solução viável é julgada primeiro pelo número de rotas e depois pela distância total, com distâncias arredondadas para o inteiro mais próximo e tempo de viagem igual à distância. A equipe pontua os dias em que detém a melhor solução conhecida, com 5 dias de bônus para a final. Uma avaliação prévia, separada, roda uma seleção de algoritmos enviados e públicos em uma única thread, com 1,8 s por cliente e 20 execuções por instância.

### 2.2 Por que é difícil melhorar um recorde

Antes do desafio, estudamos instâncias abertas do conjunto XTW a partir das soluções públicas.

- Em 66 instâncias abertas, nenhuma solução pública melhora com um único movimento de realocação (trechos de 1 a 3), troca entre duas rotas (trechos de 1 a 2), 2-opt* ou 2-opt.
- Em 829 passos entre recordes públicos sucessivos com a mesma frota (61 instâncias, histórico até 28 de dezembro de 2026), uma mudança que melhora envolve mediana de 8 rotas e cerca de 170 clientes; só 9% cabem em duas rotas.

Isso sugere que melhorar um recorde costuma exigir mudanças acopladas em várias rotas; não é uma prova. A Figura 1 mostra a distribuição dos tamanhos das mudanças.

<<FIGURE3>>

## 3 Metodologia

### 3.1 Técnicas de base

Partimos de técnicas publicadas:

- **Ruin-and-recreate por remoção de sequências** [1]: sequências de clientes consecutivos são removidas de rotas vizinhas e reinseridas de forma gulosa, pulando posições ao acaso ("blinks").
- **Conjunto de ejeção** [2]: uma rota é removida e seus clientes são reinseridos um a um, ejetando outros quando preciso.
- **Reparo por penalidades** [3, 5]: violações de capacidade e de janela são permitidas temporariamente e depois eliminadas.
- **Vizinhanças granulares** [4]: a busca local só considera movimentos que envolvem uma lista curta de vizinhos por cliente, ordenados por distância mais espera e atraso.

Não reivindicamos uma nova meta-heurística.

### 3.2 Estrutura principal

**Motivação.** O número de rotas tem prioridade sobre a distância, então a frota é reduzida primeiro e a distância é otimizada com a frota obtida. A Figura 2 mostra as três fases e o orçamento de tempo planejado.

<<FIGURE>>

- **Construção.** Inserção gulosa, seguida de uma descida em vizinhança variável granular.
- **Fase 1, redução de frota.** Rotas são removidas uma a uma. A fase termina no limite inferior de capacidade, na sua parcela de tempo ou após um longo período sem eliminar rota.
- **Fase 2, distância.** Um recozimento simulado longo, executado em fatias curtas. Na parte fria, cada fatia termina com uma descida e mantém sua melhor solução.
- **Fase 3, reaquecimentos.** Recozimentos mais curtos a partir da melhor solução, até o limite de tempo.

Cada fase parte da melhor solução encontrada até então. Uma parcela de 0,6 do limite de tempo (no relógio virtual) é planejada para as fases 1 e 2, e 0,52 dessa parcela para a fase 1.

### 3.3 Redução de frota

Uma rota é escolhida e desfeita, levando em conta a facilidade de encaixar seus clientes em outras, a sobreposição com outras rotas, a folga de tempo da rota (a capacidade livre quando a capacidade é apertada) e as falhas anteriores. Os clientes entram em um conjunto de ejeção que a busca tenta esvaziar. Cada cliente tem um contador dos passos da busca em que ficou de fora; os contadores são divididos por dois após cada rajada de distância.

- **Ruin-and-recreate**, com semente em um cliente do conjunto em cerca de metade das iterações, incluindo a destruição de várias rotas sobrepostas no espaço e no tempo.
- **Inserção com ejeção:** um cliente ausente é inserido e um trecho curto de outros, cujos contadores somam menos que o dele, é ejetado. Quando a capacidade é apertada e há no máximo oito clientes ausentes, alguns passos podem ejetar em vez disso, da mesma rota, um cliente distante do ponto de inserção ou dois não consecutivos, sob a mesma regra dos contadores. Cada ejetado é reinserido na hora se houver posição viável entre os seus vizinhos; o restante vai para o conjunto.
- **Cadeias de ejeção** de profundidade até três e movimentos de encaixe forçado em um e dois passos.
- **Trocas que liberam capacidade** quando ela está apertada.
- **Busca tabu com penalidades** adaptativas para violações de capacidade e de janela de tempo (time-warp). Ela encaixa clientes ausentes permitindo violações temporárias e depois as elimina, e é usada quando a remoção de uma rota deixa poucos clientes e quando a capacidade é apertada.
- **Rajadas de distância** quando a busca trava com um conjunto grande.

A aceitação favorece menos clientes ausentes, ponderados pelos contadores. Quando a capacidade é folgada e já se passaram mais de n passos (n = número de clientes) desde que a rota atual foi desfeita, a distância também entra na regra de aceitação.

### 3.4 Empacotamento de capacidade

**Motivação.** Perto do limite de capacidade, a capacidade livre fica espalhada em pedaços pequenos por muitas rotas, e nenhum cliente ausente cabe, embora a folga total seja suficiente.

Um recozimento separado troca trechos de até dois clientes entre rotas viáveis e minimiza uma função das folgas das rotas que é uma raiz quadrada até um teto c (o dobro da maior demanda ausente, mas no mínimo 4 e no máximo 1,5 vez a demanda média) e se repete a cada múltiplo de c, de modo que dois vãos de tamanho c valem o mesmo que um de 2c; soma a isso termos para a demanda ausente e a distância. Também coloca clientes ausentes nos vãos, ou os troca por clientes das rotas, de preferência mais leves. Esse termo favorece juntar vãos pequenos em vãos de tamanho até c (Figura 3).

<<FIGURE2>>

### 3.5 Otimização de distância

Cada iteração aplica ruin-and-recreate [1]. A ordem de inserção é sorteada entre vários critérios (aleatória, demanda, mais longe ou mais perto do depósito, início, fim e largura da janela). Um candidato é aceito por um limiar de recozimento simulado, com resfriamento geométrico.

Candidatos promissores recebem busca local restrita a clientes próximos: realocação, troca, CROSS exchange, 2-opt* e 2-opt dentro da rota (a descida completa acrescenta a realocação dentro da rota). A parte fria do cronograma aplica também uma descida com cadeias de ejeção que melhoram a distância. Iterações são abandonadas cedo quando o custo parcial já passa do limiar de aceitação mais uma margem deixada para a busca local, ou quando mais de um cliente não consegue ser inserido.

### 3.6 Reprodutibilidade sob limite de tempo

Toda decisão da busca baseada em tempo lê um relógio virtual que avança com o trabalho contado (um custo nominal por operação contada, ajustado em uma máquina de referência), nunca com o tempo real. O relógio real só pode parar a execução. Assim, para instância, limite de tempo e semente fixos, um mesmo executável com a mesma biblioteca matemática segue a mesma trajetória de busca até o relógio real pará-lo; uma máquina mais lenta para antes nessa trajetória. A última solução impressa depende desse instante, então pode diferir entre execuções. Outro compilador, biblioteca matemática ou opções de ponto flutuante podem produzir outra trajetória. Se o relógio virtual avançar a menos de cerca de 0,6 do tempo real, a fase 2 é interrompida antes de o resfriamento terminar.

### 3.7 Principais parâmetros

A Tabela 1 lista os valores usados.

**Tabela 1:** Principais parâmetros.

| Parâmetro | Valor |
| Tamanho da lista de vizinhos, incluindo o próprio cliente | 80 |
| Tamanho das listas de predecessores / sucessores | 36 / 36 |
| Vizinhos varridos pela busca local interna | 8 (4 para troca e CROSS) |
| Probabilidade de blink (fase 1 / fase 2) | 0,005 / 0,01 |
| Destruição: média de clientes, sequência máxima (fase 1) | 14, 28 |
| Destruição: média de clientes, sequência máxima (fase 2) | 10, 10 (18, 7 em 10% das iterações) |
| Profundidade máxima das cadeias de ejeção | 3 |
| Temperatura inicial da fase 2 | 1,75 × comprimento médio de arco, entre 55 e 95 |
| Temperatura final da fase 2 | 4 |
| Temperatura inicial do reaquecimento | 0,25 × temperatura inicial |
| Duração virtual planejada de cada reaquecimento | 0,1 × limite de tempo |

### 3.8 Implementação e interface de execução

O solver é um único arquivo C++17 que usa registros compactos por nó e vetores por rota, um diário que torna confirmar e desfazer proporcionais ao número de elementos modificados, distâncias inteiras exatas e instruções AVX2 (a compilação usa `x86-64-v3`).

- Compilação: `./build.sh`. Linux x86-64 com g++ e CPU com suporte a x86-64-v3 (AVX2, FMA, BMI2).
- Execução: `./solver instancia.vrp segundos semente`.
- As soluções vão para a saída padrão no formato CVRPLib ao fim da fase 1 e da fase 2, se alcançadas, e quando a execução para. Os logs vão para a saída de erro.
- O solver para antes do limite e imprime a melhor solução ao receber `SIGTERM`.

Testes automatizados em um subproblema de 251 clientes extraído da XTW-n957, com limites curtos, verificam que as soluções impressas antes da final são idênticas à metade da velocidade, que só uma thread é usada, que o limite de tempo é respeitado e que as soluções impressas são viáveis.

## 4 Experimentos computacionais

O solver roda em uma única thread de uma CPU x86-64 de uso geral. Não usa GPU.

**Configuração.** Cinco instâncias XLTW-Test, uma execução cada (semente 1), com limite de 1,8 s por cliente (31 a 37 minutos). As execuções usaram um Intel Core i5-10400F, um processo por núcleo físico. Todas as soluções impressas foram conferidas por um verificador independente. A Tabela 2 mostra a construção, o fim da fase 1 e a solução final; LI é o limite inferior de rotas pela capacidade. Também executamos a XLTW-Test-n1281 uma vez, com a mesma configuração (154 rotas, distância 137283; limite inferior de capacidade 90). Tínhamos reservado essa instância como holdout interno, por isso ela não entra na Tabela 2 nem na Figura 4.

**Tabela 2:** Resultados preliminares (rotas / distância).

| Instância | LI | Construção | Após a fase 1 | Final |
| XLTW-Test-n1048 | 1 | 28 / 68807 | 7 / 58567 | 7 / 57910 |
| XLTW-Test-n1094 | 92 | 110 / 90654 | 92 / 96709 | 92 / 77782 |
| XLTW-Test-n1141 | 33 | 77 / 76914 | 44 / 57084 | 44 / 56259 |
| XLTW-Test-n1188 | 32 | 64 / 93209 | 33 / 83114 | 33 / 78808 |
| XLTW-Test-n1234 | 1 | 66 / 122894 | 34 / 83421 | 34 / 82180 |

<<FIGURE4>>

**Observações.** A frota atinge o limite de capacidade na n1094 e fica uma rota acima na n1188. Nas demais, o limite de capacidade está longe da frota encontrada, então não mede o quanto falta. A Figura 4 mostra que a parcela do tempo gasta na fase 1 varia muito entre instâncias. Depois da fase 1, a distância cai entre 1,1% e 19,6%. Neste processador o relógio virtual avançou a 0,40 a 0,47 do tempo real, abaixo do limiar de 0,6 da seção 3.6: a fase 2 foi interrompida antes de o resfriamento terminar e a fase 3 não começou. Na n1048 e na n1141 a execução parou antes de começar a parte fria da fase 2 (seção 3.5). Os números, portanto, não mostram o resultado do cronograma completo planejado. O passo de empacotamento de capacidade (seção 3.4) não foi acionado em nenhuma das cinco execuções (verificado repetindo-as com uma linha de log nele; as repetições deram as mesmas frotas e soluções de fase 1, e distâncias finais iguais ou até 0,5% maiores, com menos iterações até o relógio real pará-las), então estes resultados não medem o seu efeito. Com cinco instâncias e uma semente, não são uma avaliação estatística.

## 5 Componentes de terceiros e agradecimentos

- **Bibliotecas:** apenas a biblioteca padrão do C++ e intrínsecos x86.
- **Ideias algorítmicas:** as técnicas publicadas em que o solver se baseia estão descritas em [1]–[5].
- **PyVRP** (https://github.com/PyVRP/PyVRP): usado só como referência externa na análise; não faz parte do solver.
- **Instâncias:** CVRPLib.
- **Agentes de código com IA:** o solver foi desenvolvido com agentes de código baseados em modelos de linguagem (Claude, da Anthropic, e Antigravity, do Google) sob direção humana. Nenhum modelo de linguagem roda dentro do solver. A equipe é responsável pelo código e pelos resultados.

O passo de empacotamento de capacidade, o relógio virtual e o agendamento das fases foram implementados neste projeto. Não afirmamos que sejam novos: limites determinísticos por trabalho contado, como as work units do Gurobi, são comuns em solvers de otimização.

## Referências

[1] J. Christiaens and G. Vanden Berghe. Slack induction by string removals for vehicle routing problems. Transportation Science, 54(2):417–433, 2020.

[2] Y. Nagata and O. Bräysy. A powerful route minimization heuristic for the vehicle routing problem with time windows. Operations Research Letters, 37(5):333–338, 2009.

[3] Y. Nagata, O. Bräysy, and W. Dullaert. A penalty-based edge assembly memetic algorithm for the vehicle routing problem with time windows. Computers & Operations Research, 37(4):724–737, 2010.

[4] P. Toth and D. Vigo. The granular tabu search and its application to the vehicle-routing problem. INFORMS Journal on Computing, 15(4):333–346, 2003.

[5] T. Vidal, T. G. Crainic, M. Gendreau, and C. Prins. A hybrid genetic algorithm with adaptive diversity management for a large class of vehicle routing problems with time-windows. Computers & Operations Research, 40(1):475–489, 2013.

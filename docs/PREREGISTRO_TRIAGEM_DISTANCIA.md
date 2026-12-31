# Triagem pareada das mudanças de distância no solver sequencial

Controle: `c4b9c32` (`main`). Candidato: `45f13b5` (banco adaptativo,
temperatura escalada, estágio memético com SREX e mudanças de escalonamento).
Compilar cada revisão com o mesmo g++, `-O3 -march=x86-64-v3 -std=c++17`,
sem alterar os valores padrão nem fornecer soluções iniciais.

Medir XTW-n701, n837, n895, n957 e n1001, sementes 74, 75 e 76, por 60 s reais
por execução. Rodar controle e candidato do mesmo par no mesmo núcleo físico,
em sequência e com ordem alternada entre pares. Usar no máximo um solver por
núcleo físico. Medir com relógio monotônico e validar a última solução completa
com `harness/verify.py`. Guardar as soluções, logs e o placar por par.

A triagem só passa com as 30 execuções válidas, nenhuma perda de frota por par e
pelo menos um dos seguintes resultados:

- Menos rotas em pelo menos um par e aumento médio de distância de até 0,3% nos pares empatados em frota.
- Mesma frota em todos os pares e redução média de distância de pelo menos 0,1%.

Para a média, calcular a variação percentual de distância em cada par empatado
e depois a média aritmética dessas variações. Uma execução inválida ou com
erro invalida a triagem. Os 60 s servem para decidir se o candidato merece
ablação e confirmação sob o tempo oficial de 1,8 s por cliente.

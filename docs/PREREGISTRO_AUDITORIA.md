# Auditoria de inserção na n701 (2026-12-29)
Definições registradas antes de rodar. Descritiva: 6 sementes independentes (51 a 56), estados de uma tentativa cada.
Usa os estados preservados do diagnóstico de fechamento (25 rotas, 1 a 3 clientes de fora), até 600 por semente,
com prioridade para os de menos clientes de fora.

Para cada cliente de fora, testa todas as posições das 25 rotas, com janelas e capacidade exatas, e todas as combinações
conjuntas. Controle: 60 estados feitos tirando 1 a 3 clientes de uma solução completa; todos têm de caber de volta.

1. **Todos cabem juntos** -> a seleção por proximidade é suspeita forte; priorizar compatibilidade temporal.
2. **Cada um cabe, juntos não** -> o problema é a atribuição conjunta.
3. **Nenhum cabe** -> é preciso mudar sequências ou encadear trocas. Não prova inviabilidade global.

Medidas extras: atraso mínimo para encaixar cada cliente e o posto, por proximidade, da rota onde ele ocorre; menor
cadeia de trocas 1-por-1 (cada um ocupa o lugar do seguinte, em qualquer posição da rota) que encaixa um cliente. A
busca relaxada ignora rotas repetidas: se não achar cadeia, não existe cadeia de rotas distintas com esses movimentos.
Se achar, só vale quando as rotas do caminho são distintas.

## Resultado (2026-12-29): cenário 3 nas seis sementes
Uma primeira tentativa parou no verificador: os estados tinham números internos do solver. Foram convertidos para os
números do arquivo, e os 3.106 estados auditados são viáveis pelo `harness/verify.py`. Controle: 60/60.

| Semente | Estados | Algum cliente de fora cabe | Menor atraso, mediana (unidades de tempo do arquivo) | Existe cadeia 1-por-1 válida |
|---|---|---|---|---|
| 51 | 600 | 0 | 184 | 6 |
| 52 | 600 | 0 | 197 | 10 |
| 53 | 600 | 0 | 185 | 0 |
| 54 | 600 | 0 | 193 | 1 |
| 55 | 106 | 0 | 234 | 4 |
| 56 | 600 | 0 | 167 | 11 |

- Nenhum cliente de fora cabe em posição alguma de rota alguma. A capacidade nunca impede: o limite é só a janela.
- A rota menos atrasada costuma ser a 1ª ou 2ª mais próxima: a escolha por proximidade não é a suspeita principal.
- A mediana de clientes já colocados que poderiam mudar de rota sem expulsar ninguém é de 0 a 2, em 700.
- Em 2.973 dos 3.106 estados não existe cadeia 1-por-1 de rotas distintas. Em 32 há cadeia válida, que encaixa um cliente.
  Nas demais a cadeia achada repete rota, e não se sabe se existe outra.

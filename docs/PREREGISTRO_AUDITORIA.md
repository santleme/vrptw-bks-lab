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

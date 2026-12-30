# Relatório e auditoria: busca de frota penalizada (29/12/2026)

Código: `workspace/exp/champion_seq.cpp`, commit `a763efb`, `FLEET_PEN` desligado por padrão. Dados em
`research/fleet_pen/results/`; `python research/fleet_pen/resumo.py` refaz as contagens. Nada foi rodado para este
relatório além da leitura dos registros e do `harness/verify.py`.

## Conclusão

1. A busca nova resolve a frota da n701 na fase de frota: 25 rotas em 8 de 8, contra 0 de 8 do solver atual.
2. Não sabemos se ela melhora o **resultado final**: nenhuma execução completa terminou.
3. O maior gargalo encontrado é desperdício: na n701, 70% da fase de frota passa tentando 24 rotas, sem chance visível.

## Evidências

| Afirmação | Evidência | Força |
|---|---|---|
| n701 chega a 25 rotas | 8/8 contra 0/8, mesmas sementes (131-138) e limite; 16 soluções aprovadas de novo pelo verificador; Fisher p = 0,0002 | **Forte**, só para a n701, que foi a instância do ajuste |
| n1001 ficou mais perto de fechar | menor atraso 22 a 247 (8 execuções); as 8 anteriores, de 258 a 519 | **Média**: sementes diferentes, sem controle simultâneo; 0 cortes |
| Solver com a busca desligada não mudou | mesmas rotas, distância e iterações em n701 e n1001, 40 s, 1 semente cada | **Média** |
| Busca nova é reprodutível | solução idêntica com um processo em meia CPU, 200 s, 1 semente | **Média**: mesma máquina, sem execução longa |
| Preço guiado + ruin focado aumentam os cortes | 60 s: 6/16 contra 5/24 da base (p = 0,30) | **Fraca** na taxa; o atraso final caiu (mediana 6 contra 100 nas sementes 111-118) |
| Perturbação grande é melhor que as menores | 3/8 contra 0/24 em 60 s | **Média**: a temperatura foi escolhida com a grande |
| Peso zero de distância não ajuda | 2/8 contra 3/8 | **Fraca**: não separa |
| Faixa "morna" de temperatura não ajuda | 6/16 contra 6/16 | **Fraca**: não separa |
| Início de rota não ajuda a n1001 | menor atraso mediano 250 com, 217 sem | **Fraca**: 60 s, 8 sementes |
| Melhora do resultado final | nenhuma | **Ausente** |

## Correções ao que foi relatado antes

- **"14 mil passos/s" e "1,55x":** a versão nova foi medida com 3 processos na máquina e a antiga com 7. O ganho está
  superestimado. Com 8 processos, nos testes de 60 s: cerca de 11,5 mil/s sem os dois ajustes e 9,6 mil/s com eles.
- **"O atraso grande sumiu":** vale para os testes de 60 s. No tempo oficial, a semente 131 parou em 67.
- **"3 de 8 em 60 s":** a mesma configuração deu 1/8 em cada uma das duas repetições; no total, 5/24. Parte das
  sementes se repete.
- **7/8 e 8/8 na n701 usam as mesmas sementes**, com limites de 1262 s e 1260 s. Não são 16 sementes diferentes.
- **PyVRP a 530 passos/s:** uma execução de 40 s, partindo do zero, sem registro em arquivo. Um "passo" não é a mesma
  unidade nos dois. Serve de ordem de grandeza.
- **Qual ingrediente resolveu a n701 no tempo oficial:** não foi isolado. As versões anteriores deram 2/8, com quatro
  configurações misturadas.

## Gargalos, em ordem

**1. Tempo gasto depois do corte (medido).** Ao chegar a 25 rotas, o laço tenta 24 até o fim do prazo
(`while (s.used > lb && s.penalisedFleet(...))`). O limite `lb` só olha a capacidade, que não aperta a n701. Nas 8
execuções o atraso com 24 rotas nunca ficou abaixo de 1.939. Em média são 222 dos 317,5 s virtuais da fase: **70%**.
Correção: abandonar a tentativa quando o atraso não cair para perto de zero numa fração pequena do prazo.

**2. Custo na distância (não medido).** A fase pode ir até 42% do tempo planejado, 25% do limite oficial. O solver atual
costuma encerrar a frota antes (cerca de 195 s virtuais na n701 e 295 s na n1001). Quando não corta, a busca nova tira
perto de 9% do limite da fase de distância. Com 25 rotas, a distância média ao fim da frota é 61.467, 2,3% acima do recorde.

**3. Início de rota na n1001 (localizado, sem solução).** O cliente 47 só pode ser o primeiro da rota, e o 667 aceita 15
antecessores entre 999. O 667 aparece em segundo lugar, com 102 de atraso, em 3 das 4 sementes registradas. Liberar o
começo de uma rota exige realocar quem já está lá; o movimento simples testado não bastou.

**4. Velocidade (parcial).** Antes da otimização, metade do tempo ia para avaliar trocas, cerca de 3.800 por passo.
Não houve novo perfil depois; o gargalo atual dentro do passo é desconhecido.

**5. Processo.** Lotes de 8 só distinguem efeitos grandes. Houve ajuste repetido na n701 e o custo final, que decide a
adoção, ficou para o fim. O teste completo foi desenhado longo demais (cerca de 1 h) e parado a pedido do usuário.

## O que falta cobrir

- Execução completa, em instâncias fora do ajuste.
- Teste automático com `FLEET_PEN` ligado: os testes atuais só cobrem o padrão.
- Custo por passo do relógio virtual (`OP_PSTEP`, 110 µs) foi estimado, não calibrado. Virtual/real ficou perto de 1 no
  tempo oficial nesta máquina; em outra, não se sabe.

## Recomendação

1. Corrigir o gargalo 1 (poucas linhas) e conferir que a n701 continua cortando.
2. Medir o gargalo 2 no formato curto: 4 instâncias, 2 sementes, 5 min por execução, cerca de 10 min no total.
3. Sem perda relevante de distância, ligar por padrão, congelar a frota e ir para distância e calibração.
   Não gastar mais na n1001 antes disso.

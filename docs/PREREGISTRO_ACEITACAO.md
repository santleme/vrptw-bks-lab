# Pré-registro: aceitação da fase de frota (2026-12-29)
Registrado antes de rodar. Origem: `docs/PREREGISTRO_DIAG_FROTA.md` (a sobra cresce durante a busca).

## Braços (`workspace/exp/champion_seq.cpp`, macros desligadas por padrão)
- **CONTROLE**: solver atual.
- **TETO** (`-DFLEET_TETO=1`): recusa passo que aumente a sobra para além de `bestAbs + 8`, nas duas regras.
- **NORMA** (`-DFLEET_NORMA=1`): na regra por preço, divide a diferença de contagens por `max(100, média atual)`.
  A média sai de uma soma mantida em O(1); só é refeita quando as contagens são divididas por dois. Não toca na
  regra por contagem.

Todos com `-DFLEET_ONLY` (para no fim da fase de frota) e `-DFLEET_DIAG` (telemetria, sem ramos), limite oficial
1,8·n s, 1 thread por núcleo físico, paciência normal do solver. Os prazos são em tempo virtual.

## Cortes (decide)
n701 (recorde 25) e n1001 (recorde 35), sementes 41 a 48: 16 execuções por braço.
Sucesso = terminar a fase com o número de rotas do recorde ou menos, conferido por `harness/verify.py`.
- Segue o braço com **4 sucessos ou mais acima do CONTROLE, em 16**. Se os dois passarem, segue o de mais sucessos;
  empate: TETO, por ser mais simples.
- Se nenhum passar, nenhum segue. Se nenhum chegar ao recorde em execução alguma, a aceitação não é o gargalo
  principal, e o próximo alvo é o fechamento dos últimos clientes.
- Relato obrigatório por instância. Na n701 não há degradação medida: empate do TETO ali é esperado.

## Mecanismo (não decide)
n2028 e n2727, sementes 41 e 42. Por execução: média de `sobra_media` nas janelas de índice >= 10 da tentativa,
dividida pela média na janela de índice 1, só em tentativas com mais de 10 janelas. "Parou de crescer" = razão <= 1,25
nas 4 execuções do braço. Relatar também as rotas finais: se cortou mais que o CONTROLE. Com o TETO, conter a sobra é
quase consequência da regra; o que informa é cortar ou não.

## Limites
Triagem, não prova de ganho: só duas instâncias decidem, e elas foram usadas para formular as hipóteses.

## Resultado (2026-12-29): nenhum braço passa
A primeira execução se perdeu numa queda da máquina, sem que os resultados fossem vistos. Esta repete sementes e
critério, com 6 processos em vez de 8. As 60 soluções passaram em `harness/verify.py`.
Dados: `research/fleet_diag/results/2026-12-29_aceitacao.json`.

| Instância | CONTROLE | TETO | NORMA |
|---|---|---|---|
| n701: chegou a 25 rotas | 1/8 | 0/8 | 0/8 |
| n1001: chegou a 35 rotas | 0/8 | 0/8 | 0/8 |
| n2028: rotas (sementes 41, 42) | 99, 99 | 99, 100 | 99, 99 |
| n2727: rotas (sementes 41, 42) | 74, 73 | 74, 74 | 73, 73 |
| Crescimento da sobra, n2028 | 4,52 e 4,49 | 1,14 e 0,68 | 2,35 e 2,02 |
| Crescimento da sobra, n2727 | 1,57 e 0,95 | 0,95 e 0,97 | 0,78 e 1,34 |

- Pela regra, nenhum segue. A cláusula "nenhum chegou ao recorde em execução alguma" não se aplica ao pé da letra: o
  CONTROLE chegou uma vez (n701, semente 48, 25 rotas, distância 60948; recorde 25 e 60077).
- Mecanismo: a sobra parou de crescer com o TETO (4 de 4 execuções com razão <= 1,25), não com a NORMA. Conter a sobra
  não trouxe cortes: contra a hipótese de que o crescimento da sobra impede o corte.

### Exploratório
- n701: as tentativas no K final chegam a 1 a 6 sem lugar em 23 de 24 execuções e não fecham. n1001 para em 7 a 13.
- Nas 48 execuções de n701 e n1001, o último corte saiu até 24 s virtuais, exceto o sucesso (128 s). O resto, até a
  paciência acabar (~190 s em n701, ~285 s em n1001), não produziu corte.

TETO, NORMA e `research/fleet_diag/accept_run.py` foram removidos depois deste resultado. Para repetir, use o commit 14b33e6.

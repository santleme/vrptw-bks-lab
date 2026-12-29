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

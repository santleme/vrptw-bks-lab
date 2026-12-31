# Fluxo de competição

A [avaliação pré-Challenge da CVRPLib](https://galgos.inf.puc-rio.br/cvrplib/en/challenges/3/overview)
usa um solver sequencial, entradas de XLTW-Test e limite de 1,8 s por
cliente. O ranking compara primeiro as rotas e depois a distância.
A competição de recordes usa as instâncias XLTW oficiais divulgadas após
a abertura. As medições históricas em XTW são evidência de desenvolvimento.

## Medir a versão candidata

Use o checkout cuja revisão será identificada no envio. O executor compila
uma cópia do fonte, registra o hash do binário e da entrada, e anota se o
fonte compilado corresponde ao commit. Use um diretório novo por campanha.
Por padrão, o executor usa uma CPU lógica por núcleo físico.
Para medir uma revisão já registrada, passe `--revision <commit>`.

```sh
python3 -m research.report_runs.run --data data/xltw_test --out /tmp/xltw-placar \
  --instances XLTW-Test-n1048 XLTW-Test-n2028 XLTW-Test-n5061 XLTW-Test-n10001 \
  --seeds 1 2 3
```

A lista do exemplo é um subconjunto. Para completar o placar de inscrição,
selecione as instâncias públicas elegíveis e use as sementes comuns quando
a organização as publicar. O executor exclui o caso reservado pelo projeto.
Para conferir a instalação rapidamente, acrescente `--smoke-seconds 10` e
use outro diretório. Execuções curtas ficam marcadas como ensaio.

Use `summary.json` para ler os resultados e os hashes e os arquivos `.sol`
para reverificar a última solução completa e viável observada até o prazo.
O limite externo conta da execução do processo e envia SIGTERM no prazo
e SIGKILL cinco segundos depois, se necessário. O log e o stdout bruto
ficam separados. A solução tempestiva continua elegível quando o encerramento
é imposto pelo prazo. O resumo registra à parte o momento em que o processo
foi observado como encerrado e a duração da captura. Os scripts e os resultados históricos do relatório ficam
em [research/report_runs](../research/report_runs/).

Para comparar os cronogramas, siga o [pré-registro de PACE](PREREGISTRO_PACE_XLTW.md).

O placar histórico do Kaggle usa XTW e um protocolo anterior. Para gerar
um novo pacote local desse teste pareado e conferir sua configuração, use
o modo de ensaio. O auditor exige o manifesto e as soluções baixadas das
duas partes para calcular o veredito de uma execução oficial do par.

```sh
python3 -m research.kaggle_seq.push --data data/xtw --out /tmp/xtw-pacote --teste
python3 -m research.kaggle_seq.criterio resultados-kaggle data/xtw
```

## Preencher a planilha de resultados

Baixe o [modelo oficial](https://galgos.inf.puc-rio.br/cvrplib/uploads/files/challenges/results/XLTW-Test_results-2026.12.26-15.09.21.xlsx).
O exportador requer `openpyxl>=3.1,<4` e usa as colunas, as instruções e a
formatação do modelo. Ele aceita vários resumos oficiais do mesmo binário
e só inclui resultados elegíveis, com um resultado por par de instância e
semente. A quantidade de linhas exportadas deve ser conferida antes do envio.

```sh
python3 -m research.competition.export_results --template /tmp/Modelo.xlsx \
  --out /tmp/XLTW-Test-resultados.xlsx /tmp/xltw-placar/summary.json
```

## Preparar soluções para disputa de recordes

Use uma tabela JSON atualizada do BKS no formato
`{"XLTW-n1048": {"routes": 8, "distance": 50000}}`. Use um manifesto JSONL
com uma linha por tentativa, por exemplo
`{"instance": "XLTW-n1048", "solution": "lote/s1.sol"}`. O caminho da solução
é relativo ao manifesto. As tentativas devem apontar para instâncias
locais autorizadas da competição. Para comparar a taxa observada de
melhora entre instâncias, use lotes com métodos e orçamentos comparáveis.

```sh
python3 -m research.competition.prepare_bks --data data/xltw \
  --bks bks-atual.json --attempts lotes/tentativas.jsonl --out fila-verificada
```

A fila contém a melhor solução verificada por instância, ordenada pela
redução de frota e pela vantagem relativa na distância. O JSON registra
o BKS usado na comparação e ordena as instâncias pela taxa observada de
melhora para orientar os próximos lotes.
Atualize o BKS antes de revisar a fila para envio manual.

# Guia para agentes de código neste repositório

Objetivo: melhorar as melhores soluções conhecidas do VRPTW no
[CVRPLib BKS Challenge](https://galgos.inf.puc-rio.br/cvrplib/en/challenges/3/overview) com um laboratório em que uma LLM
formula hipóteses, escreve algoritmos e mede resultados. Responda ao usuário em português.

## Mapa
| Caminho | O que é |
|---|---|
| `core/sisr.cpp`, `core/dec.cpp` | solvers clássicos (ruin-and-recreate; decomposição por grupos de rotas) |
| `workspace/exp/champion_seq.cpp`, `build.sh` | solver de 1 thread nas regras da CVRPLib: relógio virtual, trajetória fixa por semente. Não use `wall()` em decisões de busca |
| `research/fleet_diag/`, `research/clock_calibration/` | telemetria e ramos da fase de frota (`-DFLEET_DIAG`); recalibração do relógio virtual |
| `harness/` | laboratório em instâncias completas: REPL em sandbox, juiz independente, ledger. **Congelado** |
| `lab2/` | banco de recuperação: 36 subproblemas com melhoria conhecida; juiz, ferramentas MCP e execução remota |
| `research/` | medições que sustentam `docs/INVESTIGACAO.md` |
| `docs/` | pré-registros, investigação, hashes da infraestrutura congelada |
| `arms/`, `results/` | registros do experimento de quatro braços |
| `sealed/` | holdout lacrado |
| `AGENT.md` | prompt do agente do `harness/` (não é este guia) |

## Regras que não podem ser quebradas
- Não altere `harness/`: confira com `sha256sum -c docs/INFRA_CONGELADA.sha256`.
- Não rode `harness/sealed_eval.py` nem use as instâncias de `sealed/` para desenvolver; a avaliação é única e final.
- Não altere `lab2/` enquanto uma rodada estiver em andamento (`pgrep -f lab2/run.py`).
- O agente avaliado nunca vê soluções-alvo nem casos de confirmação. Alvos são públicos: código dele não pode ter rede.
- Critério de sucesso se registra antes de rodar (`docs/PREREGISTRO*.md`), não depois.
- Gasto com modelo (`lab2/run.py`, `harness/agent.py`) só com aprovação explícita do usuário.

## Preparar
Fora do git: `data/` (baixe XTW e XLTW-Test na CVRPLib; layout em `data/xtw`, `data/xtw_bks`, `data/xltw_test`,
`data/xtw_bks_table.json`), `.venv/` (Python com `pyvrp`), `bin/solver`
(`g++ -O3 -march=native -std=c++17 core/sisr.cpp -o bin/solver`), `lab2/state/`. Precisa de Linux com `bwrap` e
`prlimit`. A execução remota usa os CLIs `kaggle` e `colab` já autenticados.

## Comandos
```bash
python harness/verify.py inst.vrp sol.sol       # verificador único de soluções
python harness/lab.py start|exec|stop|audit     # laboratório completo
python harness/test_security.py                 # ataques ao sandbox do harness
python lab2/env.py prepare                      # cria lab2/state (partição 24/12)
python lab2/test_env.py                         # ~10 s
python lab2/test_cluster.py                     # ~1 min; usa Kaggle e Colab de verdade
python lab2/run.py                              # rodada do agente (gasta dinheiro)
python lab2/env.py confirm melhor.cpp nome      # confirmação nos casos que o agente não vê
```

## O que já se sabe
Leia `docs/INVESTIGACAO.md` antes de propor algo. Em resumo: melhorar um recorde exige mudanças acopladas em várias
rotas; o SISR recupera cerca de 23% (média por caso) das melhorias conhecidas, e quadruplicar o tempo quase não muda.
Use a média por caso: a soma dos ganhos é dominada por um único caso.

## Armadilhas já pagas
- Relógio no WSL: meça com `time.monotonic()`.
- Arquivos escritos por código não confiável: leia só com `harness/safefs.py` (atalhos já vazaram um segredo).
- Todo processo que espera outro precisa de prazo.
- Os 4 "núcleos" de um kernel do Kaggle são 2 físicos; com 2 solvers por núcleo, a nota sob limite de tempo muda.
- `lab2/env.py prepare` anonimiza NAME e remove COMMENT. Verifique estados antigos antes de reutilizá-los.

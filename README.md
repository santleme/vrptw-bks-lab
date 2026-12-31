# VRPTW BKS Lab

Laboratório para tentar **melhorar soluções conhecidas** (BKS) de roteamento de veículos com janelas de tempo (VRPTW), usando o [CVRPLib BKS Challenge](https://galgos.inf.puc-rio.br/cvrplib/en/challenges/3/overview) como referência.

> Leitura rápida (3 min): esta página e depois [docs/METODOLOGIA.md](docs/METODOLOGIA.md).

## O problema em termos simples

- Há um **depósito** e vários **clientes**. Cada cliente tem uma **demanda** e uma **janela de tempo** `[e, l]`: o veículo pode chegar antes de `e` (espera), mas não depois de `l`.
- Cada veículo tem **capacidade** `Q`. Ele sai do depósito, atende clientes em sequência e volta ao depósito. Cada rota é um veículo.
- Uma solução é **viável** se todos os clientes são atendidos, nenhuma rota passa da capacidade e nenhum cliente é atendido fora da janela.
- O critério é **lexicográfico**: primeiro **menos veículos**; em empate, **menor distância total**.
- Uma **BKS** (melhor solução conhecida) é a melhor solução pública para uma instância. O desafio é encontrar uma solução melhor que a BKS, ou seja, com menos rotas ou, com o mesmo número de rotas, menor distância.

## Arquitetura

```mermaid
flowchart TB
    subgraph Congelado["Congelado (SHA-256)"]
      core["core/ · SISR e DEC<br/>referências"]
      harness["harness/ · juiz, verify.py,<br/>sandbox, ledger"]
    end
    subgraph Lab["Laboratório"]
      lab2["lab2/ · recuperação<br/>36 casos: 24 dev / 12 confirm<br/>juiz, MCP, Kaggle/Colab"]
      research["research/ e docs/ · medições<br/>investigação, pré-registros"]
      exp["workspace/exp/, arms/, results/<br/>variantes e histórico"]
    end
    sealed[("sealed/ · holdout lacrado<br/>uso único, no fim")]

    lab2 -- "nota do juiz local" --> harness
    lab2 -- "subproblemas de rotas" --> core
    exp -. "não substitui" .-> core
    research -- "pré-registro antes de rodar" --> lab2
    sealed -. "proibido no desenvolvimento" .- lab2
```

| Diretório | O que é | Pode editar? |
|---|---|---|
| `core/` | Solvers de referência: SISR (remover e reinserir clientes) e DEC (decomposição por rotas). | Não (congelado) |
| `harness/` | Juiz independente de instâncias completas, sandbox, estatística e ledger. | Não (congelado) |
| `lab2/` | Recuperação de melhorias históricas em subproblemas. Não alterar durante uma rodada (`pgrep -f lab2/run.py`). | Sim, fora de rodadas |
| `research/`, `docs/` | Medições, scripts, investigação e pré-registros. | Sim |
| `workspace/exp/`, `arms/`, `results/` | Variantes e histórico de experimentos. | Sim, como histórico |
| `sealed/` | Holdout final, avaliado uma única vez. | **Nunca** para desenvolvimento |

Para o fluxo de trabalho, as regras completas e as restrições de execução, veja [AGENTS.md](AGENTS.md).

## Começo rápido

Você precisa de Linux, Python 3.11+, GNU Make e g++ com C++17. Os testes offline usam só a biblioteca padrão e arquivos versionados.

```sh
make check    # hashes da infraestrutura, testes offline e sintaxe dos solvers
make test     # só tests/, com serviços remotos simulados
make doctor   # lista ferramentas encontradas e pré-requisitos ausentes
```

`make check` não gasta créditos e não toca nos arquivos congelados. Não rode descoberta de testes na raiz: scripts antigos de integração têm efeitos colaterais.

**Antes de rodar algo que custa dinheiro ou tempo remoto:**

- `lab2/test_cluster.py` usa Kaggle e Colab de verdade.
- `lab2/run.py` e `harness/agent.py` gastam créditos de LLM.
- Ambos exigem autorização explícita.

Para o laboratório de recuperação, instale também `bwrap`, `prlimit` e `taskset`. Depois, `python3 lab2/env.py prepare` cria um estado novo em `lab2/state/`. Os dados completos (XTW e XLTW-Test da CVRPLib) não estão no Git; veja a seção de preparação em [AGENTS.md](AGENTS.md).

## Solver de competição

O executável sequencial é `workspace/exp/champion_seq.cpp`. O build padrão requer Linux x86-64, g++ com C++17 e CPU com suporte ao perfil x86-64-v3, que inclui AVX2, FMA e BMI2. Para uma CPU sem esse perfil, compile com `MARCH=x86-64 ./build.sh` e meça a versão resultante separadamente.

```sh
./build.sh
./solver data/xltw_test/XLTW-Test-n1048.vrp 1884.6 71 > resultado.sol
python3 harness/verify.py data/xltw_test/XLTW-Test-n1048.vrp resultado.sol
```

O exemplo usa 1047 clientes e o orçamento de 1,8 s por cliente. Para medir o binário da competição com prazo externo, registrar o placar XLTW-Test e preparar a planilha, siga o [fluxo de competição](docs/COMPETICAO.md). A triagem de frota em XTW no Kaggle tem seu [pré-registro próprio](docs/PREREGISTRO_FROTA_PENALIZADA.md).

## Como ler os resultados

- **Cada caso pesa igual.** Para cada caso, mede-se a fração da melhoria conhecida que foi recuperada (no máximo 100%). Depois faz-se a média entre sementes e entre casos. Um caso com ganho grande não domina o resultado.
- **Menos rotas vale 100%.** Execução inválida vale zero.
- **Orçamento curto não prova nada sozinho.** Em instâncias grandes, 60 s a 300 s podem inverter o ranking enquanto a frota ainda cai. O orçamento oficial é `1,8·n` s.

## Onde estão os resultados

- [Investigação: por que as soluções públicas são difíceis de melhorar](docs/INVESTIGACAO.md)
- [Pré-registro e resultado do teste com LLM](docs/PREREGISTRO_RECUPERACAO.md) e [resultado](docs/RESULTADO_RECUPERACAO.md)
- [Profiling do SISR em n ≥ 5 mil](research/profiling/ISSUE3_PROFILING.md)
- [Correlação de ranking entre orçamentos](research/issue4/README.md)
- [Metodologia completa](docs/METODOLOGIA.md)

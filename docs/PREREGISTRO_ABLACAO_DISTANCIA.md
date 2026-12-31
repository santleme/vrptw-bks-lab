# Ablação da triagem de distância

A triagem pareada do pacote `45f13b5` passou em 60 s. Medir agora o pacote e
três variantes compiladas a partir do mesmo fonte: `MEM_STACK=0`, `T_SCALE=0`
e `DIST_BANK=0`. Ao desligar o banco, o estágio memético também deixa de
disparar, pois o gatilho depende do estado do banco.

Usar n837, n895 e n1001, sementes 77 e 78, com 60 s por execução. O bloco
da mesma instância e semente roda no mesmo núcleo físico em ordem rotacionada.
Compilar com as mesmas opções da triagem. Conferir cada solução com o verificador.

Cada variante se compara com o pacote completo nos seis blocos. Aplicar o
mesmo critério léxico e os mesmos limiares da triagem: nenhuma perda de rota
por bloco e, se ganhar rota, distância média até 0,3% pior nos empatados. Se
todas as frotas empatarem, exigir queda média de pelo menos 0,1% na distância.
Se mais de uma variante passar, escolher individualmente a que mais reduz
a soma das rotas, depois a com menor variação média de distância nos empates.
Esta rodada mede o efeito de cada retirada dentro do pacote. A promoção
exige confirmação pareada contra a main com tempo oficial.

## Resultado da ablação

As 24 execuções foram válidas. Todos os braços empataram em frota nos seis
blocos. As mudanças médias em distância em relação ao pacote completo foram:

| Variante | Distância |
|---|---:|
| Sem estágio memético | +0,054% |
| Sem escala de temperatura | +0,345% |
| Sem banco, com estágio memético inativo | +0,790% |

Nenhuma variante passou. O pacote completo de `45f13b5` segue como candidato
para a confirmação oficial contra a main. A diferença de 0,054% sem estágio
memético é pequena nesta amostra.

[Placar por bloco](../research/triagem_distancia/ablacao.json) ·
[soluções verificadas](../research/triagem_distancia/solucoes_ablacao)

```sh
python3 research/triagem_distancia.py --ablacao --data data/xtw --out medicoes-ablacao
```

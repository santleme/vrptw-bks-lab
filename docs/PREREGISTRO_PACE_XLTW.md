# Comparação de PACE em XLTW-Test

O relatório histórico do solver registrou relógio virtual avançando entre
0,40 e 0,47 do tempo real e nenhum reaquecimento nas cinco execuções. A
hipótese é que reduzir o orçamento virtual planejado permite alcançar o
reaquecimento sem sacrificar a frota. A busca continua determinística por
semente, com o relógio real usado para encerrar a execução.

Compare `--pace 0.60` com `--pace 0.48` na mesma revisão, com as mesmas
opções de compilação. Use XLTW-Test-n1048, n2028, n3975, n5061 e n10001,
sementes 81, 82 e 83 e o prazo de 1,8 s por cliente.
Cada par usa a mesma CPU lógica, em um núcleo físico exclusivo.
Execute as duas campanhas sem sobreposição, com os mesmos argumentos
de instância, semente e CPU na mesma ordem. Preserve os logs por fase.
Confira as 30 execuções e soluções pelo protocolo do executor.

A variante deve alcançar o reaquecimento em mais pares que o controle,
sem usar mais rotas em nenhum par. Conte apenas `inicio_reaquece` com
timestamp do solver estritamente anterior ao prazo. Se houver redução de frota, a distância
pode subir até 0,3% em média nos pares empatados em rotas. Se todos os pares
empatarem em frota, exija redução de pelo menos 0,1% na distância. Para a
distância, calcule primeiro a variação percentual média por instância e
depois faça a média entre as instâncias com pares empatados.

O comparador aplica esse critério aos resumos elegíveis.

```sh
python3 -m research.competition.compare_pace controle/summary.json candidato/summary.json
```

Meça a troca de PACE separadamente da confirmação do candidato `45f13b5`.

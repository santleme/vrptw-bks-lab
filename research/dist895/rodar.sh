#!/bin/bash
# rodar.sh BIN SAIDA SEGUNDOS "sementes" "rotulo|modo|VAR=v ..." ...   8 processos, um por núcleo físico
BIN=$1; O=$2; T=$3; SEEDS=$4; shift 4; mkdir -p "$O"
D=/home/lucas_coimbra/ship/puc-rio/data/xtw/XTW-n895.vrp; C=$HOME/.cache/vrptw-bks/fpen/placar
i=0
for s in $SEEDS; do for ck in 73 72; do for v in "$@"; do IFS='|' read -r r m e <<<"$v"
  a=$C/n895.antigo.$ck.sol; b=$C/n895.antigo.$((145-ck)).sol; n=$O/$r.$ck.$s
  env $e timeout $((T+30)) taskset -c $((2*(i%8))) $BIN $D $T $s $m $a $b >$n.sol 2>$n.log &
  i=$((i+1)); [ $((i%8)) = 0 ] && wait
done; done; done; wait
for f in "$O"/*.sol; do v=$(python3 -W ignore harness/verify.py $D $f); echo "$(basename $f .sol) $(grep ^FIM ${f%.sol}.log | cut -d' ' -f3-6) | $v"; done

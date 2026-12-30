#!/bin/bash
# lote.sh BIN SAIDA SEGUNDOS < linhas "rotulo instancia semente modo ponto.sol VAR=v ..."; 8 por vez, um por núcleo físico
BIN=$1; O=$2; T=$3; mkdir -p "$O"; D=/home/lucas_coimbra/ship/puc-rio/data/xtw
export BIN O T D
nl -v0 -w1 -s' ' | xargs -P 8 -d '\n' -I{} bash -c '
  set -- {}; r=$2; i=$3; s=$4; m=$5; p=$6; shift 6; n=$O/$r.$i.$(basename $p .sol).$s
  for c in 0 2 4 6 8 10 12 14; do exec 9>$O/.nucleo$c; flock -n 9 && break; done
  env "$@" timeout $((T+40)) taskset -c $c $BIN $D/XTW-n$i.vrp $T $s $m $p >$n.sol 2>$n.log
  v=$(python3 -W ignore harness/verify.py $D/XTW-n$i.vrp $n.sol)
  echo "$(basename $n) $(grep ^FIM $n.log | cut -d" " -f3-6) | $v" >> $O/resumo.txt'

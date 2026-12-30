# Busca de frota penalizada (FLEET_PEN) contra o solver atual, execução completa

Registrado antes de rodar.

**Pergunta:** ligar `FLEET_PEN` por padrão melhora o resultado final, incluindo o custo quando ela não corta a rota?

**Desenho:** XTW-n701, n895, n957 e n1001; sementes 61 e 62 (nunca usadas); limite oficial 1,8·n s; 1 thread; 8 processos
por vez, um por núcleo físico. Os dois braços saem do mesmo `champion_seq.cpp` e só diferem em `-DFLEET_PEN=1`.
Os parâmetros foram ajustados na n701 e, em parte, na n1001. Toda solução passa por `harness/verify.py`.

**Liga por padrão se as três valerem:**
1. n701 com 25 rotas nas 2 sementes do braço novo;
2. nenhum par com mais rotas que o solver atual;
3. nos pares com o mesmo número de rotas, distância média no máximo 0,3% pior.

Se só a 3 falhar, reduz-se a fatia de tempo da busca (hoje até 42% do planejado) e repete-se com sementes novas.
São só 2 sementes por instância: serve para decidir o padrão, não para afirmar uma taxa de corte.

**Situação:** interrompido a pedido do usuário após cerca de 1 min, por ser longo demais. Nenhum resultado foi produzido.
Ver `docs/AUDITORIA_FROTA.md`.

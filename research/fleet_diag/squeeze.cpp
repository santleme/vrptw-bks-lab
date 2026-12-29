// Mede runPenaltySqueeze() do champion_seq.cpp em estados dados (ids do ARQUIVO). Usado por squeeze.py, que gera
// champion_instr.cpp: o mesmo código com contadores (g_minTw, g_steps), sem mudar a trajetória.
//   squeeze inst.vrp < estados    linha: id semente nFora fora... nRotas (len cliente...)...
#include <climits>
static int g_minTw = INT_MAX;
static long long g_steps = 0;
#define main solver_main
#include "champion_instr.cpp"
#undef main
#include <iostream>

static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Confere os deltas O(1) contra a simulação direta: devolve o nº de divergências em `k` inserções sorteadas.
static int checkInsert(Solver& s, int c, int k) {
  s.pLoadFromSolver();
  int bad = 0;
  for (int i = 0; i < k; i++) {
    const int a = 1 + s.rng.below(s.n);
    if (s.PD[a].rt < 0) continue;
    const int r = s.PD[a].rt;
    int cb, d = s.pEvalInsertTW(a, c, s.dist(a, c), cb), t = s.e0, tw = 0, prev = s.S(r);
    auto go = [&](int v) {
      t += s.TW[prev].s + s.pDist(prev, v);
      if (t < s.TW[v].e) t = s.TW[v].e;
      if (t > s.TW[v].l) tw += t - s.TW[v].l, t = s.TW[v].l;
      prev = v;
    };
    for (int v = s.PD[s.S(r)].nx;; v = s.PD[v].nx) {
      go(v);
      if (v == s.T(r)) break;
      if (v == a) go(c);
    }
    bad += tw - s.PR[r].twV != d;
  }
  return bad;
}

int main(int, char** argv) {
  T0 = std::chrono::steady_clock::now();
  Solver M(Params{}, 1);
  M.load(argv[1]);
  M.buildNeighbors();
  M.init();
  vector<int> inv(M.n + 1), ids(M.n);
  for (int i = 1; i <= M.n; i++) inv[M.orig[i]] = i, ids[i - 1] = i;
  int id, seed, nf, nr;
  while (std::cin >> id >> seed >> nf) {
    vector<int> fora(nf);
    for (int& c : fora) std::cin >> c, c = inv[c];
    std::cin >> nr;
    Routes R(nr);
    size_t cnt = nf;
    for (auto& r : R) {
      int m;
      std::cin >> m;
      r.resize(m);
      cnt += m;
      for (int& c : r) std::cin >> c, c = inv[c];
    }
    struct Mode { const char* nome; double sec, chunk; int steps; };
    // codigo = os limites que o Trigger A usa hoje; uma = uma chamada até o fim do orçamento (repete se voltar antes);
    // rec = recomeços de 0,14 s com nova semente
    const Mode modes[] = {{"codigo", 0, nf == 1 ? 0.14 : 0.07, nf == 1 ? 700 : 320}, {"uma", 0.14, 0.14, INT_MAX - 1},
                          {"uma", 2, 2, INT_MAX - 1}, {"uma", 20, 20, INT_MAX - 1}, {"rec", 2, 0.14, INT_MAX - 1},
                          {"rec", 20, 0.14, INT_MAX - 1}};
    int k = 0;
    for (const Mode& m : modes) {
      Solver s(Params{}, 7919ULL * seed + id * 31 + k++);
      s.loadSub(M, ids);  // como soloRound(): mesmas duas camadas de numeração da fase de frota
      s.buildNeighbors(&M);
      s.init();
      s.loadRoutes(R);
      if (s.extractRawRoutes().size() != R.size()) return 3;
      size_t in = 0;
      for (int c = 1; c <= s.n; c++) in += s.D[c].rt >= 0;
      if (in + nf != cnt || cnt != (size_t)s.n) return 4;  // loadRoutes() descarta cliente inviável em silêncio
      s.absent = fora;
      s.maxRoutes = s.used;
      s.updateCapFlags();
      const int bad = checkInsert(s, fora[0], 300);
      g_minTw = INT_MAX, g_steps = 0;
      const int64_t v0 = g_vns;
      const double w0 = now();
      int calls = 0, tw0 = -1;
      bool ok = false;
      s.pLoadFromSolver();  // violação logo depois da inserção forçada
      for (int c : fora) s.pInsertMinPen(c, 1.0 / s.avgQ, 1.2 / std::max(1.0, s.H * 0.04), 0.0005 / std::max(1.0, s.H * 0.02));
      tw0 = s.pTotTwV;
      do {
        const double left = m.sec > 0 ? m.sec - (g_vns - v0) * 1e-9 : m.chunk;
        ok = s.runPenaltySqueeze(fora, m.steps, std::min(m.chunk, left));
        calls++;
      } while (!ok && (g_vns - v0) * 1e-9 < m.sec);
      printf("{\"id\":%d,\"modo\":\"%s\",\"orc\":%g,\"ok\":%d,\"virt\":%.4f,\"real\":%.4f,\"passos\":%lld,\"chamadas\":%d,"
             "\"tw_ini\":%d,\"tw_min\":%d,\"capTight\":%d,\"delta_errado\":%d,\"rotas\":[",
             id, m.nome, m.sec, ok, (g_vns - v0) * 1e-9, now() - w0, g_steps, calls, tw0, ok ? 0 : g_minTw, s.capTight, bad);
      if (ok) {
        auto q = s.extractRawRoutes();
        for (size_t i = 0; i < q.size(); i++) {
          printf("%s[", i ? "," : "");
          for (size_t j = 0; j < q[i].size(); j++) printf("%s%d", j ? "," : "", M.orig[s.orig[q[i][j]]]);
          printf("]");
        }
      }
      printf("]}\n");
      fflush(stdout);
    }
  }
}

// Auditoria exata de inserção. Entrada: n Q; n+1 linhas "x y q s e l"; depois estados "nf fora... nr {len c...}".
// Saída, uma linha JSON por estado.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
using namespace std;
using ll = long long;
int n, Q;
vector<ll> X, Y, q, s, E, L;
static ll dist(int a, int b) {
  ll sq = (X[a] - X[b]) * (X[a] - X[b]) + (Y[a] - Y[b]) * (Y[a] - Y[b]), r = (ll)sqrtl((long double)sq);
  while (r * r > sq) r--;
  while ((r + 1) * (r + 1) <= sq) r++;
  return sq > r * r + r ? r + 1 : r;
}
struct Route {
  vector<int> v;          // 0, clientes, 0
  vector<ll> st, lt;      // início de serviço mais cedo / mais tarde
  ll load = 0;
  void build() {
    const int m = v.size();
    st.assign(m, 0), lt.assign(m, 0), load = 0;
    st[0] = E[0];
    for (int i = 1; i < m; i++) st[i] = max(st[i - 1] + s[v[i - 1]] + dist(v[i - 1], v[i]), E[v[i]]);
    lt[m - 1] = L[0];
    for (int i = m - 2; i >= 0; i--) lt[i] = min(L[v[i]], lt[i + 1] - s[v[i]] - dist(v[i], v[i + 1]));
    for (int c : v) load += q[c];
  }
  // atraso total mínimo para pôr c depois da posição i (0 = viável no tempo)
  ll late(int c, int i) const {
    const int a = v[i], b = v[i + 1];
    ll t = max(st[i] + s[a] + dist(a, c), E[c]), w = max(0LL, t - L[c]);
    t = min(t, L[c]);
    return w + max(0LL, max(t + s[c] + dist(c, b), E[b]) - lt[i + 1]);
  }
};
static Route without(const Route& r, int i) {
  Route o = r;
  o.v.erase(o.v.begin() + i), o.build();
  return o;
}
static int fit(const Route& r, int c) {
  if (r.load + q[c] > Q) return -1;
  for (int i = 0; i + 1 < (int)r.v.size(); i++)
    if (!r.late(c, i)) return i;
  return -1;
}
static bool joint(vector<Route>& R, vector<int> f) {
  if (f.empty()) return true;
  for (size_t k = 0; k < f.size(); k++) {
    vector<int> g = f;
    g.erase(g.begin() + k);
    for (Route& r : R) {
      if (r.load + q[f[k]] > Q) continue;
      for (int i = 0; i + 1 < (int)r.v.size(); i++)
        if (!r.late(f[k], i)) {
          const Route old = r;
          r.v.insert(r.v.begin() + i + 1, f[k]), r.build();
          if (joint(R, g)) return true;
          r = old;
        }
    }
  }
  return false;
}
int main() {
  if (scanf("%d %d", &n, &Q) != 2) return 1;
  for (auto* p : {&X, &Y, &q, &s, &E, &L}) p->resize(n + 1);
  for (int i = 0; i <= n; i++)
    if (scanf("%lld %lld %lld %lld %lld %lld", &X[i], &Y[i], &q[i], &s[i], &E[i], &L[i]) != 6) return 1;
  int nf;
  while (scanf("%d", &nf) == 1) {
    vector<int> f(nf);
    for (int& c : f) if (scanf("%d", &c) != 1) return 1;
    int nr;
    if (scanf("%d", &nr) != 1) return 1;
    vector<Route> R(nr);
    vector<int> rt(n + 1, -1);
    for (int k = 0; k < nr; k++) {
      int m;
      if (scanf("%d", &m) != 1) return 1;
      R[k].v.assign(m + 2, 0);
      for (int i = 1; i <= m; i++) if (scanf("%d", &R[k].v[i]) != 1) return 1;
      for (int i = 1; i <= m; i++) rt[R[k].v[i]] = k;
      R[k].build();
    }
    printf("{\"fora\":[");
    for (int j = 0; j < nf; j++) {
      ll best = 1LL << 60;
      int br = -1, pos = 0, routes = 0, cap = 0;
      for (int k = 0; k < nr; k++) {
        bool any = false;
        const bool ok = R[k].load + q[f[j]] <= Q;
        cap += ok;
        for (int i = 0; i + 1 < (int)R[k].v.size(); i++) {
          const ll w = R[k].late(f[j], i);
          if (w < best) best = w, br = k;
          if (!w && ok) pos++, any = true;
        }
        routes += any;
      }
      printf("%s{\"c\":%d,\"posicoes\":%d,\"rotas\":%d,\"rotas_cap\":%d,\"atraso_min\":%lld,\"rota_min\":%d}", j ? "," : "",
             f[j], pos, routes, cap, best, br);
    }
    vector<Route> J = R;
    const bool all = joint(J, f);
    // Cadeias 1-por-1: x ocupa o lugar de w (em qualquer posição da rota de w); termina quando alguém cabe direto.
    vector<int> direct(n + 1, -1);
    int movable = 0;
    auto isOut = [&](int c) { return find(f.begin(), f.end(), c) != f.end(); };
    for (int c = 1; c <= n; c++) {
      for (int k = 0; k < nr && direct[c] < 0; k++)
        if (k != rt[c] && fit(R[k], c) >= 0) direct[c] = k;
      movable += direct[c] >= 0 && !isOut(c);
    }
    vector<vector<Route>> cut(nr);
    for (int k = 0; k < nr; k++)
      for (int i = 1; i + 1 < (int)R[k].v.size(); i++) cut[k].push_back(without(R[k], i));
    // relaxada: ignora conflito de rotas repetidas; "nenhuma" prova que não há cadeia de rotas distintas
    vector<int> d(n + 1, -1), par(n + 1, 0), qu;
    for (int c : f) d[c] = 0, qu.push_back(c);
    int end = 0;
    for (size_t h = 0; h < qu.size() && !end; h++) {
      const int x = qu[h];
      if (direct[x] >= 0) { end = x; break; }
      for (int k = 0; k < nr; k++) {
        if (k == rt[x]) continue;
        for (size_t i = 0; i < cut[k].size(); i++) {
          const int w = R[k].v[i + 1];
          if (d[w] < 0 && fit(cut[k][i], x) >= 0) d[w] = d[x] + 1, par[w] = x, qu.push_back(w);
        }
      }
    }
    bool valid = end != 0;
    vector<int> path;
    if (end) {
      vector<int> used{direct[end]};
      for (int x = end; ; x = par[x]) { path.push_back(x); if (d[x] == 0) break; used.push_back(rt[x]); }
      sort(used.begin(), used.end());
      valid = unique(used.begin(), used.end()) == used.end();
    }
    printf("],\"conjunta\":%s,\"transferiveis\":%d,\"alcancaveis\":%d,\"cadeia\":%d,\"cadeia_valida\":%s,\"caminho\":[",
           all ? "true" : "false", movable, (int)qu.size() - nf, end ? d[end] : -1, valid ? "true" : "false");
    for (size_t i = 0; i < path.size(); i++) printf("%s%d", i ? "," : "", path[path.size() - 1 - i]);
    printf("]}\n");
  }
}

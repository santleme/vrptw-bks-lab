// Sprint da distância na n895: parte de uma solução pronta e testa uma hipótese por execução.
// uso: sprint inst.vrp segundos semente modo ponto.sol [segundo.sol]     (parâmetros por -D ou ambiente)
#define main champion_main
#include "../../workspace/exp/champion_seq.cpp"
#undef main
#include <fstream>
#include <map>
#include <sstream>
#include <string>

static double env(const char* k, double d) { const char* v = getenv(k); return v ? atof(v) : d; }
static double g_len;  // real seconds of the run
static double frac() { return std::clamp(wall() / g_len, 0.0, 1.0); }

struct X : Solver {
  using Solver::Solver;
  static double geo(double a, double b, double f) { return a * std::pow(b / a, f); }

  void pInit() {
    pLog = false;
    pE.assign(3 * n + 3, e0);
    for (int c = 1; c <= n; c++) pE[c] = std::max(e0 + depotDist[c], (int)TW[c].e) + TW[c].s;
    pImp = 0;
    pLoadFromSolver();
    pVer.assign(n + 1, 0), pTested.assign(n + 1, -1), pClock = 0;
    pSaved.assign(n + 1, 0), pPos.assign(3 * n + 3, 0), pInQ.assign(n + 1, 0);
    pC.assign(3 * n + 3, 0.0), pPre.assign(3 * n + 3, 0.0);
    pQueue.clear(), pUndoLen = 0;
    for (int r : pActiveR) pFix(r);
    pLog = true;
  }
  // H1: distance annealing with K fixed and priced lateness; the price keeps the search near feasibility
  long long penalDist(double fEnd, double Ta, double Tb, double w0, double target, PSol& best, bool keepW = false) {
    static double wT = 0;
    if (!keepW || wT == 0) wT = w0;
    const double avgE = (double)total / std::max(1, n + used), wC = 20.0 * avgE / std::max(1.0, avgQ), f0 = frac();
    long long D0 = 0, it = 0, seen = 0, ok = 0;
    for (int r : pActiveR) D0 += pRouteDist(r);
    double T = Ta;
    while (!g_stop) {
      if ((it & 63) == 0) {
        const double f = (frac() - f0) / std::max(1e-9, fEnd - f0);
        if (f >= 1.0) break;
        T = geo(Ta, Tb, f);
        elapsed();
      }
      it++;
      const int cap0 = pTotCapV;
      for (int k = 0; k < pUndoLen; k++) pSaved[pUndo[k].r] = 0;
      pUndoLen = 0;
      pKick(wT, wC);
      pSearchQueue(wT, wC);
      long long D1 = D0;
      double dLate = 0;
      for (int k = 0; k < pUndoLen; k++) {
        const int r = pUndo[k].r;
        D1 += pRouteDist(r) - pUndo[k].dist, dLate += pLate(r) - pUndo[k].late;
      }
      if ((double)(D1 - D0) + wT * dLate + wC * (pTotCapV - cap0) < -T * std::log(rng.real() + 1e-300)) D0 = D1;
      else
        for (int k = 0; k < pUndoLen; k++) pSetRoute(pUndo[k].r, pUndo[k].seq);
      seen++, ok += pTotTwV == 0;
      if (pTotTwV == 0 && pTotCapV == 0 && D0 < best.d) pSnap(best);
      if (seen == 200) {
        wT = std::clamp(ok < target * seen ? wT * 1.08 : wT / 1.08, 0.2, 100.0);
        seen = ok = 0;
      }
      static double next = 0;
      if (wall() >= next) fprintf(stderr, "t=%.0f T=%.1f w=%.2f tw=%d D=%lld melhor=%lld it=%lld\n", wall(), T, wT, pTotTwV, D0, best.d, it), next = wall() + 5;
    }
    return it;
  }
  // H1b: same search, but with the pricing that cuts routes: low general price rising inside each cycle and a
  // price per customer that grows on late routes and fades. A cycle restarts hot from the current state.
  long long penalDist2(double Ta, double Tb, double w0, double w1, double cyc, double grow, bool restart, PSol& best) {
    const double avgE = (double)total / std::max(1, n + used), wC = 20.0 * avgE / std::max(1.0, avgQ);
    long long D0 = 0, it = 0, okAll = 0, hits = 0;
    for (int r : pActiveR) D0 += pRouteDist(r);
    double T = Ta, wT = w0, next = 0;
    int minTw = 1 << 30, cycle = 0;
    const PSol first = best;
    while (!g_stop) {
      if ((it & 63) == 0) {
        const double g = frac() * cyc;
        if (frac() >= 1.0) break;
        if ((int)g != cycle) {
          fprintf(stderr, "ciclo %d menor atraso=%d melhor=%lld\n", cycle, minTw, best.d);
          cycle = (int)g, minTw = 1 << 30;
          if (restart) { pLoad(best.r); D0 = best.d; }
        }
        T = geo(Ta, Tb, g - cycle), wT = geo(w0, w1, g - cycle);
        elapsed();
        if (wall() >= next) fprintf(stderr, "t=%.0f T=%.1f w=%.1f tw=%d D=%lld melhor=%lld it=%lld viavel=%lld\n", wall(), T, wT, pTotTwV, D0, best.d, it, okAll), next += 5;
      }
      it++;
      const int cap0 = pTotCapV;
      for (int k = 0; k < pUndoLen; k++) pSaved[pUndo[k].r] = 0;
      pUndoLen = 0;
      pKick(wT, wC);
      pSearchQueue(wT, wC);
      long long D1 = D0;
      double dLate = 0;
      for (int k = 0; k < pUndoLen; k++) {
        const int r = pUndo[k].r;
        D1 += pRouteDist(r) - pUndo[k].dist, dLate += pLate(r) - pUndo[k].late;
      }
      if ((double)(D1 - D0) + wT * dLate + wC * (pTotCapV - cap0) < -T * std::log(rng.real() + 1e-300)) D0 = D1;
      else
        for (int k = 0; k < pUndoLen; k++) pSetRoute(pUndo[k].r, pUndo[k].seq);
      minTw = std::min(minTw, pTotTwV);
      if (pTotTwV == 0 && pTotCapV == 0) {
        okAll++;
        if (D0 < best.d) pSnap(best), hits++;
      }
      if (it % 1000 == 0) {
        const double g = grow * (double)pActiveR.size() / n;
        for (int c = 1; c <= n; c++) pC[c] *= PF_DECAY;
        for (int r : pActiveR) {
          const double add = PR[r].twV ? g : 0.0;
          double w = 0;
          for (int v = (int)PD[S(r)].nx; v != T_(r); v = (int)PD[v].nx) pPre[v] = w += pC[v] += add;
          pPre[T_(r)] = w, pVer[r] = ++pClock;
        }
      }
    }
    fprintf(stderr, "ciclo %d menor atraso=%d melhor=%lld recordes=%lld\n", cycle, minTw, best.d, hits);
    return it;
  }
  inline int T_(int r) const { return this->Solver::T(r); }
  // H3b: ruin and recreate that may leave customers out at a price; routes stay feasible, so moves stay cheap.
  // The price of a customer grows while it stays out and fades afterwards; the general level rises along a cycle.
  long long bankAnneal(double Ta, double Tb, double l0, double l1, double cyc, int maxBank, double grow) {
    absent.clear();
    fleetMode = capTight = capUltraTight = false;
    packW = 1, absW = nullptr;
    const int K = used;
    maxRoutes = K;
    vector<float> w(n + 1, 0.f);
    vector<int> bank;
    long long it = 0, zero = 0, rec = 0, sumB = 0, D0min = LLONG_MAX;
    double T = Ta, lam = l0, next = 0;
    const double Tbase = (double)total / std::max(1, n + used);
    const double up = env("UP", 0), down = env("DOWN", 0);  // feedback: dearer while someone is out
    auto price = [&](const vector<int>& v) { double x = 0; for (int c : v) x += 1.0 + w[c]; return x; };
    while (!g_stop) {
      if ((it & 127) == 0) {
        const double f = frac();
        if (f >= 1.0) break;
        const double g = f * cyc - std::floor(f * cyc);
        T = geo(Ta, Tb, g);
        if (up == 0) lam = geo(l0, l1, g);
        elapsed();
        if (wall() >= next) {
          fprintf(stderr, "t=%.0f T=%.1f lam=%.0f fora=%zu D=%lld melhor=%lld it=%lld completas=%lld recordes=%lld media_fora=%.2f\n", wall(), T, lam, bank.size(), total, bTotal, it, zero, rec, it ? (double)sumB / it : 0.0);
          next += 5;
        }
      }
      if (it % 2000 == 0) {
        for (int c = 1; c <= n; c++) w[c] *= 0.98f;
        for (int c : bank) w[c] += (float)grow;
        if (up > 0) lam = std::clamp(bank.empty() ? lam / (1 + down) : lam * (1 + up), 1.0 * Tbase, env("CAP", 100) * Tbase);
      }
      it++, sumB += bank.size();
      absent = bank;
      begin();
      if (rng.real() < 0.10) ruin(18.0, 7.0, rng.real() < 0.35);
      else ruin(P.cbar, P.lmax, rng.real() < 0.30);
      const double thr = -T * std::log(rng.real() + 1e-300), p0 = lam * price(bank), m = thr + std::max(25.0, 1.5 * T);
      recreate(false, maxBank + 1, oTotal + (long long)(p0 + m) + 1);
      if ((int)absent.size() <= maxBank) {
        const double p1 = lam * price(absent);
        if (total + p1 < oTotal + p0 + m && (T < 35.0 || (it & 1) == 0)) leanLocalSearch(order, P.lsk);
        if (total + p1 < oTotal + p0 + thr) {
          commit(), bank = absent;
          if (bank.empty()) {
            zero++;
            if (used < bUsed || (used == bUsed && total < bTotal)) saveBest(), rec++;
          }
          continue;
        }
      }
      rollback();
    }
    absent.clear();
    restoreBest();
    fprintf(stderr, "banco completas=%lld recordes=%lld\n", zero, rec);
    return it;
  }
  // H3: larger removals of customers close in space and time, feasible space only
  long long bigRuin(double endT, double tHi, double tLo, double share) {
    absent.clear();
    fleetMode = capTight = capUltraTight = false;
    packW = 1, absW = nullptr, maxRoutes = used;
    const double start = elapsed();
    long long it = 0;
    while (!g_stop) {
      const double f = (elapsed() - start) / (endT - start);
      if (f >= 1.0) break;
      const double T = geo(tHi, tLo, f);
      it++;
      begin();
      if (rng.real() < share) ruinOverlapping(true);
      else ruin(30.0, 25.0, rng.real() < 0.3);
      const double thr = -T * std::log(rng.real() + 1e-300), m = thr + std::max(25.0, 1.5 * T);
      recreate(false, 1, oTotal + (long long)m + 1);
      if (absent.size() == 1 && total < oTotal + m && tryFeasibleEjectionChain(absent[0], 1, nullptr, -1, true)) absent.clear();
      if (absent.empty() && total < oTotal + m) leanLocalSearch(order, P.lsk);
      if (!(absent.empty() && (used < oUsed || total < oTotal + thr))) { rollback(), absent.clear(); continue; }
      commit();
      if (used < bUsed || (used == bUsed && total < bTotal)) saveBest(), maxRoutes = used;
    }
    restoreBest();
    return it;
  }
};

static Routes readSol(const Solver& M, const char* path) {
  std::ifstream f(path);
  std::map<int, int> inv;
  for (int c = 1; c <= M.n; c++) inv[M.orig[c]] = c;
  Routes r;
  std::string l;
  while (std::getline(f, l)) {
    if (l.rfind("Route", 0) != 0) continue;
    if (l.rfind("Route #1:", 0) == 0) r.clear();
    std::stringstream s(l.substr(l.find(':') + 1));
    r.emplace_back();
    for (int c; s >> c;) r.back().push_back(inv.at(c));
  }
  return r;
}
static long long cost(const Solver& M, const Routes& R) {
  long long d = 0;
  for (auto& q : R) {
    d += M.depotDist[q[0]] + M.depotDist[q.back()];
    for (size_t i = 1; i < q.size(); i++) d += M.dist(q[i - 1], q[i]);
  }
  return d;
}
template <class J>
static Sol round_(const Solver& M, const Routes& cur, const vector<int>& ids, Rng& rng, const J& job) {
  X s(Params{}, rng.next());
  s.loadSub(M, ids), s.buildNeighbors(&M), s.init();
  vector<int> loc(M.n + 1, 0);
  for (int c = 1; c <= s.n; c++) loc[s.orig[c]] = c;
  Routes q = cur;
  for (auto& r : q) for (int& c : r) c = loc[c];
  s.loadRoutes(q), s.syncBestFull(), s.maxRoutes = s.used;
  Routes out = job(s, loc);
  for (auto& r : out) for (int& c : r) c = s.orig[c];
  Sol o; o.r = out, o.cost = cost(M, out);
  return o;
}

int main(int argc, char** argv) {
  T0 = std::chrono::steady_clock::now();
  if (argc < 6) return 2;
  g_len = atof(argv[2]);
  g_wallEnd = g_len + 5;
  const uint64_t seed = strtoull(argv[3], nullptr, 10);
  const std::string mode = argv[4];
  Solver M(Params{}, seed);
  M.load(argv[1]), M.buildNeighbors(), M.init();
  Rng rng(seed ^ 0xA5A5A5A5ULL);
  Sol best;
  best.r = readSol(M, argv[5]), best.cost = cost(M, best.r);
  const long long c0 = best.cost;
  const Routes other = argc > 6 ? readSol(M, argv[6]) : Routes{};
  vector<int> all(M.n);
  for (int i = 0; i < M.n; i++) all[i] = i + 1;
  const double avgE = (double)best.cost / (M.n + best.r.size());
  const double Ta = env("TA", 0.5) * avgE, Tb = env("TB", 0.05) * avgE;
  long long its = 0;
  auto toLocal = [](Routes q, const vector<int>& loc) { for (auto& r : q) for (int& c : r) c = loc[c]; return q; };
  if (mode == "penal") {
    best = round_(M, best.r, all, rng, [&](X& s, const vector<int>&) {
      s.pInit();
      Solver::PSol b; s.pSnap(b);
      its = s.penalDist(1.0, Ta, Tb, env("W0", 2), env("ALVO", 0.3), b);
      return b.r;
    });
  } else if (mode == "penal2") {
    best = round_(M, best.r, all, rng, [&](X& s, const vector<int>&) {
      s.pInit();
      Solver::PSol b; s.pSnap(b);
      its = s.penalDist2(Ta, Tb, env("W0", 3), env("W1", 8), env("CYC", 1), env("GROW", 0.1), env("REST", 0), b);
      return b.r;
    });
  } else if (mode == "abre" || mode == "fecha") {
    // H1c: split a route, shorten with K+1 routes in feasible space, close one again with priced lateness, cool.
    // "fecha" skips the split: the given solution already has the extra route.
    const size_t K0 = mode == "abre" ? best.r.size() : best.r.size() - 1;
    const double fOpen = env("ABRE", 0.35), fClose = env("FECHA", 0.8), vr = env("VR", 1.1);
    Sol cur = best, tgt;                 // tgt: best with K0 routes found after a close
    if (mode == "abre") {
      size_t w = 0;
      for (size_t i = 0; i < cur.r.size(); i++) if (cur.r[i].size() > cur.r[w].size()) w = i;
      auto& q = cur.r[w];
      vector<int> tail(q.begin() + q.size() / 2, q.end());
      q.resize(q.size() / 2), cur.r.push_back(tail);
      const double f0 = frac();
      while (frac() < fOpen && !g_stop) {
        const double f = (frac() - f0) / (fOpen - f0), T1 = X::geo(1.2 * avgE, 4.0, f), T2 = X::geo(1.2 * avgE, 4.0, std::min(1.0, f + 0.02));
        cur = round_(M, cur.r, all, rng, [&](X& s, const vector<int>&) { its += s.annealSlice(elapsed() + 0.5, T1, T2, f > 0.7); return s.extractRawRoutes(); });
      }
      cur.cost = cost(M, cur.r);
      fprintf(stderr, "aberta rotas=%zu dist=%lld real=%.1f\n", cur.r.size(), cur.cost, wall());
    }
    while (cur.r.size() > K0 && frac() < fClose && !g_stop)
      cur = round_(M, cur.r, all, rng, [&](X& s, const vector<int>&) {
        s.penalisedFleet(elapsed() + vr * std::max(1.0, (fClose - frac()) * g_len / env("VEZES", 1)), its);
        return s.extractRawRoutes();
      });
    fprintf(stderr, "fechada rotas=%zu dist=%lld real=%.1f\n", cur.r.size(), cur.cost, wall());
    if (cur.r.size() == K0) {
      const double f0 = std::min(0.99, frac());
      tgt = cur;
      while (frac() < 1 && !g_stop) {
        const double f = (frac() - f0) / (1 - f0), T1 = X::geo(env("TC", 0.6) * avgE, 4.0, f), T2 = X::geo(env("TC", 0.6) * avgE, 4.0, std::min(1.0, f + 0.02));
        cur = round_(M, cur.r, all, rng, [&](X& s, const vector<int>&) { its += s.annealSlice(elapsed() + 0.5, T1, T2, f > 0.6); return s.extractRawRoutes(); });
        if (cur.betterThan(tgt)) tgt = cur;
      }
      if (tgt.betterThan(best)) best = tgt;
      fprintf(stderr, "esfriada rotas=%zu dist=%lld\n", tgt.r.size(), tgt.cost);
    }
  } else if (mode == "banco") {
    best = round_(M, best.r, all, rng, [&](X& s, const vector<int>&) {
      its = s.bankAnneal(Ta, Tb, env("L0", 2) * avgE, env("L1", 10) * avgE, env("CYC", 1), (int)env("MAXB", 10), env("GROW", 0.2));
      return s.extractRawRoutes();
    });
  } else if (mode == "memetico") {   // the memetic stage already in the solver (diversify + SREX)
    best = round_(M, best.r, all, rng, [&](X& s, const vector<int>&) {
      its = s.memeticStage(env("VIRT", 1.4) * g_len);
      return s.extractRawRoutes();
    });
  } else if (mode == "srex") {       // children of the two given solutions, educated by annealing
    Sol a = best, b; b.r = other, b.cost = cost(M, other);
    long long ok = 0, tried = 0;
    while (frac() < 1 && !g_stop) {
      const bool sw = rng.below(2);
      const Routes &pa = sw ? b.r : a.r, &pb = sw ? a.r : b.r;
      bool made = false;
      Sol c = round_(M, pa, all, rng, [&](X& s, const vector<int>& loc) {
        const Elite A = s.extractElite();
        s.loadRoutes(toLocal(pb, loc)), s.syncBestFull();
        const Elite B = s.extractElite();
        vector<int> seam;
        tried++;
        if (!s.srexCrossover(A, B, A.used, seam, its)) return s.extractRawRoutes();
        ok++, made = true;
        s.maxRoutes = s.used, s.syncBestFull();
        its += s.annealSlice(elapsed() + 4.0, 0.4 * avgE, 4.0, true);
        return s.extractRawRoutes();
      });
      if (!made || c.r.size() != best.r.size()) continue;
      if (c.cost < best.cost) best = c;
      Sol& worse = a.cost > b.cost ? a : b;
      if (c.cost < worse.cost && c.cost != std::min(a.cost, b.cost)) worse = c;
    }
    fprintf(stderr, "srex %lld de %lld\n", ok, tried);
  } else if (mode == "ruina" || mode == "controle") {
    Sol cur = best;
    while (frac() < 1 && !g_stop) {
      const double T1 = X::geo(Ta, Tb, frac()), T2 = X::geo(Ta, Tb, std::min(1.0, frac() + 0.01));
      cur = round_(M, cur.r, all, rng, [&](X& s, const vector<int>&) {
        // state carries over between rounds as in the solver, hence no restore while hot
        if (mode == "ruina") its += s.bigRuin(elapsed() + 0.8, T1, T2, env("SHARE", 0.6));
        else its += s.annealSlice(elapsed() + 0.8, T1, T2, frac() > 0.6);
        return s.extractRawRoutes();
      });
      if (cur.r.size() == best.r.size() && cur.cost < best.cost) best = cur;
    }
  } else if (mode == "sub") {        // H4: 3-5 routes coupled in space and time solved alone, hard
    long long tried = 0, won = 0;
    while (frac() < 1 && !g_stop) {
      const int R = (int)best.r.size(), k = 3 + rng.below(3);
      vector<int> own(M.n + 1);
      for (int i = 0; i < R; i++) for (int c : best.r[i]) own[c] = i;
      vector<int> pick{(int)rng.below(R)};
      vector<char> in(R, 0); in[pick[0]] = 1;
      while ((int)pick.size() < k) {       // arcs feasible in time from/to the chosen routes vote
        vector<double> v(R, 0);
        for (int i : pick) for (int c : best.r[i])
          for (int h = 0; h < 10; h++) {
            if (h < M.succCnt[c]) v[own[M.succNbr[(size_t)c * M.Kd + h].id]]++;
            if (h < M.predCnt[c]) v[own[M.predNbr[(size_t)c * M.Kd + h].id]]++;
          }
        int b = -1; double bv = -1;
        for (int i = 0; i < R; i++) if (!in[i]) { const double x = v[i] * (0.3 + rng.real()); if (x > bv) bv = x, b = i; }
        in[b] = 1, pick.push_back(b);
      }
      vector<int> ids; Routes sub;
      for (int i : pick) sub.push_back(best.r[i]), ids.insert(ids.end(), best.r[i].begin(), best.r[i].end());
      std::sort(ids.begin(), ids.end());
      Sol o = round_(M, sub, ids, rng, [&](X& s, const vector<int>&) {
        its += s.annealSlice(elapsed() + env("SUBV", 2.0), Ta, 2.0, true);
        return s.extractRawRoutes();
      });
      tried++;
      if (o.r.size() == sub.size() && o.cost < cost(M, sub)) {
        won++;
        for (int i = 0; i < k; i++) best.r[pick[i]] = o.r[i];
        best.cost = cost(M, best.r);
      }
    }
    fprintf(stderr, "sub melhorou %lld de %lld\n", won, tried);
  } else return 2;
  printSol(M, best);
  fprintf(stderr, "FIM %s de=%lld para=%lld ganho=%lld rotas=%zu it=%lld real=%.1f\n", mode.c_str(), c0, best.cost, c0 - best.cost, best.r.size(), its, wall());
}

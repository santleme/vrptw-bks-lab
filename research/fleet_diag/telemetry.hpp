// Telemetria da fase de frota e ramos contrafactuais. Incluído por champion_seq.cpp só com -DFLEET_DIAG.
// Regra: nada aqui consome Rng, chama tick() ou lê elapsed(); só lê g_vns. Assim a busca não muda.
//
// TEL_OUT=arq.jsonl   registros "tentativa" (por desmontagem) e "janela" (a cada n iterações)
// DIAG_DIR=pasta      no primeiro travamento, abre 4 ramos x DIAG_SEEDS sementes com fork() e termina
// DIAG_CORES=0,2      núcleos para os ramos (um ramo por núcleo de cada vez)
// DIAG_BUDGET=30      segundos virtuais por ramo
// TEL_STATES=arq      estados aceitos com até 3 clientes sem lugar (um por conjunto de ausentes)
#pragma once
#include <sched.h>
#include <sys/wait.h>
#include <unistd.h>

#include <map>
#include <unordered_set>

enum TelOp { TO_CHAIN, TO_CAPSWAP, TO_DEEP, TO_SQ1, TO_SQ2, TO_EJECT, TO_N };
static const char* const TEL_OP[TO_N] = {"cadeia", "trocacap", "ejprofunda", "aperto1", "aperto2", "ejecao"};

static const vector<int>* g_fileId = nullptr;  // id do solver mestre -> id do arquivo (a fase de frota usa um subsolver)

struct FleetTel {
  static constexpr double STALL_A = 3000;  // travou: A*n iterações sem corte (e 2x a maior espera que cortou)
  static constexpr int BINS = 7;           // 0 | 1 | 2 | 3-5 | 6-12 | 13-30 | >30
  FILE *f = nullptr, *fs = nullptr;
  std::unordered_set<uint64_t> dumped;
  int n = 0;
  // tentativa
  int att = 0, attRoute = -1, attK = 0, attInit = 0, attMin = 0;
  uint64_t attHash = 0;
  const char* attWhy = "inicio";
  long long attIt = 0, attMinIt = 0, run12 = 0, max12 = 0, le12 = 0, it = 0;
  double attV = 0;
  long long hist[BINS] = {};
  vector<int> attPool;
  bool open = false;
  // corte
  long long cutIt = 0, maxGap = 0;
  // janela
  long long w0 = 0, steps = 0, acc = 0, accPrice = 0, price = 0, enter = 0, leave = 0, again = 0, poolSum = 0;
  long long opTry[TO_N] = {}, opOk[TO_N] = {}, opAcc[TO_N] = {}, opOut[TO_N] = {};
  int stepOk[TO_N] = {};
  vector<int> winAbs, winRoute, prevPool, lastPool, succStart, succCut;
  vector<long long> leaveIt;
  vector<uint32_t> mark;
  uint32_t mk = 0;
  std::unordered_set<uint64_t> seen;
  long long repeats = 0;
  // ramo
  bool child = false, forked = false;
  int branch = 0, seedIdx = 0, chInit = 0, chMin = 1 << 30;
  long long chIt = 0, ch12 = 0, chD0 = 0;
  double chV = 0;

  static double V() { return g_vns * 1e-9; }
  static int bin(int k) { return k <= 2 ? k : k <= 5 ? 3 : k <= 12 ? 4 : k <= 30 ? 5 : 6; }

  template <class S>
  void init(const S& s) {
    n = s.n;
    if (const char* p = getenv("TEL_OUT")) f = fopen(p, "w");
    if (const char* p = getenv("TEL_STATES")) fs = fopen(p, "w");
    winAbs.assign(n + 1, 0), winRoute.assign(n + 2, 0), leaveIt.assign(n + 1, -(1LL << 60));
    mark.assign(n + 1, 0);
    succStart = succCut = succ(s);
  }
  template <class S>
  vector<int> succ(const S& s) const {
    vector<int> v(n + 1, -1);
    for (int c = 1; c <= n; c++)
      if (s.D[c].rt >= 0) v[c] = s.isCust((int)s.D[c].nx) ? (int)s.D[c].nx : 0;
    return v;
  }
  static uint64_t mix(uint64_t x) {
    x ^= x >> 30, x *= 0xbf58476d1ce4e5b9ULL, x ^= x >> 27, x *= 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
  }
  double jaccard(const vector<int>& a, const vector<int>& b) {
    ++mk;
    for (int c : a) mark[c] = mk;
    int in = 0;
    for (int c : b) in += mark[c] == mk;
    const int un = (int)(a.size() + b.size()) - in;
    return un ? (double)in / un : 1.0;
  }

  // ---- tentativas ----
  template <class S>
  void attempt(const S& s, int route, const vector<int>& dropped, bool diversify) {
    close(s, diversify ? "troca" : "corte");
    open = true, att++, attRoute = route, attK = s.bUsed, attInit = attMin = (int)s.absent.size();
    attWhy = att == 1 ? "inicio" : diversify ? "troca" : "corte";
    attHash = 0;
    for (int c : dropped) attHash += mix(c);
    attIt = attMinIt = it, attV = V(), run12 = max12 = le12 = 0;
    std::fill(hist, hist + BINS, 0);
    attPool = s.absent;
    attN = (int)dropped.size();
  }
  int attN = 0;
  template <class S>
  void close(const S& s, const char* why) {
    if (!open || child) return;
    open = false;
    if (!f) return;
    fprintf(f, "{\"tipo\":\"tentativa\",\"id\":%d,\"k\":%d,\"rota\":%d,\"hash\":\"%016llx\",\"clientes\":%d,"
            "\"inicio\":\"%s\",\"fim\":\"%s\",\"it\":%lld,\"v0\":%.3f,\"v1\":%.3f,\"sobra0\":%d,\"min\":%d,"
            "\"it_min\":%lld,\"final\":%d,\"frac12\":%.4f,\"seq12\":%lld,\"hist\":[",
            att, attK, attRoute, (unsigned long long)attHash, attN, attWhy, why, it - attIt, attV, V(), attInit,
            attMin, attMinIt - attIt, (int)s.absent.size(), it > attIt ? (double)le12 / (it - attIt) : 0.0,
            std::max(max12, run12));
    for (int b = 0; b < BINS; b++) fprintf(f, "%s%lld", b ? "," : "", hist[b]);
    fprintf(f, "]}\n");
  }
  template <class S>
  void cut(const S& s) {
    if (child) finish(s, true);
    maxGap = std::max(maxGap, it - cutIt), cutIt = it;
    close(s, "corte");
    succCut = succ(s);
  }

  // ---- por iteração ----
  template <class F>
  bool op(TelOp o, F&& call) {
    const bool ok = call();
    opTry[o]++, opOk[o] += ok, stepOk[o] += ok;
    return ok;
  }
  template <class F>
  bool opOutput(TelOp o, const vector<int>& out, F&& call) {
    const size_t a = out.size();
    const bool ok = op(o, call);
    if (ok) opOut[o] += (long long)(out.size() - a);
    return ok;
  }
  template <class S>
  void dump(const S& s, const vector<int>& pool) {
    uint64_t h = 0;
    for (int c : pool) h += mix(c);
    if (!dumped.insert(h).second) return;
    fprintf(fs, "{\"tent\":%d,\"v\":%.3f,\"fora\":[", att, V());
    for (size_t i = 0; i < pool.size(); i++) fprintf(fs, "%s%d", i ? "," : "", (*g_fileId)[s.orig[pool[i]]]);
    fprintf(fs, "],\"rotas\":[");
    bool r1 = true;
    for (int c = 1; c <= n; c++) {
      if (s.D[c].rt < 0 || s.isCust((int)s.D[c].pv)) continue;
      fprintf(fs, "%s[%d", r1 ? "" : ",", (*g_fileId)[s.orig[c]]), r1 = false;
      for (int v = (int)s.D[c].nx; s.isCust(v); v = (int)s.D[v].nx) fprintf(fs, ",%d", (*g_fileId)[s.orig[v]]);
      fprintf(fs, "]");
    }
    fprintf(fs, "]}\n"), fflush(fs);
  }
  template <class S>
  void step(const S& s, const vector<int>& pool, bool accept, bool byPrice) {
    if (fs && accept && !child && !pool.empty() && pool.size() <= 3) dump(s, pool);
    it++, steps++, acc += accept, price += byPrice, accPrice += accept && byPrice;
    for (int o = 0; o < TO_N; o++) opAcc[o] += accept ? stepOk[o] : 0, stepOk[o] = 0;
    const int k = (int)pool.size();
    poolSum += k, hist[bin(k)]++;
    if (k < attMin) attMin = k, attMinIt = it;
    if (k <= 12) le12++, run12++;
    else max12 = std::max(max12, run12), run12 = 0;
    if (child) {
      chMin = std::min(chMin, k), ch12 += k <= 12;
      return;
    }
    if (accept)
      for (int i = 0; i < s.jrLen; i++) winRoute[s.jrIdx[i]]++;
    // entradas e saídas do conjunto, inclusive as feitas pelos reparos fora da iteração
    ++mk;
    for (int c : prevPool) mark[c] = mk;
    for (int c : pool) {
      winAbs[c]++;
      if (mark[c] == mk) mark[c] = 0;
      else enter++, again += it - leaveIt[c] <= n;
    }
    for (int c : prevPool)
      if (mark[c] == mk) leave++, leaveIt[c] = it;
    prevPool = pool;
  }
  static double entropy(const vector<int>& v, double& top5) {
    double t = 0, h = 0;
    vector<int> x;
    for (int c : v)
      if (c) t += c, x.push_back(c);
    std::sort(x.rbegin(), x.rend());
    top5 = 0;
    for (size_t i = 0; i < x.size(); i++) h -= x[i] / t * std::log(x[i] / t), top5 += i < 5 ? x[i] / t : 0;
    return h;
  }
  static double q(vector<int>& v, double p) {
    if (v.empty()) return 0;
    const size_t k = (size_t)(p * (v.size() - 1));
    std::nth_element(v.begin(), v.begin() + k, v.end());
    return v[k];
  }
  // Por que cada cliente sem lugar não entra em nenhum arco (até 40 clientes).
  template <class S>
  void rejects(const S& s, int out[5]) const {
    for (size_t i = 0; i < s.absent.size() && i < 40; i++) {
      const int c = s.absent[i], qc = s.TW[c].q;
      bool tw = false, cap = false, both = false;
      for (int r : s.activeR) {
        const bool room = s.Rload[r] + qc <= s.Q;
        cap |= room;
        for (int a = s.S(r); a != s.T(r) && !both; a = (int)s.D[a].nx) {
          const int b = (int)s.D[a].nx, arr = s.D[a].Dep + s.dist(a, c);
          if (arr > s.TW[c].l) break;  // desigualdade triangular (a menos do arredondamento)
          if (std::max(arr, (int)s.TW[c].e) + s.TW[c].s + s.dist(c, b) <= s.D[b].L) tw = true, both |= room;
        }
      }
      out[both ? 0 : !tw && !cap ? 4 : !tw ? 2 : !cap ? 1 : 3]++;
    }
  }
  template <class S>
  void window(const S& s) {
    if (child || !f || steps < n) return;
    double topA, topR;
    const double hA = entropy(winAbs, topA), hR = entropy(winRoute, topR);
    int nr = 0;
    for (int c : winRoute) nr += c > 0;
    const vector<int> cur = succ(s);
    int e = 0, e0 = 0, e1 = 0;
    uint64_t h = 0;
    for (int c = 1; c <= n; c++) {
      if (cur[c] < 0) continue;
      e++, e0 += cur[c] == succStart[c], e1 += cur[c] == succCut[c];
      h += mix((uint64_t)c * (n + 1) + cur[c]);
    }
    const bool rep = !seen.insert(h).second;
    repeats += rep;
    vector<int> ts, cs;
    for (int c = 1; c <= n; c++)
      if (s.D[c].rt >= 0) ts.push_back(s.D[c].L - (s.D[c].Dep - s.TW[c].s));
    for (int r : s.activeR) cs.push_back(s.Q - s.Rload[r]);
    int rej[5] = {};
    rejects(s, rej);
    fprintf(f, "{\"tipo\":\"janela\",\"v\":%.3f,\"it\":%lld,\"desde_corte\":%lld,\"tent\":%d,\"k\":%d,\"dist\":%lld,"
            "\"sobra\":%d,\"sobra_media\":%.2f,\"jac_ant\":%.3f,\"jac_ini\":%.3f,\"ent_aus\":%.3f,\"top5_aus\":%.3f,"
            "\"entra\":%lld,\"sai\":%lld,\"volta\":%lld,\"aceita\":%.4f,\"preco\":%.4f,\"aceita_preco\":%.4f,"
            "\"ent_rotas\":%.3f,\"frac_rotas\":%.3f,\"ig_inicio\":%.3f,\"ig_corte\":%.3f,\"repetida\":%d,"
            "\"folga_t50\":%.0f,\"folga_t90\":%.0f,\"folga_c50\":%.0f,\"folga_c90\":%.0f,"
            "\"rej\":{\"cabe\":%d,\"capacidade\":%d,\"janela\":%d,\"conflito\":%d,\"ambas\":%d},\"op\":{",
            V(), it, it - cutIt, att, s.bUsed, s.total, (int)s.absent.size(), (double)poolSum / steps,
            jaccard(lastPool, s.absent), jaccard(attPool, s.absent), hA / std::log((double)n), topA, enter, leave,
            again, (double)acc / steps, (double)price / steps, price ? (double)accPrice / price : 0.0,
            hR / std::log(std::max(2.0, (double)s.used)), (double)nr / std::max(1, s.used), (double)e0 / std::max(1, e),
            (double)e1 / std::max(1, e), rep, q(ts, .5), q(ts, .9), q(cs, .5), q(cs, .9), rej[0], rej[1], rej[2],
            rej[3], rej[4]);
    for (int o = 0; o < TO_N; o++)
      fprintf(f, "%s\"%s\":[%lld,%lld,%lld,%lld]", o ? "," : "", TEL_OP[o], opTry[o], opOk[o], opAcc[o], opOut[o]);
    fprintf(f, "}}\n");
    lastPool = s.absent;
    std::fill(winAbs.begin(), winAbs.end(), 0), std::fill(winRoute.begin(), winRoute.end(), 0);
    steps = acc = accPrice = price = enter = leave = again = poolSum = 0;
    for (int o = 0; o < TO_N; o++) opTry[o] = opOk[o] = opAcc[o] = opOut[o] = 0;
  }

  // ---- ramos ----
  bool stalled() const { return !child && !forked && it - cutIt >= std::max((long long)(STALL_A * n), 2 * maxGap); }

  // Devolve true no processo-ramo. O pai espera todos e termina.
  template <class S>
  bool fork4(const S& s) {
    const char* dir = getenv("DIAG_DIR");
    if (!dir || !stalled()) return false;
    forked = true;
    close(s, "travou");
    if (f) {
      fprintf(f, "{\"tipo\":\"travou\",\"v\":%.3f,\"it\":%lld,\"desde_corte\":%lld,\"maior_espera\":%lld,\"k\":%d,"
              "\"sobra\":%d,\"tent\":%d}\n", V(), it, it - cutIt, maxGap, s.bUsed, (int)s.absent.size(), att);
      fclose(f), f = nullptr;
    }
    vector<int> cores;
    std::string list = getenv("DIAG_CORES") ? getenv("DIAG_CORES") : "0";
    for (size_t i = 0; i < list.size();) {
      cores.push_back(atoi(list.c_str() + i));
      i = list.find(',', i);
      if (i == std::string::npos) break;
      i++;
    }
    const int seeds = getenv("DIAG_SEEDS") ? atoi(getenv("DIAG_SEEDS")) : 8;
    std::map<pid_t, int> busy;
    fflush(stdout), fflush(stderr);
    auto reap = [&] {
      int st;
      const pid_t p = wait(&st);
      if (!WIFEXITED(st) || WEXITSTATUS(st)) fprintf(stderr, "ramo falhou: status %d\n", st);
      cores.push_back(busy[p]), busy.erase(p);
    };
    for (int j = 0; j < 4 * seeds; j++) {
      if (cores.empty()) reap();
      const int core = cores.back();
      cores.pop_back();
      const pid_t p = fork();
      if (p == 0) {
        cpu_set_t cs;
        CPU_ZERO(&cs);
        CPU_SET(core, &cs);
        sched_setaffinity(0, sizeof cs, &cs);
        alarm(600);
        g_wallEnd = 1e300;
        child = true, seedIdx = j / 4, branch = j % 4, chIt = it, chV = V();
        return true;
      }
      busy[p] = core;
    }
    while (!busy.empty()) reap();
    _exit(0);
  }
  template <class S>
  void start(const S& s) {  // depois da intervenção
    chInit = (int)s.absent.size(), chMin = std::min(chMin, chInit), chD0 = s.total, chIt = it;
  }
  template <class S>
  [[noreturn]] void finish(const S& s, bool ok) {
    const std::string dir = getenv("DIAG_DIR");
    char name[32];
    snprintf(name, sizeof name, "/%c%d", 'A' + branch, seedIdx);
    if (ok) {
      FILE* g = fopen((dir + name + ".sol").c_str(), "w");
      int k = 1;
      for (auto& r : s.extractRawRoutes()) {
        fprintf(g, "Route #%d:", k++);
        for (int c : r) fprintf(g, " %d", s.orig[c]);
        fprintf(g, "\n");
      }
      fprintf(g, "Cost: %lld\n", s.total);
      fclose(g);
    }
    FILE* g = fopen((dir + name + ".json").c_str(), "w");
    fprintf(g, "{\"ramo\":\"%c\",\"semente\":%d,\"cortou\":%d,\"k\":%d,\"v\":%.3f,\"it\":%lld,\"sobra0\":%d,"
            "\"min\":%d,\"final\":%d,\"frac12\":%.4f,\"dist0\":%lld,\"dist\":%lld}\n",
            'A' + branch, seedIdx, ok, s.used, V() - chV, it - chIt, chInit, ok ? 0 : chMin, (int)s.absent.size(),
            it > chIt ? (double)ch12 / (it - chIt) : 0.0, chD0, s.total);
    fclose(g);
    _exit(0);
  }
};

// champion_seq.cpp: sequential, reproducible version of champion_par_v3.cpp for the CVRPLib rules.
//
// Usage: solver instance.vrp seconds seed
//
// One thread. The trajectory depends only on (instance, seconds, seed): the search runs on a
// virtual clock of counted work and the real clock only stops it (see elapsed()).
//   Phase 1: reduce the fleet.
//   Phase 2: one long annealing of the distance.
//   Phase 3: shorter reheats from the best solution until the real time is over.
// PACE is the share of the limit planned for phases 1 and 2, in virtual seconds. A machine
// slower than 1/PACE times the calibration one is stopped before Phase 2 has cooled.
// Solutions go to stdout after phases 1 and 2 and at the end; the last one is the best.
#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__)
#include <immintrin.h>
#endif

using std::vector;

static volatile std::sig_atomic_t g_stop = 0;
static void on_term(int) { g_stop = 1; }
static std::chrono::steady_clock::time_point T0;
static double g_wallEnd = 1e300;
static inline double wall() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - T0).count();
}

// Virtual clock. Every search decision reads elapsed(), which advances with counted work, never
// with real time, so (instance, limit, seed) fixes the trajectory on any machine. The real clock
// can only raise g_stop. Costs are nominal ns per operation, fitted on a Ryzen 7 7700X.
enum Op { OP_RUIN, OP_RECREATE, OP_INSERT, OP_EXACT, OP_LEAN, OP_NODE, OP_EJECT, OP_EJDEEP, OP_SQ1, OP_SQ2, OP_CHAIN, OP_DISTCH, OP_TABU, OP_PACK, OP_LOAD, OP_COPY, OP_CAPSW, OP_OVER, OP_DROP, OP_PSTEP, OP_N };
static constexpr int64_t OP_NS[OP_N] = {432, 100, 128, 158, 306, 1555, 1716, 4782, 300, 900, 7204, 4781, 31538, 75, 74, 5, 2613, 432, 2, 4500};
static int64_t g_vns = 0;
static inline void tick(Op o, int64_t k = 1) { g_vns += k * OP_NS[o]; }
static inline double elapsed() {
  g_vns += 100;  // time always moves, so every budgeted loop ends
  if (!g_stop && wall() >= g_wallEnd) g_stop = 1;
  if (g_stop) g_vns += 50000000;  // unwind: nested budgets run out at once
  return g_vns * 1e-9;
}

static constexpr uint16_t NONE = 0xFFFFu;
static constexpr int INF_SCORE = 1000000000;

struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed)
      : s(seed * 0x9E3779B97F4A7C15ULL + 0x2545F4914F6CDD1DULL) {
    for (int i = 0; i < 8; i++) next();
  }
  inline uint64_t next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return s;
  }
  inline int below(int n) { return (int)(((next() >> 32) * (uint64_t)n) >> 32); }
  inline double real() { return (next() >> 11) * (1.0 / 9007199254740992.0); }
};

struct RawNode {
  int x, y, e, l, s, q;
};

struct alignas(4) XY16 {
  int16_t x, y;
};

struct alignas(16) StaticNode {
  int32_t e, l, s, q;
};

struct alignas(16) Dyn {
  int32_t Dep;   // earliest departure time = E + s
  int32_t L;     // latest service start time
  int16_t rt;    // route id (-1 if absent)
  uint16_t dn;   // distance to nx
  uint16_t nx;   // next node index (NONE if tail)
  uint16_t pv;   // prev node index (NONE if head)
};
static_assert(sizeof(Dyn) == 16, "Dyn must be 16 bytes");

struct alignas(32) PDyn {
  int32_t DepF;   // earliest clamped departure = Ef + s
  int32_t Lb;     // latest clamped service start
  int32_t TWf;    // forward accumulated time-warp up to this node
  int32_t TWb;    // backward accumulated time-warp from this node to T(r)
  int32_t prefQ;  // prefix demand load up to this node
  int16_t rt;     // route id (-1 if absent)
  uint16_t dn;    // distance to nx
  uint16_t nx;    // next node index (NONE if tail)
  uint16_t pv;    // prev node index (NONE if head)
};
static_assert(sizeof(PDyn) == 32, "PDyn must be 32 bytes");

struct alignas(16) PRt {
  int32_t load, cnt, capV, twV;
};

struct Nbr {
  uint16_t id, d;
};

struct EjectMove {
  int r, a, u;     // insert c after a on route r, eject u (u != a)
  int ac, cb;      // exact distances dist(a, c) and dist(c, b_after_remove)
  int delta;       // exact distance delta on route r
  int score;       // ranking key (lower is better)
};

// Exact EUC_2D rounding: floor(sqrt(sq) + 0.5), mathematically identical to
// harness/verify.py isqrt formula for all integer sq <= 2^50 (dist <= 3.3e7).
static inline int exactSqrt(int64_t sq) {
#if defined(__SSE2__)
  __m128d v = _mm_cvtsi64_sd(_mm_setzero_pd(), sq);
  return _mm_cvtsd_si32(_mm_sqrt_sd(v, v));
#else
  return (int)(std::sqrt((double)sq) + 0.5);
#endif
}

// Guaranteed mathematical lower bound <= floor(sqrt(dx^2 + dy^2) + 0.5)
static inline int distLB_dxy(int dx, int dy) {
  int ax = dx < 0 ? -dx : dx;
  int ay = dy < 0 ? -dy : dy;
  int mx = ax > ay ? ax : ay;
  int mn = ax > ay ? ay : ax;
  int oct = (57 * (2 * mx + mn)) >> 7;
  return mx > oct ? mx : oct;
}

// Shares chosen by ablation on instances outside the final comparison set.
static constexpr double P1_GES = 0.12;  // Phase-1 steps in focused ejection-chain mode (|absent| <= 8)
static constexpr double P1_OV = 0.12;   // Phase-1 ruins using coupled overlapping-route ruin

// Capacity packing (capPack)
static constexpr double CP_LAM = 1.0;   // energy per average customer distance (bTotal / n)
static constexpr double CP_MU = 0.1;    // energy per unit of absent demand
static constexpr double CP_T = 0.5;     // start temperature of each cooling cycle
static constexpr double CP_CYC = 2.0;   // cooling cycle, s
static constexpr double CP_CAP = 1.5;   // gaps larger than CP_CAP * avgQ earn nothing extra
static constexpr double CP_PAT = 1.0;   // minimum patience without a 10% drop in absent demand, s
static constexpr double CP_FR = 0.03;   // runs only if total slack < CP_FR * avgQ * routes
static constexpr double CP_WAIT = 1.0;  // seconds a route must resist before the first call
static constexpr double CP_REST = 1.0;  // rest after a failed call, in multiples of its duration
static constexpr int CP_QM = 2;          // gap cap in units of the largest absent demand
static constexpr int CP_KN = 40;        // neighbors scanned per exchange

// Phase-1 guided acceptance: cost = distance + price of the absent customers (in average edges)
static constexpr uint32_t EJ_CNT = 40;         // absence count from which ejection slots are cached
static constexpr int NOINS_MAX = 12;        // changed routes re-examined per failing customer
static constexpr double P1_PRICE = 3.0;    // price of one absent customer
static constexpr double P1_CNT = 100.0;    // absence count that adds one more unit of price
static constexpr double P1_TEMP = 0.3;     // acceptance temperature
// Penalised fleet search: price of one time unit of lateness and temperature in mean arcs, both
// moved geometrically over each of PF_CYC reheats
#ifndef PF_KR  // a kick removes up to PF_KR strings of up to PF_KL customers
#define PF_KR 4
#define PF_KL 10
#endif
#ifndef PF_DW  // weight of the distance in the penalised cost
#define PF_DW 1.0
#endif
#ifndef PF_GROW  // guided price: customers of a late route get dearer every PF_EVERY steps, then decay
#define PF_GROW 0.1
#endif
#ifndef PF_DECAY
#define PF_DECAY 0.98
#endif
#ifndef PF_EVERY
#define PF_EVERY 1000
#endif
#ifndef PF_FOCUS  // share of kicks aimed at one route holding at least half of the lateness
#define PF_FOCUS 0.5
#endif
#ifndef PF_HEAD  // customers with fewer feasible predecessors than this also try every route start
#define PF_HEAD 0
#endif
#ifndef DIST_BANK  // stuck distance search: alternate bank annealing with the reheats of Phase 3
#define DIST_BANK 1
#endif
#ifndef T_SCALE  // scale temperature thresholds by avgEdge instead of clamping at 95/4/25/35
#define T_SCALE 1
#endif
#ifndef MEM_STACK  // run memeticStage (diverse elite pool + SREX) when viable and bank both stall
#define MEM_STACK 1
#endif
#ifndef BANK_MAX  // most customers left out
#define BANK_MAX 10
#endif
#ifndef PF_QUIT  // share of the time after which a target still far from feasible is dropped
#define PF_QUIT 0.20
#endif
#ifndef PF_IMP  // extra price, in multiples of its lateness, of an arc that no route can use in time
#define PF_IMP 0
#endif
#ifndef PF_NEAR  // with at most this much lateness, 9 of 10 kicks start on a late route instead of 5
#define PF_NEAR 0
#endif
#ifndef PF_SELF  // control: a child is its own parent, so only the restarts and the repair remain
#define PF_SELF 0
#endif
#ifndef PF_SREX  // recombine PF_POOL solutions, built in the PF_PAR share of the time; PF_EDU repair steps a child
#define PF_SREX 0
#define PF_POOL 4
#define PF_PAR 0.4
#define PF_EDU 1500
#define PF_TE 0.3
#endif
#ifndef PF_GAIN
#define PF_GAIN 1
#endif
#ifndef PF_CYC
#define PF_CYC 1
#endif
#ifndef PF_W0
#define PF_W0 3.0
#endif
#ifndef PF_W1
#define PF_W1 8.0
#endif
#ifndef PF_T0
#define PF_T0 0.6
#endif
#ifndef PF_T1
#define PF_T1 0.15
#endif
static constexpr double P1_EASY = 1.0;     // steps after a drop, in units of n, before it applies
// Compression bursts restart from the best solution, so they only pay when the pool has blown up;
// with few customers left the guided search itself is closer to a solution.
static constexpr int P1_BURST_ABS = 12;
// Repairs with a wall-clock budget (triggers A and C) when capacity is not tight: off, on slow CPUs
// they took 30-60% of Phase 1 and gained less than the plain steps they displaced
static constexpr bool P1_TIMED_REPAIR = false;

struct Params {
  double cbar = 10, lmax = 10, blink = 0.01, split = 0.75, beta = 0.1;
  double fleet = 0.52, aseed = 0.55;
  int knn = 80, dirk = 36, gran = 50, elen = 6, lsk = 8, seg = 3;
  double fcbar = 14, fblink = 0.005, flmax = 28;
  double wr = 4, wq = 4, wfar = 2, wclose = 1, we = 2, wl = 2, ww = 2;
};

struct Stats {
  long long ejFleetD1 = 0, ejFleetD2 = 0, ejFleetD3 = 0;
  long long ejNonAdjCap = 0, ejCascadeClose = 0;
  long long ejDistD1 = 0, ejDistD2 = 0, ejDistD3 = 0, ejDistCyc = 0;
  long long ejDistDrop = 0;
  long long ejRepairOk = 0;
  long long srexTried = 0, srexOk = 0, srexBeatPar = 0, srexNewBest = 0;
};

// Compact Elite Individual for Small Diverse Elite Pool + SREX
struct Elite {
  long long cost = (1LL << 60);
  int used = INT32_MAX;
  vector<vector<int>> routes;  // internal customer IDs 1..n
  vector<int> nx;              // n+1: directed successor (0 if depot)
  vector<int> pv;              // n+1: directed predecessor (0 if depot)
  vector<int> rtOf;            // n+1: route index 0..used-1
  vector<float> rx, ry;        // route barycenters (shifted XY16 coords)
  vector<int> rCost;           // exact distance cost per route
  vector<float> angle;         // polar angle of barycenter around customer centroid
};

struct ElitePool {
  int maxSize = 6;
  int nEliteProtected = 2;
  vector<Elite> pool;

  static double edgeDist(const Elite& a, const Elite& b, int n) {
    int same = 0;
    for (int c = 1; c <= n; c++)
      if (a.nx[c] == b.nx[c]) same++;
    return 1.0 - (double)same / std::max(1, n);
  }

  void clear() { pool.clear(); }
  int size() const { return (int)pool.size(); }

  int bestIdx() const {
    int bi = 0;
    for (int i = 1; i < (int)pool.size(); i++) {
      if (pool[i].used < pool[bi].used ||
          (pool[i].used == pool[bi].used && pool[i].cost < pool[bi].cost))
        bi = i;
    }
    return bi;
  }

  vector<double> biasedFitness(int n) const {
    int P = (int)pool.size();
    vector<double> bf(P, 0.0);
    if (P <= 1) return bf;

    vector<int> ord(P);
    for (int i = 0; i < P; i++) ord[i] = i;
    std::sort(ord.begin(), ord.end(), [&](int i, int j) {
      if (pool[i].used != pool[j].used) return pool[i].used < pool[j].used;
      return pool[i].cost < pool[j].cost;
    });
    vector<int> cRank(P);
    for (int r = 0; r < P; r++) cRank[ord[r]] = r;

    int nClose = std::min(2, P - 1);
    vector<double> div(P, 0.0), dists;
    dists.reserve(P);
    for (int i = 0; i < P; i++) {
      dists.clear();
      for (int j = 0; j < P; j++)
        if (i != j) dists.push_back(edgeDist(pool[i], pool[j], n));
      std::sort(dists.begin(), dists.end());
      double s = 0;
      for (int k = 0; k < nClose; k++) s += dists[k];
      div[i] = s / nClose;
    }
    std::sort(ord.begin(), ord.end(), [&](int i, int j) { return div[i] > div[j]; });
    vector<int> dRank(P);
    for (int r = 0; r < P; r++) dRank[ord[r]] = r;

    double wDiv = 1.0 - (double)std::min(nEliteProtected, P) / (double)P;
    for (int i = 0; i < P; i++) bf[i] = (double)cRank[i] + wDiv * (double)dRank[i];
    return bf;
  }

  int add(Elite cand, int n, double cloneThr) {
    if (!pool.empty()) {
      int bi = bestIdx();
      if (cand.used < pool[bi].used) {
        pool.clear();
        pool.push_back(std::move(cand));
        return 2;
      }
      if (cand.used > pool[bi].used) return 0;
    }

    bool isNewBest = pool.empty() || cand.cost < pool[bestIdx()].cost;

    int closest = -1;
    double minD = 1e9;
    for (int i = 0; i < (int)pool.size(); i++) {
      double d = edgeDist(cand, pool[i], n);
      if (d < minD) minD = d, closest = i;
    }

    if (closest >= 0 && minD < cloneThr) {
      if (cand.cost < pool[closest].cost) {
        pool[closest] = std::move(cand);
        return isNewBest ? 2 : 1;
      }
      return 0;
    }

    pool.push_back(std::move(cand));
    if ((int)pool.size() > maxSize) {
      int bi = bestIdx();
      auto bf = biasedFitness(n);
      int worst = -1;
      double worstBf = -1e9;
      for (int i = 0; i < (int)pool.size(); i++) {
        if (i == bi) continue;
        if (bf[i] > worstBf) worstBf = bf[i], worst = i;
      }
      bool droppedSelf = (worst == (int)pool.size() - 1);
      if (worst >= 0) pool.erase(pool.begin() + worst);
      if (droppedSelf) return 0;
    }
    return isNewBest ? 2 : 1;
  }

  double avgDiversity(int n) const {
    int P = (int)pool.size();
    if (P < 2) return 0.0;
    double sum = 0;
    int cnt = 0;
    for (int i = 0; i < P; i++)
      for (int j = i + 1; j < P; j++) sum += edgeDist(pool[i], pool[j], n), cnt++;
    return cnt ? sum / cnt : 0.0;
  }

  int selectParent(const vector<double>& bf, Rng& rng, int forbid = -1) const {
    int P = (int)pool.size();
    if (P <= 1) return 0;
    auto pick = [&]() {
      int x = rng.below(P);
      if (x == forbid) x = (x + 1 + rng.below(P - 1)) % P;
      return x;
    };
    int a = pick(), b = pick();
    return bf[a] <= bf[b] ? a : b;
  }
};

// Diagnóstico da fase de frota (research/fleet_diag). Sem -DFLEET_DIAG estas macros somem.
#ifdef FLEET_DIAG
#include "../../research/fleet_diag/telemetry.hpp"
#define DIAG(...) __VA_ARGS__
#define TEL(id, call) tel.op(id, [&] { return call; })
#define TELX(id, call) tel.opOutput(id, outBuf, [&] { return call; })
#else
#define DIAG(...)
#define TEL(id, call) call
#define TELX(id, call) call
#endif

struct Solver {
  int n = 0, Q = 0, H = 0, K = 0, Kd = 0;
  int e0 = 0;
  int minQ = INT32_MAX, maxQ = 0, halfMinQ = 0;
  double avgQ = 1.0;
  int maxCoordSpan = 0;
  long long sumQ = 0;
  float centX = 0.0f, centY = 0.0f;
  Params P;
  Rng rng;
  Stats st;

  // SoA static arrays
  vector<XY16> XY;
  vector<StaticNode> TW;
  vector<int> depotDist;
  vector<uint8_t> angBin;
  int nearDepotThresh = 0;
  vector<int> orig;

  // Compact 16-byte dynamic node state + SoA route load/cnt
  vector<Dyn> D;
  vector<int32_t> Rload, Rcnt;

  // Route versions: Rver[r] identifies the exact content of route r (rollback restores it), so
  // results that depend only on (customer, route content) can be cached in Phase 1.
  vector<uint32_t> Rver;
  vector<uint32_t> jrVer;
  uint32_t verCtr = 0;
  struct Rows {  // zeroed lazily by the OS: only customers that fail get resident pages
    uint32_t* p = nullptr;
    ~Rows() { std::free(p); }
    Rows() = default;
    Rows(const Rows&) = delete;
    Rows& operator=(const Rows&) = delete;
  };
  int noW = 0;               // route ids covered by noIns (0 = caches off)
  Rows noIns;                // noIns[c * noW + r] == Rver[r]: c has no feasible position in r
  vector<uint8_t> insFail;   // c failed its last complete insertion search
  struct alignas(16) EjSlot {  // positions of one neighbor's route where c fits after ejecting k
    uint32_t ver;
    uint16_t a[3];
    uint8_t k[3];
  };
  static constexpr int EJ_Z = 40;
  vector<EjSlot> ejCache;    // (n + 1) * EJ_Z

  vector<Nbr> nbr;      // undirected spatio-temporal neighbors (n+1) * K
  vector<Nbr> predNbr;  // statically feasible predecessors u -> c, (n+1) * Kd
  vector<Nbr> succNbr;  // statically feasible successors c -> v, (n+1) * Kd
  vector<int> predCnt, succCnt;
  // Master only: twice as long lists, from which sub-instances filter theirs in O(n)
  vector<Nbr> wNbr, wPred, wSucc;
  vector<int> wNbrCnt, wPredCnt, wSuccCnt;
  int wK = 0, wKd = 0;

  // Compact active/free route pools
  vector<int> freeR, fpos;
  vector<int> activeR, apos;
  int nextRouteId = 0;

  vector<int> absent;
  long long total = 0;
  int used = 0, maxRoutes = 0;

  // Zero-allocation SoA journal for O(touched) rollback & commit
  vector<uint32_t> stamp, rstamp, ruined;
  uint32_t epoch = 1;
  vector<int32_t> jnIdx;
  vector<Dyn> jnVal;
  int jnLen = 0;
  vector<int32_t> jrIdx, jrLoad, jrCnt;
  int jrLen = 0;
  vector<std::pair<int, int>> jf;  // (2, r) new id | (1, r) freeAdd | (-p-1, r) freeDel
  vector<std::pair<int, int>> ja;  // (1, r) activeAdd | (-p-1, r) activeDel
  long long oTotal = 0;
  int oUsed = 0;

  // Separate node & route dirty tracking for O(modified) saveBest / restoreBest
  vector<uint8_t> dirtyFlag, dirtyRFlag;
  vector<int32_t> dirty, dirtyR;
  int dirtyLen = 0, dirtyRLen = 0;
  vector<Dyn> bD;
  vector<int32_t> bRload, bRcnt;
  vector<int> bFree, bActive;
  int bNextRouteId = 0;
  long long bTotal = 0;
  int bUsed = 0;

  // Blink state
  int blinkLeft = 0;
  double blinkDen = 1;

  // Fleet-phase & Phase-2 flags
  bool fleetMode = false;
  bool capTight = false;
  bool capUltraTight = false;
  bool tightCapP2 = false;
  bool allowDepotEnds = false;
  bool checkDepotEnds = false;
  uint32_t depotRecCtr = 0;
  uint32_t depHeadMask = 0, depTailMask = 0;
  vector<uint32_t> depHeadBin[32], depTailBin[32];
  int packW = 1;
  const vector<uint32_t>* absW = nullptr;

  // Optional ruin-seeding guidance (seam-focused SREX education / anti-elite diversification)
  const vector<int>* focusSeeds = nullptr;
  double focusProb = 0.0;
  const vector<int>* avoidNx = nullptr;
  double avoidProb = 0.0;

  // Overlapping-route coupled ruin scratch (O(touched), zero full clears)
  vector<uint32_t> ovRtStamp, ovNodeStamp;
  vector<float> ovRtScore, ovBestHitW;
  vector<int> ovRtAnchor, ovRtList;
  uint32_t ovEpoch = 1;

  // Ejection chain scratch
  vector<uint32_t> ejRtSeen;
  uint32_t ejEpoch = 1;

  // Reusable pre-allocated scratch buffers (zero heap allocations in search loops)
  vector<int> order, still, outBuf, vndQ, oldAbsBuf;
  vector<uint8_t> inVndQ;
  vector<uint64_t> sortKeys;
  vector<std::pair<double, int>> fkeys;

  // Best insertion result (also caches exact ac, cb to avoid recomputing in insertAfterKnown)
  int bestAfter = -1;
  int bestScore = INF_SCORE;
  int bestAc = 0;
  int bestCb = 0;

  // ---- Adaptive-Penalty Infeasible Squeeze Engine Buffers (untouched in Phase 2 hot loop) ----
  vector<PDyn> PD;
  vector<PRt> PR;
  vector<int> pActiveR, pInfeasR, pIpos, pTabu, pRouteTabu, pSeq;
  vector<uint8_t> pSeenCust, pUsedR;
  int pTotCapV = 0, pTotTwV = 0;
  // Undo log and work queue of the penalised fleet search
  struct PUndo { int r; long long dist; vector<int> seq; double late; };
  vector<PUndo> pUndo;
  int pUndoLen = 0;
  bool pLog = false;
  vector<int> pSaved, pPos, pQueue, pVer, pTested;
  int pClock = 0;
  vector<double> pC, pPre;  // guided weight of a customer, and its running sum along the route
  double pSumOf(int r) const { return pPre[T(r)]; }
  double pLam(double sum) const { return 1.0 + sum; }  // price multiplier of a route
  double pLate(int r) const { return PR[r].twV ? pLam(pSumOf(r)) * PR[r].twV : 0.0; }
  vector<uint8_t> pInQ;

  explicit Solver(Params p, uint64_t seed) : P(p), rng(seed) {}

  inline int S(int r) const { return n + 1 + 2 * r; }
  inline int T(int r) const { return n + 2 + 2 * r; }
  inline bool isCust(int i) const { return (uint32_t)(i - 1) < (uint32_t)n; }

  inline int64_t sqdist(int a, int b) const {
    int64_t dx = (int64_t)XY[a].x - (int64_t)XY[b].x;
    int64_t dy = (int64_t)XY[a].y - (int64_t)XY[b].y;
    return dx * dx + dy * dy;
  }

  inline int dist(int a, int b) const { return exactSqrt(sqdist(a, b)); }

  inline int pDist(int a, int b) const {
    if (isCust(a)) return isCust(b) ? dist(a, b) : depotDist[a];
    return isCust(b) ? depotDist[b] : 0;
  }

  inline int distLB(int a, int b) const {
    return distLB_dxy((int)XY[a].x - (int)XY[b].x, (int)XY[a].y - (int)XY[b].y);
  }

  static uint64_t hilbert(uint32_t x, uint32_t y) {
    uint64_t d = 0;
    for (uint32_t s = 1u << 15; s; s >>= 1) {
      uint32_t rx = (x & s) > 0, ry = (y & s) > 0;
      d += (uint64_t)s * s * ((3 * rx) ^ ry);
      if (!ry) {
        if (rx) x = s - 1 - x, y = s - 1 - y;
        std::swap(x, y);
      }
    }
    return d;
  }

  void load(const char* path) {
    FILE* f = std::fopen(path, "rb");
    if (!f) {
      fprintf(stderr, "erro: nao abriu %s\n", path);
      exit(2);
    }
    std::fseek(f, 0, SEEK_END);
    long fsz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::string buf((size_t)std::max(0L, fsz), '\0');
    if (fsz > 0) {
      size_t rd = std::fread(&buf[0], 1, (size_t)fsz, f);
      buf.resize(rd);
    }
    std::fclose(f);

    const char* p = buf.c_str();
    const char* end = p + buf.size();
    auto skipWs = [&] {
      while (p < end && (*p == ' ' || *p == '\t' || *p == '\r')) p++;
    };
    auto readInt = [&]() -> int {
      skipWs();
      int sign = 1;
      if (p < end && *p == '-') {
        sign = -1;
        p++;
      }
      int v = 0;
      while (p < end && (unsigned)(*p - '0') < 10u) {
        v = v * 10 + (*p - '0');
        p++;
      }
      return sign * v;
    };

    int dim = 0;
    int sec = 0;  // 1=COORD, 2=DEMAND, 3=SERVICE, 4=TW
    vector<RawNode> raw;

    while (p < end) {
      while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
      if (p >= end) break;
      const char* lineStart = p;
      const char* lineEnd = (const char*)std::memchr(p, '\n', (size_t)(end - p));
      if (!lineEnd) lineEnd = end;

      if ((unsigned)(*p - '0') < 10u && sec != 0) {
        int i = readInt() - 1;
        if (i >= 0 && i < dim) {
          if (sec == 1) {
            raw[i].x = readInt();
            raw[i].y = readInt();
          } else if (sec == 2) {
            raw[i].q = readInt();
          } else if (sec == 3) {
            raw[i].s = readInt();
          } else if (sec == 4) {
            raw[i].e = readInt();
            raw[i].l = readInt();
          }
        }
      } else {
        size_t len = (size_t)(lineEnd - lineStart);
        if (len >= 9 && std::memcmp(lineStart, "DIMENSION", 9) == 0) {
          const char* col = (const char*)std::memchr(lineStart, ':', len);
          if (col) {
            p = col + 1;
            dim = readInt();
            raw.assign(dim, RawNode{0, 0, 0, 0, 0, 0});
          }
        } else if (len >= 8 && std::memcmp(lineStart, "CAPACITY", 8) == 0) {
          const char* col = (const char*)std::memchr(lineStart, ':', len);
          if (col) {
            p = col + 1;
            Q = readInt();
          }
        } else if (len >= 18 && std::memcmp(lineStart, "NODE_COORD_SECTION", 18) == 0) {
          sec = 1;
        } else if (len >= 14 && std::memcmp(lineStart, "DEMAND_SECTION", 14) == 0) {
          sec = 2;
        } else if (len >= 20 && std::memcmp(lineStart, "SERVICE_TIME_SECTION", 20) == 0) {
          sec = 3;
        } else if (len >= 19 && std::memcmp(lineStart, "TIME_WINDOW_SECTION", 19) == 0) {
          sec = 4;
        } else if (std::memchr(lineStart, '_', len) != nullptr) {
          sec = 0;
        }
      }
      p = lineEnd + (lineEnd < end ? 1 : 0);
    }

    n = dim - 1;
    if (n <= 0 || 3 * n + 1 >= (int)NONE) {
      fprintf(stderr, "erro: dimensao fora do limite uint16 (%d)\n", dim);
      exit(2);
    }
    e0 = raw[0].e;
    H = raw[0].l;

    int minX = raw[0].x, maxX = raw[0].x;
    int minY = raw[0].y, maxY = raw[0].y;
    for (int i = 1; i <= n; i++) {
      if (raw[i].x < minX) minX = raw[i].x;
      if (raw[i].x > maxX) maxX = raw[i].x;
      if (raw[i].y < minY) minY = raw[i].y;
      if (raw[i].y > maxY) maxY = raw[i].y;
    }
    maxCoordSpan = std::max(maxX - minX, maxY - minY);
    if (maxCoordSpan > 65534) {
      fprintf(stderr, "erro: span de coordenadas excede int16 (%d)\n", maxCoordSpan);
      exit(2);
    }
    int ox = (minX + maxX) / 2;
    int oy = (minY + maxY) / 2;

    vector<std::pair<uint64_t, int>> ord;
    ord.reserve(n);
    for (int i = 1; i <= n; i++) {
      uint32_t hx = raw[i].x < 0 ? 0u : (uint32_t)((float)raw[i].x * 32.0f);
      uint32_t hy = raw[i].y < 0 ? 0u : (uint32_t)((float)raw[i].y * 32.0f);
      ord.push_back({hilbert(hx, hy), i});
    }
    std::sort(ord.begin(), ord.end());

    orig.assign(n + 1, 0);
    XY.assign(3 * n + 1, XY16{(int16_t)(raw[0].x - ox), (int16_t)(raw[0].y - oy)});
    TW.assign(3 * n + 1, StaticNode{e0, H, 0, 0});
    depotDist.assign(n + 1, 0);
    angBin.assign(n + 1, 0);

    sumQ = 0;
    minQ = INT32_MAX;
    maxQ = 0;
    int maxDep = 0;
    double sx = 0.0, sy = 0.0;
    for (int k = 0; k < n; k++) {
      int oi = ord[k].second;
      orig[k + 1] = oi;
      XY[k + 1] = XY16{(int16_t)(raw[oi].x - ox), (int16_t)(raw[oi].y - oy)};
      TW[k + 1] = StaticNode{raw[oi].e, raw[oi].l, raw[oi].s, raw[oi].q};
      depotDist[k + 1] = dist(0, k + 1);
      if (depotDist[k + 1] > maxDep) maxDep = depotDist[k + 1];
      int adx = (int)XY[k + 1].x - (int)XY[0].x;
      int ady = (int)XY[k + 1].y - (int)XY[0].y;
      if (adx != 0 || ady != 0) {
        double ang = std::atan2((double)ady, (double)adx);
        int b = (int)std::floor((ang + 3.14159265358979323846) * (32.0 / (2.0 * 3.14159265358979323846)));
        angBin[k + 1] = (uint8_t)(b & 31);
      }
      sx += XY[k + 1].x;
      sy += XY[k + 1].y;
      sumQ += raw[oi].q;
      if (raw[oi].q > 0 && raw[oi].q < minQ) minQ = raw[oi].q;
      if (raw[oi].q > maxQ) maxQ = raw[oi].q;
    }
    nearDepotThresh = maxDep >> 3;
    centX = n > 0 ? (float)(sx / n) : (float)XY[0].x;
    centY = n > 0 ? (float)(sy / n) : (float)XY[0].y;
    if (minQ == INT32_MAX) minQ = 1;
    if (maxQ <= 0) maxQ = 1;
    halfMinQ = minQ >> 1;
    avgQ = std::max(1.0, (double)sumQ / std::max(1, n));
  }

  // Build this solver as the sub-instance made of master customers `ids` (ascending, so the
  // master's Hilbert locality is kept). orig[] maps back to MASTER ids.
  void loadSub(const Solver& M, const vector<int>& ids) {
    tick(OP_LOAD, (int64_t)ids.size());
    n = (int)ids.size();
    Q = M.Q;
    H = M.H;
    e0 = M.e0;
    maxCoordSpan = M.maxCoordSpan;
    orig.assign(n + 1, 0);
    XY.assign(3 * n + 1, M.XY[0]);
    TW.assign(3 * n + 1, StaticNode{e0, H, 0, 0});
    depotDist.assign(n + 1, 0);
    angBin.assign(n + 1, 0);
    nearDepotThresh = M.nearDepotThresh;
    allowDepotEnds = M.allowDepotEnds;
    sumQ = 0;
    minQ = INT32_MAX;
    maxQ = 0;
    double sx = 0, sy = 0;
    for (int k = 1; k <= n; k++) {
      const int m = ids[k - 1];
      orig[k] = m;
      XY[k] = M.XY[m];
      TW[k] = M.TW[m];
      depotDist[k] = M.depotDist[m];
      angBin[k] = M.angBin[m];
      sx += XY[k].x;
      sy += XY[k].y;
      sumQ += TW[k].q;
      if (TW[k].q > 0) minQ = std::min(minQ, (int)TW[k].q);
      maxQ = std::max(maxQ, (int)TW[k].q);
    }
    if (minQ == INT32_MAX) minQ = 1;
    if (maxQ <= 0) maxQ = 1;
    halfMinQ = minQ >> 1;
    avgQ = std::max(1.0, (double)sumQ / std::max(1, n));
    centX = (float)(sx / n);
    centY = (float)(sy / n);
  }

  // Phase-2 annealing slice until absolute time endT, cooling tHi -> tLo. Ends on the best
  // state when `keepBest`, else on the current one (so hot rounds keep their momentum).
  long long annealSlice(double endT, double tHi, double tLo, bool keepBest) {
    absent.clear();
    fleetMode = capTight = capUltraTight = false;
    packW = 1;
    absW = nullptr;
    maxRoutes = used;
    const double start = elapsed(), span = std::max(1e-9, endT - start), ratio = tLo / tHi;
    const double baseEdge = T_SCALE ? (double)total / std::max(1, n + used) : 50.0;
    const double lsFloor = T_SCALE ? 0.5 * baseEdge : 25.0;
    const double lsHotCut = T_SCALE ? 0.7 * baseEdge : 35.0;
    double T = tHi;
    long long it = 0;
    while (!g_stop) {
      if ((it & 127) == 0) {
        const double f = (elapsed() - start) / span;
        if (f >= 1.0) break;
        T = tHi * std::pow(ratio, f);
      }
      it++;
      begin();
      if (rng.real() < 0.10)
        ruin(18.0, 7.0, rng.real() < 0.35);
      else
        ruin(P.cbar, P.lmax, rng.real() < 0.30);
      const double thr = -T * std::log(rng.real() + 1e-300);
      const double lsMargin = thr + std::max(lsFloor, 1.5 * T);
      recreate(false, 1, oTotal + (long long)lsMargin + 1);
      if (absent.size() == 1 && total < oTotal + lsMargin &&
          tryFeasibleEjectionChain(absent[0], 1, nullptr, -1, true))
        absent.clear();
      if (absent.empty() && total < oTotal + lsMargin && (T < lsHotCut || (it & 1) == 0))
        leanLocalSearch(order, P.lsk);
      if (!(absent.empty() && (used < oUsed || total < oTotal + thr))) {
        rollback();
        absent.clear();
        continue;
      }
      commit();
      if (used < bUsed || (used == bUsed && total < bTotal)) {
        saveBest();
        maxRoutes = used;
      }
    }
    if (keepBest || used > bUsed || g_stop) restoreBest();
    return it;
  }

  // Ruin and recreate that may leave customers out at a price, for a distance search that is stuck because
  // almost no complete neighbour fits in the fleet. Routes stay feasible. The price of a customer grows while it
  // stays out; the general level rises while anyone is out and falls while the solution is complete.
  long long bankAnneal(double endT, double tHi, double tLo) {
    absent.clear();
    fleetMode = capTight = capUltraTight = false;
    packW = 1, absW = nullptr, maxRoutes = used;
    const double base = (double)total / std::max(1, n + used), start = elapsed(), span = std::max(1e-9, endT - start);
    vector<float> w(n + 1, 0.f);
    vector<int> bank;
    double T = tHi, lam = 6.0 * base;
    long long it = 0;
    auto price = [&](const vector<int>& v) { double x = 0; for (int c : v) x += 1.0 + w[c]; return x; };
    while (!g_stop) {
      if ((it & 127) == 0) {
        const double f = (elapsed() - start) / span;
        if (f >= 1.0) break;
        T = tHi * std::pow(tLo / tHi, f);
      }
      if (it % 2000 == 0) {
        for (int c = 1; c <= n; c++) w[c] *= 0.98f;
        for (int c : bank) w[c] += 0.2f;
        lam = std::clamp(bank.empty() ? lam / 1.004 : lam * 1.002, base, 20.0 * base);
      }
      it++;
      absent = bank;
      begin();
      if (rng.real() < 0.10) ruin(18.0, 7.0, rng.real() < 0.35);
      else ruin(P.cbar, P.lmax, rng.real() < 0.30);
      const double thr = -T * std::log(rng.real() + 1e-300), p0 = lam * price(bank);
      const double lsFloor = T_SCALE ? 0.5 * base : 25.0;
      const double lsHotCut = T_SCALE ? 0.7 * base : 35.0;
      const double lsMargin = thr + std::max(lsFloor, 1.5 * T);
      recreate(false, BANK_MAX + 1, oTotal + (long long)(p0 + lsMargin) + 1);
      if ((int)absent.size() <= BANK_MAX) {
        const double p1 = lam * price(absent);
        if (total + p1 < oTotal + p0 + lsMargin && (T < lsHotCut || (it & 1) == 0)) leanLocalSearch(order, P.lsk);
        if (total + p1 < oTotal + p0 + thr) {
          commit();
          bank = absent;
          if (bank.empty() && (used < bUsed || (used == bUsed && total < bTotal))) saveBest(), maxRoutes = used;
          continue;
        }
      }
      rollback();
    }
    absent.clear();
    restoreBest();
    return it;
  }

  struct CandEntry {
    float score;
    uint16_t id, d;
  };

  static int extractTopK(const float* __restrict scores,
                         const int32_t* __restrict distRow,
                         int n, int nPad, int kNeed, int centerIdx,
                         vector<CandEntry>& cand, vector<float>& sample,
                         Nbr* __restrict out) {
    constexpr float FIN_CUT = 1e29f;
    cand.clear();

    float thresh = FIN_CUT;
    if (n > 512) {
      int lo = std::max(0, centerIdx - 128);
      int hi = std::min(n, lo + 256);
      lo = std::max(0, hi - 256);
      sample.clear();
      for (int i = lo; i < hi; i++) {
        float sc = scores[i];
        if (sc < FIN_CUT) sample.push_back(sc);
      }
      if ((int)sample.size() >= kNeed) {
        std::nth_element(sample.begin(), sample.begin() + kNeed - 1, sample.end());
        thresh = sample[kNeed - 1];
      }
    }

#if defined(__AVX2__)
    const __m256 vTh = _mm256_set1_ps(thresh);
    for (int i = 0; i < nPad; i += 8) {
      __m256 vs = _mm256_loadu_ps(scores + i);
      int mask = _mm256_movemask_ps(_mm256_cmp_ps(vs, vTh, _CMP_LE_OQ));
      while (mask) {
        int bit = __builtin_ctz(mask);
        mask &= mask - 1;
        int idx = i + bit;
        if (idx < n && scores[idx] < FIN_CUT) {
          cand.push_back({scores[idx], (uint16_t)(idx + 1), (uint16_t)distRow[idx]});
        }
      }
    }
#else
    (void)nPad;
    for (int i = 0; i < n; i++) {
      float sc = scores[i];
      if (sc <= thresh && sc < FIN_CUT) {
        cand.push_back({sc, (uint16_t)(i + 1), (uint16_t)distRow[i]});
      }
    }
#endif
    int got = std::min(kNeed, (int)cand.size());
    if (got > 0) {
      auto cmp = [](const CandEntry& x, const CandEntry& y) { return x.score < y.score; };
      if ((int)cand.size() > got)
        std::nth_element(cand.begin(), cand.begin() + got - 1, cand.end(), cmp);
      std::sort(cand.begin(), cand.begin() + got, cmp);
      for (int k = 0; k < got; k++) out[k] = Nbr{cand[k].id, cand[k].d};
    }
    return got;
  }

  // Without M: full O(n^2) build, keeping wide lists too. With M (sub-instance of M): the k best
  // of a subset are the first k surviving entries of M's list; only rows left short are scanned.
  void buildNeighbors(const Solver* M = nullptr) {
    K = std::min(P.knn, n);
    Kd = std::min(P.dirk, std::max(1, n - 1));
    nbr.assign((size_t)(n + 1) * K + 8, Nbr{0, 0});
    predNbr.assign((size_t)(n + 1) * Kd + 8, Nbr{0, 0});  // +8: scan masks read 8 at a time
    succNbr.assign((size_t)(n + 1) * Kd + 8, Nbr{0, 0});
    predCnt.assign(n + 1, 0);
    succCnt.assign(n + 1, 0);
    vector<int> rows;
    if (M && n == M->n) {  // whole instance: ids are the master's own
      nbr = M->nbr, predNbr = M->predNbr, succNbr = M->succNbr;
      predCnt = M->predCnt, succCnt = M->succCnt;
      return;
    }
    if (M) {
      vector<int> inv(M->n + 1, 0);
      for (int i = 1; i <= n; i++) inv[orig[i]] = i;
      auto filter = [&](const vector<Nbr>& w, int width, int cnt, int m, Nbr* out, int need) {
        const Nbr* q = w.data() + (size_t)m * width;
        int got = 0;
        for (int k = 0; k < cnt && got < need; k++)
          if (const int id = inv[q[k].id]) out[got++] = Nbr{(uint16_t)id, q[k].d};
        return got == need || cnt < width ? got : -1;  // -1: the wide list was cut too early
      };
      for (int a = 1; a <= n; a++) {
        const int m = orig[a];
        const int g = filter(M->wNbr, M->wK, M->wNbrCnt[m], m, &nbr[(size_t)a * K], K);
        const int s = filter(M->wSucc, M->wKd, M->wSuccCnt[m], m, &succNbr[(size_t)a * Kd], Kd);
        const int p = filter(M->wPred, M->wKd, M->wPredCnt[m], m, &predNbr[(size_t)a * Kd], Kd);
        if (g < K || s < 0 || p < 0) rows.push_back(a);
        succCnt[a] = std::max(s, 0);
        predCnt[a] = std::max(p, 0);
      }
      if (rows.empty()) return;
    } else {
      rows.resize(n);
      for (int i = 0; i < n; i++) rows[i] = i + 1;
      wK = std::min(2 * P.knn, n);
      wKd = std::min(2 * P.dirk, std::max(1, n - 1));
      wNbr.assign((size_t)(n + 1) * wK, Nbr{0, 0});
      wPred.assign((size_t)(n + 1) * wKd, Nbr{0, 0});
      wSucc.assign((size_t)(n + 1) * wKd, Nbr{0, 0});
      wNbrCnt.assign(n + 1, 0);
      wPredCnt.assign(n + 1, 0);
      wSuccCnt.assign(n + 1, 0);
    }

    const int nPad = (n + 7) & ~7;
    vector<int32_t> bx(nPad, 0), by(nPad, 0), be(nPad, 0), bl(nPad, 0);
    vector<int32_t> bes(nPad, 0), bsl(nPad, 0), bq(nPad, Q + 1);
    for (int b = 1; b <= n; b++) {
      int idx = b - 1;
      bx[idx] = XY[b].x;
      by[idx] = XY[b].y;
      be[idx] = TW[b].e;
      bl[idx] = TW[b].l;
      bes[idx] = TW[b].e + TW[b].s;
      bsl[idx] = TW[b].s + TW[b].l;
      bq[idx] = TW[b].q;
    }

    constexpr float INF_F = 1e30f;
    vector<float> scoreU(nPad, INF_F), scoreS(nPad, INF_F), scoreP(nPad, INF_F);
    vector<int32_t> distRow(nPad, 0);
    vector<CandEntry> cand;
    cand.reserve(n);
    vector<float> sample;
    sample.reserve(256);

    const bool useSimdSqrt = (maxCoordSpan <= 2000);

    for (const int a : rows) {
      const int ax = XY[a].x, ay = XY[a].y;
      const int ae = TW[a].e, al = TW[a].l;
      const int aes = ae + TW[a].s, asl = TW[a].s + al;
      const int qRem = Q - TW[a].q;

#if defined(__AVX2__)
      if (useSimdSqrt) {
        const __m256i vax = _mm256_set1_epi32(ax);
        const __m256i vay = _mm256_set1_epi32(ay);
        const __m256i vae = _mm256_set1_epi32(ae);
        const __m256i val = _mm256_set1_epi32(al);
        const __m256i vaes = _mm256_set1_epi32(aes);
        const __m256i vasl = _mm256_set1_epi32(asl);
        const __m256i vqLim = _mm256_set1_epi32(qRem + 1);
        const __m256i vZero = _mm256_setzero_si256();
        const __m256i vOne = _mm256_set1_epi32(1);
        const __m256 vW = _mm256_set1_ps(0.2f);
        const __m256 vL = _mm256_set1_ps(1.5f);
        const __m256 vInf = _mm256_set1_ps(INF_F);

        for (int i = 0; i < nPad; i += 8) {
          __m256i vdx = _mm256_sub_epi32(vax, _mm256_loadu_si256((const __m256i*)(bx.data() + i)));
          __m256i vdy = _mm256_sub_epi32(vay, _mm256_loadu_si256((const __m256i*)(by.data() + i)));
          __m256i vsq = _mm256_add_epi32(_mm256_mullo_epi32(vdx, vdx),
                                         _mm256_mullo_epi32(vdy, vdy));
          __m256i vd = _mm256_cvtps_epi32(_mm256_sqrt_ps(_mm256_cvtepi32_ps(vsq)));
          __m256i vd2 = _mm256_mullo_epi32(vd, vd);
          __m256i vhi = _mm256_cmpgt_epi32(vsq, _mm256_add_epi32(vd2, vd));
          __m256i vlo = _mm256_and_si256(
              _mm256_cmpgt_epi32(vd, vZero),
              _mm256_cmpgt_epi32(_mm256_add_epi32(_mm256_sub_epi32(vd2, vd), vOne), vsq));
          vd = _mm256_add_epi32(_mm256_sub_epi32(vd, vhi), vlo);
          _mm256_storeu_si256((__m256i*)(distRow.data() + i), vd);

          __m256i vbe = _mm256_loadu_si256((const __m256i*)(be.data() + i));
          __m256i vbl = _mm256_loadu_si256((const __m256i*)(bl.data() + i));
          __m256i vbes = _mm256_loadu_si256((const __m256i*)(bes.data() + i));
          __m256i vbsl = _mm256_loadu_si256((const __m256i*)(bsl.data() + i));
          __m256i vbq = _mm256_loadu_si256((const __m256i*)(bq.data() + i));

          __m256i vw1 = _mm256_max_epi32(vZero, _mm256_sub_epi32(_mm256_sub_epi32(vbe, vasl), vd));
          __m256i vl1 = _mm256_max_epi32(vZero, _mm256_sub_epi32(_mm256_add_epi32(vaes, vd), vbl));
          __m256i vw2 = _mm256_max_epi32(vZero, _mm256_sub_epi32(_mm256_sub_epi32(vae, vbsl), vd));
          __m256i vl2 = _mm256_max_epi32(vZero, _mm256_sub_epi32(_mm256_add_epi32(vbes, vd), val));

          __m256 vdf = _mm256_cvtepi32_ps(vd);
          __m256 vp1f = _mm256_fmadd_ps(vW, _mm256_cvtepi32_ps(vw1), vdf);
          __m256 vp1 = _mm256_fmadd_ps(vL, _mm256_cvtepi32_ps(vl1), vp1f);
          __m256 vp2f = _mm256_fmadd_ps(vW, _mm256_cvtepi32_ps(vw2), vdf);
          __m256 vp2 = _mm256_fmadd_ps(vL, _mm256_cvtepi32_ps(vl2), vp2f);

          _mm256_storeu_ps(scoreU.data() + i, _mm256_min_ps(vp1, vp2));

          __m256i vqOk = _mm256_cmpgt_epi32(vqLim, vbq);
          __m256i vsOk = _mm256_and_si256(_mm256_cmpeq_epi32(vl1, vZero), vqOk);
          __m256i vpOk = _mm256_and_si256(_mm256_cmpeq_epi32(vl2, vZero), vqOk);

          _mm256_storeu_ps(scoreS.data() + i,
                           _mm256_blendv_ps(vInf, vp1f, _mm256_castsi256_ps(vsOk)));
          _mm256_storeu_ps(scoreP.data() + i,
                           _mm256_blendv_ps(vInf, vp2f, _mm256_castsi256_ps(vpOk)));
        }
      } else
#else
      (void)useSimdSqrt;
#endif
      {
        for (int i = 0; i < n; i++) {
          int64_t dx = (int64_t)ax - bx[i], dy = (int64_t)ay - by[i];
          int d = exactSqrt(dx * dx + dy * dy);
          distRow[i] = d;
          int w1 = std::max(0, be[i] - asl - d);
          int l1 = std::max(0, aes + d - bl[i]);
          int w2 = std::max(0, ae - bsl[i] - d);
          int l2 = std::max(0, bes[i] + d - al);
          float p1f = d + 0.2f * w1;
          float p1 = p1f + 1.5f * l1;
          float p2f = d + 0.2f * w2;
          float p2 = p2f + 1.5f * l2;
          scoreU[i] = std::min(p1, p2);
          bool qOk = (bq[i] <= qRem);
          scoreS[i] = (l1 == 0 && qOk) ? p1f : INF_F;
          scoreP[i] = (l2 == 0 && qOk) ? p2f : INF_F;
        }
      }

      scoreU[a - 1] = -1.f;
      distRow[a - 1] = 0;
      scoreS[a - 1] = INF_F;
      scoreP[a - 1] = INF_F;
      for (int i = n; i < nPad; i++) {
        scoreU[i] = INF_F;
        scoreS[i] = INF_F;
        scoreP[i] = INF_F;
      }

      extractTopK(scoreU.data(), distRow.data(), n, nPad, K, a - 1, cand, sample,
                  &nbr[(size_t)a * K]);
      succCnt[a] = extractTopK(scoreS.data(), distRow.data(), n, nPad, Kd, a - 1, cand, sample,
                               &succNbr[(size_t)a * Kd]);
      predCnt[a] = extractTopK(scoreP.data(), distRow.data(), n, nPad, Kd, a - 1, cand, sample,
                               &predNbr[(size_t)a * Kd]);
      if (M) continue;
      wNbrCnt[a] = extractTopK(scoreU.data(), distRow.data(), n, nPad, wK, a - 1, cand, sample,
                               &wNbr[(size_t)a * wK]);
      wSuccCnt[a] = extractTopK(scoreS.data(), distRow.data(), n, nPad, wKd, a - 1, cand, sample,
                                &wSucc[(size_t)a * wKd]);
      wPredCnt[a] = extractTopK(scoreP.data(), distRow.data(), n, nPad, wKd, a - 1, cand, sample,
                                &wPred[(size_t)a * wKd]);
    }
  }

  void init() {
    const int totN = 3 * n + 1;
    D.assign(totN, Dyn{0, H, -1, 0, NONE, NONE});
    Rload.assign(n, 0);
    Rcnt.assign(n, 0);
    stamp.assign(totN, 0);
    rstamp.assign(n, 0);
    Rver.assign(n, 0);
    jrVer.resize(n);
    bumpAll();
    ruined.assign(n, 0);
    dirtyFlag.assign(totN, 0);
    dirtyRFlag.assign(n, 0);
    inVndQ.assign(n + 1, 0);

    ovRtStamp.assign(n, 0);
    ovNodeStamp.assign(n + 1, 0);
    ovRtScore.assign(n, 0.0f);
    ovBestHitW.assign(n, 0.0f);
    ovRtAnchor.assign(n, 0);
    ovRtList.reserve(n);
    ejRtSeen.assign(n, 0);

    jnIdx.resize(totN);
    jnVal.resize(totN);
    jnLen = 0;
    jrIdx.resize(n);
    jrLoad.resize(n);
    jrCnt.resize(n);
    jrLen = 0;
    dirty.resize(totN);
    dirtyLen = 0;
    dirtyR.resize(n);
    dirtyRLen = 0;
    jf.reserve(2 * n);
    ja.reserve(2 * n);

    for (int r = 0; r < n; r++) {
      D[S(r)] = Dyn{e0, H, (int16_t)r, 0, (uint16_t)T(r), NONE};
      D[T(r)] = Dyn{e0, H, (int16_t)r, 0, NONE, (uint16_t)S(r)};
    }
    freeR.clear();
    freeR.reserve(n);
    fpos.assign(n, -1);
    activeR.clear();
    activeR.reserve(n);
    apos.assign(n, -1);
    nextRouteId = 0;
    maxRoutes = n;
    used = 0;
    total = 0;

    absent.clear();
    absent.reserve(n);
    for (int c = 1; c <= n; c++) absent.push_back(c);
    order.reserve(n);
    still.reserve(n);
    outBuf.reserve(n);
    oldAbsBuf.reserve(n);
    vndQ.reserve(4 * n);
    sortKeys.resize(n);
    fkeys.reserve(n);

    bD = D;
    bRload = Rload;
    bRcnt = Rcnt;
    bFree.reserve(n);
    bFree = freeR;
    bActive.reserve(n);
    bActive = activeR;
    bNextRouteId = nextRouteId;
    bTotal = 0;
    bUsed = 0;

    PD.assign(totN, PDyn{0, H, 0, 0, 0, -1, 0, NONE, NONE});
    PR.assign(n, PRt{0, 0, 0, 0});
    pActiveR.reserve(n);
    pInfeasR.reserve(n);
    pIpos.assign(n, -1);
    pTabu.assign(n + 1, 0);
    pRouteTabu.assign(n, 0);
    pSeenCust.assign(n + 1, 0);
    pUsedR.assign(n, 0);
    pSeq.reserve(256);

    setPhase(P.blink, P.cbar, P.lmax);
  }

  void setPhase(double blink, double cbar, double lmax) {
    P.blink = blink;
    P.cbar = cbar;
    P.lmax = lmax;
    blinkDen = blink > 0 ? 1.0 / std::log(1.0 - blink) : 0;
    newBlink();
  }
  inline void newBlink() {
    blinkLeft = P.blink > 0 ? (int)(std::log(rng.real() + 1e-300) * blinkDen) : (1 << 30);
  }

  inline void updateCapFlags() {
    if (maxRoutes <= 0) {
      capTight = false;
      capUltraTight = false;
      packW = 1;
      return;
    }
    double capTotal = (double)maxRoutes * (double)Q;
    capTight = ((double)sumQ > 0.88 * capTotal);
    double avgSlack = (capTotal - (double)sumQ) / (double)maxRoutes;
    capUltraTight = capTight && (avgSlack < (double)minQ * 1.15);
    packW = capUltraTight ? 3 : 1;
  }

  inline void updatePhase2TightCap() {
    tightCapP2 = (maxRoutes > 0) && ((double)sumQ > 0.93 * (double)maxRoutes * (double)Q);
  }

  inline void markDirtyNode(int i) {
    if (!dirtyFlag[i]) {
      dirtyFlag[i] = 1;
      dirty[dirtyLen++] = i;
    }
  }
  inline void markDirtyRoute(int r) {
    if (!dirtyRFlag[r]) {
      dirtyRFlag[r] = 1;
      dirtyR[dirtyRLen++] = r;
    }
  }

  inline int peekFreeRoute() const {
    return !freeR.empty() ? freeR.back() : nextRouteId;
  }

  inline void touch(int i) {
    if (stamp[i] == epoch) return;
    stamp[i] = epoch;
    int pos = jnLen++;
    jnIdx[pos] = i;
    jnVal[pos] = D[i];
  }

  inline uint32_t newVer() {
    if (++verCtr == 0) {  // wrapped: old marks could alias, so drop them all
      if (noIns.p) std::memset(noIns.p, 0, (size_t)(n + 1) * noW * 4);
      for (EjSlot& s : ejCache) s.ver = 0;
      for (uint32_t& v : Rver) v = ++verCtr;
      for (int k = 0; k < jrLen; k++) jrVer[k] = ++verCtr;
      ++verCtr;
    }
    return verCtr;
  }
  void bumpAll() {
    for (uint32_t& v : Rver) v = newVer();
  }

  // Caches for customers that keep failing in Phase 1; both leave the search trajectory unchanged.
  void initFailCaches() {
    noW = (nextRouteId + 7) & ~7;
    if (noW > n) noW = 0;
    if (!noW) return;
    std::free(noIns.p);
    noIns.p = (uint32_t*)std::calloc((size_t)(n + 1) * noW, 4);
    if (!noIns.p) noW = 0;
    insFail.assign(n + 1, 0);
    ejCache.assign((size_t)(n + 1) * EJ_Z, EjSlot{0, {0, 0, 0}, {0, 0, 0}});
  }

  // True if c has no feasible position in route r (ignores load)
  inline bool routeRejects(int c, int r) const {
    const StaticNode TC = TW[c];
    const int ce = TC.e, cl = TC.l, cs = TC.s, need = ce + cs;
    const int cx = XY[c].x, cy = XY[c].y;
    const Dyn* __restrict d = D.data();
    int a = S(r);
    Dyn A = d[a];
    while (A.Dep <= cl && A.nx != NONE) {
      const int b = (int)A.nx;
      const Dyn B = d[b];
      const int lim = std::min(cl, B.L - cs) - A.Dep;
      if (B.L >= need && lim >= 0) {
        const int64_t dx = (int64_t)cx - XY[a].x, dy = (int64_t)cy - XY[a].y;
        const int64_t sq = dx * dx + dy * dy;
        if (sq <= (int64_t)lim * lim + lim) {
          const int cb = B.L - cs - std::max(A.Dep + exactSqrt(sq), ce);
          const int64_t ex = (int64_t)cx - XY[b].x, ey = (int64_t)cy - XY[b].y;
          if (cb >= 0 && ex * ex + ey * ey <= (int64_t)cb * cb + cb) return false;
        }
      }
      a = b;
      A = B;
    }
    return true;
  }

  // True if it is proven that no active route can take c. Re-examines only routes whose content
  // changed since c was last rejected by them, and gives up when there are too many of those.
  inline bool provenNoInsertion(int c, int qLim) {
    if (nextRouteId > noW) return false;
    uint32_t* __restrict mark = noIns.p + (size_t)c * noW;
    int todo[NOINS_MAX + 8], m = 0;
#if defined(__AVX2__)
    const __m256i q = _mm256_set1_epi32(qLim);
    for (int r = 0; r < noW; r += 8) {
      const __m256i same = _mm256_cmpeq_epi32(_mm256_loadu_si256((const __m256i*)(mark + r)),
                                              _mm256_loadu_si256((const __m256i*)(Rver.data() + r)));
      const __m256i full = _mm256_cmpgt_epi32(_mm256_loadu_si256((const __m256i*)(Rload.data() + r)), q);
      const __m256i idle = _mm256_cmpeq_epi32(_mm256_loadu_si256((const __m256i*)(Rcnt.data() + r)),
                                              _mm256_setzero_si256());
      unsigned u = 0xFFu & ~(unsigned)_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_or_si256(_mm256_or_si256(same, full), idle)));
      for (; u; u &= u - 1) todo[m++] = r + __builtin_ctz(u);
      if (m > NOINS_MAX) return false;
    }
#else
    for (int r = 0; r < noW; r++) {
      if (mark[r] == Rver[r] || Rload[r] > qLim || !Rcnt[r]) continue;
      if (m == NOINS_MAX) return false;
      todo[m++] = r;
    }
#endif
    for (int i = 0; i < m; i++) {
      const int r = todo[i];
      if (!routeRejects(c, r)) return false;
      // Versions born in this epoch die at rollback: keep the mark of the committed content
      if (rstamp[r] != epoch) mark[r] = Rver[r];
    }
    return true;
  }

  inline void touchR(int r) {
    if (rstamp[r] == epoch) {
      Rver[r] = newVer();
      return;
    }
    rstamp[r] = epoch;
    int pos = jrLen++;
    jrVer[pos] = Rver[r];
    jrIdx[pos] = r;
    jrLoad[pos] = Rload[r];
    jrCnt[pos] = Rcnt[r];
    Rver[r] = newVer();
  }

  inline void fwd(int cur) {
    int curDep = D[cur].Dep;
    int curDn = (int)D[cur].dn;
    int nx = (int)D[cur].nx;
    while (nx != NONE) {
      const StaticNode& SN = TW[nx];
      int arr = curDep + curDn;
      int v = (arr > SN.e ? arr : SN.e) + SN.s;
      Dyn& DN = D[nx];
      if (v == DN.Dep) return;
      touch(nx);
      DN.Dep = v;
      curDep = v;
      curDn = (int)DN.dn;
      nx = (int)DN.nx;
    }
  }

  inline void bwd(int cur) {
    int curL = D[cur].L;
    int pv = (int)D[cur].pv;
    while (pv != NONE) {
      Dyn& DP = D[pv];
      const StaticNode& SP = TW[pv];
      int candL = curL - (int)DP.dn - SP.s;
      int v = SP.l < candL ? SP.l : candL;
      if (v == DP.L) return;
      touch(pv);
      DP.L = v;
      curL = v;
      pv = (int)DP.pv;
    }
  }

  inline void freeAdd(int r) {
    fpos[r] = (int)freeR.size();
    freeR.push_back(r);
    jf.push_back({1, r});
  }
  inline void freeDel(int r) {
    int p = fpos[r], top = freeR.back();
    freeR[p] = top;
    fpos[top] = p;
    freeR.pop_back();
    fpos[r] = -1;
    jf.push_back({-p - 1, r});
  }
  inline void activeAdd(int r) {
    apos[r] = (int)activeR.size();
    activeR.push_back(r);
    ja.push_back({1, r});
  }
  inline void activeDel(int r) {
    int p = apos[r], top = activeR.back();
    activeR[p] = top;
    apos[top] = p;
    activeR.pop_back();
    apos[r] = -1;
    ja.push_back({-p - 1, r});
  }

  inline void insertAfterKnown(int c, int a, int ac, int cb) {
    int b = (int)D[a].nx, r = (int)D[a].rt;
    touch(a);
    touch(b);
    touch(c);
    touchR(r);
    if (Rcnt[r] == 0) {
      if (fpos[r] >= 0) {
        freeDel(r);
      } else {
        nextRouteId++;
        jf.push_back({2, r});
      }
      activeAdd(r);
      used++;
    }
    total += ac + cb - (int)D[a].dn;
    D[a].nx = (uint16_t)c;
    D[b].pv = (uint16_t)c;
    D[c].pv = (uint16_t)a;
    D[c].nx = (uint16_t)b;
    D[c].rt = (int16_t)r;
    D[c].dn = (uint16_t)cb;
    D[a].dn = (uint16_t)ac;
    const StaticNode& TC = TW[c];
    int arr = D[a].Dep + ac;
    D[c].Dep = (arr > TC.e ? arr : TC.e) + TC.s;
    int candL = D[b].L - cb - TC.s;
    D[c].L = TC.l < candL ? TC.l : candL;
    Rcnt[r]++;
    Rload[r] += TC.q;
    fwd(c);
    bwd(c);
  }

  inline void insertAfter(int c, int a) {
    int b = (int)D[a].nx;
    int ac = isCust(a) ? dist(a, c) : depotDist[c];
    int cb = isCust(b) ? dist(c, b) : depotDist[c];
    insertAfterKnown(c, a, ac, cb);
  }

  inline void remove(int c) {
    int a = (int)D[c].pv, b = (int)D[c].nx, r = (int)D[c].rt;
    touch(a);
    touch(b);
    touch(c);
    touchR(r);
    int ab;
    if (isCust(a)) {
      ab = isCust(b) ? dist(a, b) : depotDist[a];
    } else {
      ab = isCust(b) ? depotDist[b] : 0;
    }
    total += ab - (int)D[a].dn - (int)D[c].dn;
    D[a].nx = (uint16_t)b;
    D[b].pv = (uint16_t)a;
    D[a].dn = (uint16_t)ab;
    D[c].rt = -1;
    Rcnt[r]--;
    Rload[r] -= TW[c].q;
    if (Rcnt[r] == 0) {
      used--;
      activeDel(r);
      freeAdd(r);
    }
    fwd(a);
    bwd(b);
  }

  // Remove m consecutive customers v[0..m) of one route with a single time propagation.
  inline void removeRun(const int* v, int m) {
    if (m <= 0) return;
    const int a = (int)D[v[0]].pv, b = (int)D[v[m - 1]].nx, r = (int)D[v[0]].rt;
    touch(a);
    touch(b);
    touchR(r);
    int gone = (int)D[a].dn, q = 0;
    for (int i = 0; i < m; i++) {
      const int c = v[i];
      touch(c);
      gone += (int)D[c].dn;
      q += TW[c].q;
      D[c].rt = -1;
    }
    const int ab = pDist(a, b);
    total += ab - gone;
    D[a].nx = (uint16_t)b;
    D[b].pv = (uint16_t)a;
    D[a].dn = (uint16_t)ab;
    Rcnt[r] -= m;
    Rload[r] -= q;
    if (Rcnt[r] == 0) {
      used--;
      activeDel(r);
      freeAdd(r);
    }
    fwd(a);
    bwd(b);
  }

  inline void begin() {
    if (++epoch == 0) {
      std::fill(stamp.begin(), stamp.end(), 0);
      std::fill(rstamp.begin(), rstamp.end(), 0);
      std::fill(ruined.begin(), ruined.end(), 0);
      epoch = 1;
    }
    jnLen = 0;
    jrLen = 0;
    jf.clear();
    ja.clear();
    oTotal = total;
    oUsed = used;
  }

  inline void commit() {
    const int nLen = jnLen;
    const int32_t* __restrict idx = jnIdx.data();
    uint8_t* __restrict dFlag = dirtyFlag.data();
    int32_t* __restrict dBuf = dirty.data();
    int dLen = dirtyLen;
    for (int k = 0; k < nLen; k++) {
      int i = idx[k];
      if (!dFlag[i]) {
        dFlag[i] = 1;
        dBuf[dLen++] = i;
      }
    }
    dirtyLen = dLen;

    const int rLen = jrLen;
    const int32_t* __restrict ridx = jrIdx.data();
    uint8_t* __restrict drFlag = dirtyRFlag.data();
    int32_t* __restrict drBuf = dirtyR.data();
    int drLen = dirtyRLen;
    for (int k = 0; k < rLen; k++) {
      int r = ridx[k];
      if (!drFlag[r]) {
        drFlag[r] = 1;
        drBuf[drLen++] = r;
      }
    }
    dirtyRLen = drLen;
  }

  inline void rollback() {
    const int nLen = jnLen;
    const int32_t* __restrict idx = jnIdx.data();
    const Dyn* __restrict val = jnVal.data();
    Dyn* __restrict dArr = D.data();
    for (int k = 0; k < nLen; k++) dArr[idx[k]] = val[k];

    const int rLen = jrLen;
    const int32_t* __restrict ridx = jrIdx.data();
    const int32_t* __restrict rld = jrLoad.data();
    const int32_t* __restrict rct = jrCnt.data();
    for (int k = 0; k < rLen; k++) {
      int r = ridx[k];
      Rload[r] = rld[k];
      Rcnt[r] = rct[k];
      Rver[r] = jrVer[k];
    }

    for (int k = (int)jf.size() - 1; k >= 0; k--) {
      auto [op, r] = jf[k];
      if (op == 2) {
        nextRouteId--;
      } else if (op == 1) {
        fpos[r] = -1;
        freeR.pop_back();
      } else {
        int p = -op - 1;
        if (p == (int)freeR.size()) {
          freeR.push_back(r);
        } else {
          int moved = freeR[p];
          fpos[moved] = (int)freeR.size();
          freeR.push_back(moved);
          freeR[p] = r;
        }
        fpos[r] = p;
      }
    }
    for (int k = (int)ja.size() - 1; k >= 0; k--) {
      auto [op, r] = ja[k];
      if (op == 1) {
        apos[r] = -1;
        activeR.pop_back();
      } else {
        int p = -op - 1;
        if (p == (int)activeR.size()) {
          activeR.push_back(r);
        } else {
          int moved = activeR[p];
          apos[moved] = (int)activeR.size();
          activeR.push_back(moved);
          activeR[p] = r;
        }
        apos[r] = p;
      }
    }
    total = oTotal;
    used = oUsed;
  }

  void saveBest() {
    tick(OP_COPY, n);
    for (int k = 0; k < dirtyLen; k++) {
      int i = dirty[k];
      bD[i] = D[i];
      dirtyFlag[i] = 0;
    }
    dirtyLen = 0;
    for (int k = 0; k < dirtyRLen; k++) {
      int r = dirtyR[k];
      bRload[r] = Rload[r];
      bRcnt[r] = Rcnt[r];
      dirtyRFlag[r] = 0;
    }
    dirtyRLen = 0;
    bFree = freeR;
    bActive = activeR;
    bNextRouteId = nextRouteId;
    bTotal = total;
    bUsed = used;
  }

  void restoreBest() {
    tick(OP_COPY, n);
    for (int k = 0; k < dirtyLen; k++) {
      int i = dirty[k];
      D[i] = bD[i];
      dirtyFlag[i] = 0;
    }
    dirtyLen = 0;
    for (int k = 0; k < dirtyRLen; k++) {
      int r = dirtyR[k];
      Rload[r] = bRload[r];
      Rcnt[r] = bRcnt[r];
      Rver[r] = newVer();
      dirtyRFlag[r] = 0;
    }
    dirtyRLen = 0;
    for (int r : freeR) fpos[r] = -1;
    freeR = bFree;
    for (int i = 0; i < (int)freeR.size(); i++) fpos[freeR[i]] = i;
    for (int r : activeR) apos[r] = -1;
    activeR = bActive;
    for (int i = 0; i < (int)activeR.size(); i++) apos[activeR[i]] = i;
    nextRouteId = bNextRouteId;
    total = bTotal;
    used = bUsed;
  }

  // Full O(n) sync of working state into bD/bRload/bRcnt (called once per elite switch / SREX)
  void syncBestFull() {
    bD = D;
    bRload = Rload;
    bRcnt = Rcnt;
    bFree = freeR;
    bActive = activeR;
    bNextRouteId = nextRouteId;
    bTotal = total;
    bUsed = used;
    std::fill(dirtyFlag.begin(), dirtyFlag.end(), 0);
    dirtyLen = 0;
    std::fill(dirtyRFlag.begin(), dirtyRFlag.end(), 0);
    dirtyRLen = 0;
  }

  vector<vector<int>> extractRawRoutes() const {
    vector<vector<int>> rts;
    rts.reserve(used);
    for (int r : activeR) {
      if (!Rcnt[r]) continue;
      rts.emplace_back();
      auto& seq = rts.back();
      seq.reserve(Rcnt[r]);
      const int tr = T(r);
      for (int v = (int)D[S(r)].nx; v != tr; v = (int)D[v].nx) seq.push_back(v);
    }
    return rts;
  }

  Elite extractElite() const {
    Elite e;
    e.cost = total;
    e.used = 0;
    e.nx.assign(n + 1, 0);
    e.pv.assign(n + 1, 0);
    e.rtOf.assign(n + 1, -1);
    e.routes.reserve(used);
    e.rx.reserve(used);
    e.ry.reserve(used);
    e.rCost.reserve(used);
    e.angle.reserve(used);

    for (int r : activeR) {
      if (!Rcnt[r]) continue;
      int idx = (int)e.routes.size();
      e.routes.emplace_back();
      auto& seq = e.routes.back();
      seq.reserve(Rcnt[r]);
      double sx = 0, sy = 0;
      int rc = (int)D[S(r)].dn;
      const int tr = T(r);
      for (int v = (int)D[S(r)].nx; v != tr; v = (int)D[v].nx) {
        seq.push_back(v);
        e.rtOf[v] = idx;
        int nxv = (int)D[v].nx, pvv = (int)D[v].pv;
        e.nx[v] = isCust(nxv) ? nxv : 0;
        e.pv[v] = isCust(pvv) ? pvv : 0;
        sx += XY[v].x;
        sy += XY[v].y;
        rc += (int)D[v].dn;
      }
      float mx = (float)(sx / (double)seq.size());
      float my = (float)(sy / (double)seq.size());
      e.rx.push_back(mx);
      e.ry.push_back(my);
      e.rCost.push_back(rc);
      e.angle.push_back(std::atan2(my - centY, mx - centX));
    }
    e.used = (int)e.routes.size();
    return e;
  }

  // Load arbitrary route list into SoA working state, verifying exact cap/TW feasibility.
  // Any omitted, duplicated, or infeasible customer is placed into `absent`.
  void loadRoutes(const vector<vector<int>>& rts) {
    for (int c = 1; c <= n; c++) D[c] = Dyn{0, H, -1, 0, NONE, NONE};
    for (int r = 0; r < n; r++) {
      D[S(r)] = Dyn{e0, H, (int16_t)r, 0, (uint16_t)T(r), NONE};
      D[T(r)] = Dyn{e0, H, (int16_t)r, 0, NONE, (uint16_t)S(r)};
      Rload[r] = 0;
      Rcnt[r] = 0;
      fpos[r] = -1;
      apos[r] = -1;
    }
    bumpAll();
    freeR.clear();
    activeR.clear();
    nextRouteId = 0;
    used = 0;
    total = 0;
    absent.clear();

    std::fill(pSeenCust.begin(), pSeenCust.end(), 0);
    pSeq.clear();

    for (const auto& seq : rts) {
      if (seq.empty() || nextRouteId >= n) continue;
      pSeq.clear();
      int load = 0;
      int prev = 0;
      int curDep = e0;
      for (int c : seq) {
        if (!isCust(c) || pSeenCust[c]) continue;
        const StaticNode& TC = TW[c];
        int d = prev ? dist(prev, c) : depotDist[c];
        int arr = curDep + d;
        int startC = arr > TC.e ? arr : TC.e;
        int depC = startC + TC.s;
        int ret = depC + depotDist[c];
        if (load + TC.q <= Q && startC <= TC.l && ret <= H) {
          pSeenCust[c] = 1;
          pSeq.push_back(c);
          load += TC.q;
          curDep = depC;
          prev = c;
        }
      }
      if (pSeq.empty()) continue;

      int r = nextRouteId++;
      apos[r] = (int)activeR.size();
      activeR.push_back(r);
      used++;
      Rload[r] = load;
      Rcnt[r] = (int)pSeq.size();

      const int sr = S(r), tr = T(r);
      int p = sr;
      int dep = e0;
      for (int c : pSeq) {
        int d = isCust(p) ? dist(p, c) : depotDist[c];
        D[p].nx = (uint16_t)c;
        D[p].dn = (uint16_t)d;
        total += d;
        const StaticNode& TC = TW[c];
        int arr = dep + d;
        dep = (arr > TC.e ? arr : TC.e) + TC.s;
        D[c].pv = (uint16_t)p;
        D[c].rt = (int16_t)r;
        D[c].Dep = dep;
        p = c;
      }
      int dEnd = depotDist[p];
      D[p].nx = (uint16_t)tr;
      D[p].dn = (uint16_t)dEnd;
      total += dEnd;
      D[tr].pv = (uint16_t)p;
      int arrEnd = dep + dEnd;
      D[tr].Dep = arrEnd > e0 ? arrEnd : e0;
      D[tr].L = H;
      D[tr].dn = 0;

      int curL = H;
      for (int k = (int)pSeq.size() - 1; k >= 0; k--) {
        int c = pSeq[k];
        int candL = curL - (int)D[c].dn - TW[c].s;
        curL = TW[c].l < candL ? TW[c].l : candL;
        D[c].L = curL;
      }
      int srCandL = curL - (int)D[sr].dn;
      D[sr].L = H < srCandL ? H : srCandL;
    }

    for (int c = 1; c <= n; c++) {
      if (!pSeenCust[c]) absent.push_back(c);
    }
  }

  // ---- Zero-Sqrt Fast Insertion (Compile-Time Zero-Overhead Phase 2) ----
  template <bool CapTight>
  inline void considerGenericFast(int a, int qLim, int rload,
                                  int ce, int cl, int cs, int cx, int cy) {
    const Dyn A = D[a];
    const int b = (int)A.nx;
    const int Lb = D[b].L;
    if (A.Dep > cl || ce + cs > Lb) return;
    const int pack =
        CapTight ? ((qLim - rload < minQ) ? (packW * (qLim - rload - halfMinQ)) : 0) : 0;
    const int acTwLim = (cl < Lb - cs ? cl : Lb - cs) - A.Dep;
    if (acTwLim < 0) return;
    const int64_t adx = (int64_t)cx - XY[a].x, ady = (int64_t)cy - XY[a].y;
    const int64_t sqAC = adx * adx + ady * ady;
    if (sqAC > (int64_t)acTwLim * acTwLim + acTwLim) return;

    const int cbTwMax = Lb - ce - cs;
    const int64_t bdx = (int64_t)cx - XY[b].x, bdy = (int64_t)cy - XY[b].y;
    const int64_t sqCB = bdx * bdx + bdy * bdy;
    if (sqCB > (int64_t)cbTwMax * cbTwMax + cbTwMax) return;

    const int ac = exactSqrt(sqAC);
    const int arr = A.Dep + ac;
    const int depC = (arr > ce ? arr : ce) + cs;
    const int twLim = Lb - depC;
    const int scLim = bestScore - 1 - ac + (int)A.dn - pack;
    const int cbLim = twLim < scLim ? twLim : scLim;
    if (cbLim < 0 || sqCB > (int64_t)cbLim * cbLim + cbLim) return;

    const int cb = exactSqrt(sqCB);
    if (blinkLeft-- == 0) {
      newBlink();
      return;
    }
    bestScore = ac + cb - (int)A.dn + pack;
    bestAfter = a;
    bestAc = ac;
    bestCb = cb;
  }

  // ---- 8-wide prefilters for findInsertionImpl ----
  // Each returns the mask of the candidates pn[0..cnt) that can still beat `bound` (= bestScore +
  // the largest negative pack). They only drop candidates the scalar body would drop without side
  // effects (no blink consumed), so the search trajectory is unchanged.
#if defined(__AVX2__)
  struct Dyn8 {
    __m256i Dep, L, rtdn, nxpv;
  };
  template <class Id>
  static inline __attribute__((always_inline)) Dyn8 loadDyn8(const Dyn* d, const Id& id) {
    auto two = [&](int a, int b) {
      return _mm256_inserti128_si256(
          _mm256_castsi128_si256(_mm_load_si128((const __m128i*)(d + id(a)))),
          _mm_load_si128((const __m128i*)(d + id(b))), 1);
    };
    const __m256i r0 = two(0, 4), r1 = two(1, 5), r2 = two(2, 6), r3 = two(3, 7);
    const __m256i a = _mm256_unpacklo_epi32(r0, r1), b = _mm256_unpacklo_epi32(r2, r3);
    const __m256i c = _mm256_unpackhi_epi32(r0, r1), e = _mm256_unpackhi_epi32(r2, r3);
    return {_mm256_unpacklo_epi64(a, b), _mm256_unpackhi_epi64(a, b), _mm256_unpacklo_epi64(c, e),
            _mm256_unpackhi_epi64(c, e)};
  }
  static inline __m256i laneMask(int cnt) {
    return _mm256_cmpgt_epi32(_mm256_set1_epi32(cnt), _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7));
  }
  // lanes with a present customer (rt >= 0) whose route can take the demand
  inline __attribute__((always_inline)) __m256i loadOk8(__m256i rtdn, __m256i live, int qLim) const {
    // With loose capacity the gather costs more than it filters; every caller re-checks the load
    if (!capTight) return _mm256_andnot_si256(_mm256_srai_epi32(_mm256_slli_epi32(rtdn, 16), 31), live);
    const __m256i rt = _mm256_srai_epi32(_mm256_slli_epi32(rtdn, 16), 16);
    live = _mm256_andnot_si256(_mm256_srai_epi32(rt, 31), live);
    const __m256i ld = _mm256_i32gather_epi32(Rload.data(), _mm256_and_si256(rt, live), 4);
    return _mm256_andnot_si256(_mm256_cmpgt_epi32(ld, _mm256_set1_epi32(qLim)), live);
  }
  // live lanes with dist(c, node) <= lim (needs coordinate span <= 30000)
  inline __attribute__((always_inline)) unsigned within8(__m256i node, __m256i lim, __m256i live,
                                                         int cx, int cy) const {
    const __m256i xy = _mm256_i32gather_epi32((const int*)XY.data(), node, 4);
    const __m256i dx = _mm256_sub_epi32(_mm256_srai_epi32(_mm256_slli_epi32(xy, 16), 16),
                                        _mm256_set1_epi32(cx));
    const __m256i dy = _mm256_sub_epi32(_mm256_srai_epi32(xy, 16), _mm256_set1_epi32(cy));
    const __m256i sq = _mm256_add_epi32(_mm256_mullo_epi32(dx, dx), _mm256_mullo_epi32(dy, dy));
    const __m256i l = _mm256_min_epi32(lim, _mm256_set1_epi32(45000));
    const __m256i l2 = _mm256_add_epi32(_mm256_mullo_epi32(l, l), l);
    const __m256i bad = _mm256_or_si256(_mm256_srai_epi32(l, 31), _mm256_cmpgt_epi32(sq, l2));
    return (unsigned)_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_andnot_si256(bad, live)));
  }
#endif

  inline unsigned predMask(const Nbr* pn, int cnt, const StaticNode& TC, int cx, int cy, int qLim,
                           int bound) const {
#if defined(__AVX2__)
    if (maxCoordSpan <= 30000) {
      const __m256i nb = _mm256_loadu_si256((const __m256i*)pn);
      const __m256i d = _mm256_srli_epi32(nb, 16), lo = _mm256_set1_epi32(0xFFFF);
      const Dyn8 A = loadDyn8(D.data(), [&](int i) { return pn[i].id; });
      const __m256i arr = _mm256_add_epi32(A.Dep, d);
      __m256i live = _mm256_andnot_si256(_mm256_cmpgt_epi32(arr, _mm256_set1_epi32(TC.l)),
                                         laneMask(cnt));
      live = loadOk8(A.rtdn, live, qLim);
      if (_mm256_testz_si256(live, live)) return 0;
      const __m256i b = _mm256_and_si256(_mm256_and_si256(A.nxpv, lo), live);
      const __m256i Lb = _mm256_i32gather_epi32((const int*)D.data() + 1,
                                                _mm256_slli_epi32(b, 1), 8);
      const __m256i dep = _mm256_add_epi32(_mm256_max_epi32(arr, _mm256_set1_epi32(TC.e)),
                                           _mm256_set1_epi32(TC.s));
      const __m256i sc = _mm256_add_epi32(_mm256_sub_epi32(_mm256_set1_epi32(bound - 1), d),
                                          _mm256_srli_epi32(A.rtdn, 16));
      return within8(b, _mm256_min_epi32(_mm256_sub_epi32(Lb, dep), sc), live, cx, cy);
    }
#endif
    return (1u << cnt) - 1;
  }

  inline unsigned succMask(const Nbr* sn, int cnt, const StaticNode& TC, int cx, int cy, int qLim,
                           int bound) const {
#if defined(__AVX2__)
    if (maxCoordSpan <= 30000) {
      const __m256i nb = _mm256_loadu_si256((const __m256i*)sn);
      const __m256i d = _mm256_srli_epi32(nb, 16);
      const Dyn8 B = loadDyn8(D.data(), [&](int i) { return sn[i].id; });
      const __m256i mx = _mm256_sub_epi32(_mm256_sub_epi32(B.L, _mm256_set1_epi32(TC.s)), d);
      __m256i live = _mm256_andnot_si256(_mm256_cmpgt_epi32(_mm256_set1_epi32(TC.e), mx),
                                         laneMask(cnt));
      live = loadOk8(B.rtdn, live, qLim);
      if (_mm256_testz_si256(live, live)) return 0;
      const __m256i a = _mm256_and_si256(_mm256_srli_epi32(B.nxpv, 16), live);
      alignas(32) uint32_t ai[8];
      _mm256_store_si256((__m256i*)ai, a);
      const Dyn8 A = loadDyn8(D.data(), [&](int i) { return ai[i]; });
      const __m256i tw = _mm256_sub_epi32(_mm256_min_epi32(mx, _mm256_set1_epi32(TC.l)), A.Dep);
      const __m256i sc = _mm256_add_epi32(_mm256_sub_epi32(_mm256_set1_epi32(bound - 1), d),
                                          _mm256_srli_epi32(A.rtdn, 16));
      return within8(a, _mm256_min_epi32(tw, sc), live, cx, cy);
    }
#endif
    return (1u << cnt) - 1;
  }

  // neighbors whose route can take c and with at least one time-feasible side
  inline unsigned nbrMask(const Nbr* nbp, int cnt, const StaticNode& TC, int qLim) const {
#if defined(__AVX2__)
    const __m256i nb = _mm256_loadu_si256((const __m256i*)nbp);
    const __m256i d = _mm256_srli_epi32(nb, 16);
    const Dyn8 U = loadDyn8(D.data(), [&](int i) { return nbp[i].id; });
    const __m256i noAft = _mm256_cmpgt_epi32(_mm256_add_epi32(U.Dep, d), _mm256_set1_epi32(TC.l));
    const __m256i noBef = _mm256_cmpgt_epi32(_mm256_add_epi32(d, _mm256_set1_epi32(TC.e + TC.s)), U.L);
    const __m256i live = loadOk8(
        U.rtdn, _mm256_andnot_si256(_mm256_and_si256(noAft, noBef), laneMask(cnt)), qLim);
    return (unsigned)_mm256_movemask_ps(_mm256_castsi256_ps(live));
#else
    return (1u << cnt) - 1;
#endif
  }

  template <bool CapTight, int NumForbid>
  bool findInsertionImpl(int c, bool fastOnly, int forbid1, int forbid2,
                         bool forceScan = false) {
    tick(OP_INSERT);
    bestScore = INF_SCORE;
    bestAfter = -1;

    const StaticNode TC = TW[c];
    const int ce = TC.e, cl = TC.l, cs = TC.s, qLim = Q - TC.q;
    const int cx = XY[c].x, cy = XY[c].y;
    const int pw = CapTight ? packW : 0;
    const int slack = pw * halfMinQ;  // pack >= -slack
    if constexpr (NumForbid == 0) {
      if (noW && insFail[c] && provenNoInsertion(c, qLim)) {
        // Same outcome and same random draws as the complete search below
        if (fastOnly) return false;
        if (used < maxRoutes) {
          bestAfter = S(peekFreeRoute());
          bestAc = depotDist[c];
          bestCb = depotDist[c];
          return true;
        }
        if (!(fleetMode && capTight && absent.size() <= 16)) rng.real();
        return false;
      }
      if (noW) insFail[c] = 0;
    }
    const Dyn* __restrict dArr = D.data();
    const XY16* __restrict xyArr = XY.data();
    const int32_t* __restrict rldArr = Rload.data();

    // 1. Directed feasible predecessors u -> c (insert AFTER u)
    {
      const int pc = predCnt[c];
      const Nbr* __restrict pn = predNbr.data() + (size_t)c * Kd;
      for (int k0 = 0; k0 < pc; k0 += 8)
        for (unsigned m = predMask(pn + k0, std::min(8, pc - k0), TC, cx, cy, qLim, bestScore + slack); m; m &= m - 1) {
        const int k = k0 + __builtin_ctz(m);
        const int u = pn[k].id;
        const Dyn A = dArr[u];
        const int r = (int)A.rt;
        const int ac = pn[k].d;
        const int arr = A.Dep + ac;
        if constexpr (NumForbid == 0) {
          if ((r < 0) | (arr > cl)) continue;
        } else if constexpr (NumForbid == 1) {
          if ((r < 0) | (r == forbid1) | (arr > cl)) continue;
        } else {
          if ((r < 0) | (r == forbid1) | (r == forbid2) | (arr > cl)) continue;
        }
        const int rload = rldArr[r];
        if (rload > qLim) continue;
        const int depC = (arr > ce ? arr : ce) + cs;
        const int b = (int)A.nx;
        const int twLim = dArr[b].L - depC;
        const int pack =
            CapTight ? ((qLim - rload < minQ) ? (pw * (qLim - rload - halfMinQ)) : 0) : 0;
        const int scLim = bestScore - 1 - ac + (int)A.dn - pack;
        const int cbLim = twLim < scLim ? twLim : scLim;
        if (cbLim < 0) continue;
        const int64_t dx = (int64_t)cx - xyArr[b].x;
        const int64_t dy = (int64_t)cy - xyArr[b].y;
        const int64_t sq = dx * dx + dy * dy;
        if (sq > (int64_t)cbLim * cbLim + cbLim) continue;
        const int cb = exactSqrt(sq);
        if (blinkLeft-- == 0) {
          newBlink();
          continue;
        }
        bestScore = ac + cb - (int)A.dn + pack;
        bestAfter = u;
        bestAc = ac;
        bestCb = cb;
      }
    }

    // 2. Directed feasible successors c -> v (insert BEFORE v)
    {
      const int sc = succCnt[c];
      const Nbr* __restrict sn = succNbr.data() + (size_t)c * Kd;
      for (int k0 = 0; k0 < sc; k0 += 8)
        for (unsigned m = succMask(sn + k0, std::min(8, sc - k0), TC, cx, cy, qLim, bestScore + slack); m; m &= m - 1) {
        const int k = k0 + __builtin_ctz(m);
        const int v = sn[k].id;
        const Dyn B = dArr[v];
        const int r = (int)B.rt;
        const int cb = sn[k].d;
        const int maxArrB = B.L - cs - cb;
        if constexpr (NumForbid == 0) {
          if ((r < 0) | (ce > maxArrB)) continue;
        } else if constexpr (NumForbid == 1) {
          if ((r < 0) | (r == forbid1) | (ce > maxArrB)) continue;
        } else {
          if ((r < 0) | (r == forbid1) | (r == forbid2) | (ce > maxArrB)) continue;
        }
        const int rload = rldArr[r];
        if (rload > qLim) continue;
        const int a = (int)B.pv;
        const Dyn A = dArr[a];
        const int maxStart = cl < maxArrB ? cl : maxArrB;
        const int twLim = maxStart - A.Dep;
        const int pack =
            CapTight ? ((qLim - rload < minQ) ? (pw * (qLim - rload - halfMinQ)) : 0) : 0;
        const int scLim = bestScore - 1 - cb + (int)A.dn - pack;
        const int acLim = twLim < scLim ? twLim : scLim;
        if (acLim < 0) continue;
        const int64_t dx = (int64_t)cx - xyArr[a].x;
        const int64_t dy = (int64_t)cy - xyArr[a].y;
        const int64_t sq = dx * dx + dy * dy;
        if (sq > (int64_t)acLim * acLim + acLim) continue;
        const int ac = exactSqrt(sq);
        if (blinkLeft-- == 0) {
          newBlink();
          continue;
        }
        bestScore = ac + cb - (int)A.dn + pack;
        bestAfter = a;
        bestAc = ac;
        bestCb = cb;
      }
    }

    // 2.5. Depot-end insertions: angular-sector heads S(r) -> c -> v and tails u -> c -> T(r)
    if (checkDepotEnds && !fastOnly && bestScore + slack >= 0) {
      const int dc = depotDist[c];
      const int arrH = e0 + dc;
      const bool headOk = (arrH <= cl);
      const int maxArrT = H - cs - dc;
      const bool tailOk = (ce <= maxArrT);
      if (headOk || tailOk) {
        const int n1 = n + 1;
        const int b = (int)angBin[c];
        const uint32_t coneMask = (dc <= nearDepotThresh && activeR.size() <= 128)
                                      ? 0xFFFFFFFFu
                                      : ((dc <= nearDepotThresh)
                                             ? ((1u << ((b - 2) & 31)) | (1u << ((b - 1) & 31)) | (1u << b) |
                                                (1u << ((b + 1) & 31)) | (1u << ((b + 2) & 31)))
                                             : ((1u << ((b - 1) & 31)) | (1u << b) | (1u << ((b + 1) & 31))));
        int minDn = dc - ((bestScore + slack + 1) >> 1);
        if (headOk) {
          const int depC = (arrH > ce ? arrH : ce) + cs;
          for (uint32_t bm = depHeadMask & coneMask; bm; bm &= bm - 1) {
            const auto& bin = depHeadBin[__builtin_ctz(bm)];
            for (uint32_t entry : bin) {
              if ((int)(entry >> 16) < minDn) continue;
              const int r = (int)(entry & 0xFFFFu);
              if constexpr (NumForbid == 1) {
                if (r == forbid1) continue;
              } else if constexpr (NumForbid == 2) {
                if (r == forbid1 || r == forbid2) continue;
              }
              const int rload = rldArr[r];
              if (rload > qLim) continue;
              const int sr = n1 + (r << 1);
              const Dyn SR = dArr[sr];
              const int dnH = (int)SR.dn;
              if (dnH < minDn) continue;
              const int v = (int)SR.nx;
              const int twLim = dArr[v].L - depC;
              const int pack =
                  CapTight ? ((qLim - rload < minQ) ? (pw * (qLim - rload - halfMinQ)) : 0) : 0;
              const int scLim = bestScore - 1 - dc + dnH - pack;
              const int cbLim = twLim < scLim ? twLim : scLim;
              if (cbLim < 0) continue;
              const int64_t dx = (int64_t)cx - xyArr[v].x;
              const int64_t dy = (int64_t)cy - xyArr[v].y;
              const int64_t sq = dx * dx + dy * dy;
              if (sq > (int64_t)cbLim * cbLim + cbLim) continue;
              const int cb = exactSqrt(sq);
              if (blinkLeft-- == 0) {
                newBlink();
                continue;
              }
              bestScore = dc + cb - dnH + pack;
              bestAfter = sr;
              bestAc = dc;
              bestCb = cb;
              if (bestScore + slack < 0) goto depot_done;
              minDn = dc - ((bestScore + slack + 1) >> 1);
            }
          }
        }
        if (tailOk && bestScore + slack >= 0) {
          const int maxStartT = cl < maxArrT ? cl : maxArrT;
          const int* __restrict ddArr = depotDist.data();
          for (uint32_t bm = depTailMask & coneMask; bm; bm &= bm - 1) {
            const auto& bin = depTailBin[__builtin_ctz(bm)];
            for (uint32_t entry : bin) {
              if ((int)(entry >> 16) < minDn) continue;
              const int r = (int)(entry & 0xFFFFu);
              if constexpr (NumForbid == 1) {
                if (r == forbid1) continue;
              } else if constexpr (NumForbid == 2) {
                if (r == forbid1 || r == forbid2) continue;
              }
              const int rload = rldArr[r];
              if (rload > qLim) continue;
              const int sr = n1 + (r << 1);
              const int u = (int)dArr[sr + 1].pv;
              const int dnT = ddArr[u];
              if (dnT < minDn) continue;
              const int twLim = maxStartT - dArr[u].Dep;
              const int pack =
                  CapTight ? ((qLim - rload < minQ) ? (pw * (qLim - rload - halfMinQ)) : 0) : 0;
              const int scLim = bestScore - 1 - dc + dnT - pack;
              const int acLim = twLim < scLim ? twLim : scLim;
              if (acLim < 0) continue;
              const int64_t dx = (int64_t)cx - xyArr[u].x;
              const int64_t dy = (int64_t)cy - xyArr[u].y;
              const int64_t sq = dx * dx + dy * dy;
              if (sq > (int64_t)acLim * acLim + acLim) continue;
              const int ac = exactSqrt(sq);
              if (blinkLeft-- == 0) {
                newBlink();
                continue;
              }
              bestScore = ac + dc - dnT + pack;
              bestAfter = u;
              bestAc = ac;
              bestCb = dc;
              if (bestScore + slack < 0) goto depot_done;
              minDn = dc - ((bestScore + slack + 1) >> 1);
            }
          }
        }
      depot_done:;
      }
    }

    if (bestAfter >= 0 || fastOnly) return bestAfter >= 0;

    // 3. Fallback to spatio-temporal neighbor list
    {
      const Nbr* __restrict nb = nbr.data() + (size_t)c * K;
      const int lim = (fleetMode || forceScan) ? K : std::min(P.gran, K);
      for (int k0 = 1; k0 < lim; k0 += 8)
        for (unsigned m = nbrMask(nb + k0, std::min(8, lim - k0), TC, qLim); m; m &= m - 1) {
        const int k = k0 + __builtin_ctz(m);
        const int u = nb[k].id;
        const Dyn U = dArr[u];
        const int r = (int)U.rt;
        if constexpr (NumForbid == 0) {
          if (r < 0) continue;
        } else if constexpr (NumForbid == 1) {
          if ((r < 0) | (r == forbid1)) continue;
        } else {
          if ((r < 0) | (r == forbid1) | (r == forbid2)) continue;
        }
        const int rload = rldArr[r];
        if (rload > qLim) continue;
        const int d = nb[k].d;
        const int pack =
            CapTight ? ((qLim - rload < minQ) ? (pw * (qLim - rload - halfMinQ)) : 0) : 0;

        // Consider BEFORE u (cb = d)
        {
          const int maxArrB = U.L - cs - d;
          if (ce <= maxArrB) {
            const int a = (int)U.pv;
            const Dyn A = dArr[a];
            const int maxStart = cl < maxArrB ? cl : maxArrB;
            const int twLim = maxStart - A.Dep;
            const int scLim = bestScore - 1 - d + (int)A.dn - pack;
            const int acLim = twLim < scLim ? twLim : scLim;
            if (acLim >= 0) {
              const int64_t dx = (int64_t)cx - xyArr[a].x;
              const int64_t dy = (int64_t)cy - xyArr[a].y;
              const int64_t sq = dx * dx + dy * dy;
              if (sq <= (int64_t)acLim * acLim + acLim) {
                const int ac = exactSqrt(sq);
                if (blinkLeft-- == 0) {
                  newBlink();
                } else {
                  bestScore = ac + d - (int)A.dn + pack;
                  bestAfter = a;
                  bestAc = ac;
                  bestCb = d;
                }
              }
            }
          }
        }
        // Consider AFTER u (ac = d)
        {
          const int arr = U.Dep + d;
          if (arr <= cl) {
            const int depC = (arr > ce ? arr : ce) + cs;
            const int b = (int)U.nx;
            const int twLim = dArr[b].L - depC;
            const int scLim = bestScore - 1 - d + (int)U.dn - pack;
            const int cbLim = twLim < scLim ? twLim : scLim;
            if (cbLim >= 0) {
              const int64_t dx = (int64_t)cx - xyArr[b].x;
              const int64_t dy = (int64_t)cy - xyArr[b].y;
              const int64_t sq = dx * dx + dy * dy;
              if (sq <= (int64_t)cbLim * cbLim + cbLim) {
                const int cb = exactSqrt(sq);
                if (blinkLeft-- == 0) {
                  newBlink();
                } else {
                  bestScore = d + cb - (int)U.dn + pack;
                  bestAfter = u;
                  bestAc = d;
                  bestCb = cb;
                }
              }
            }
          }
        }
      }
    }
    if (bestAfter >= 0) return true;

    // When forceScan is enabled (SREX greedy recreate), exhaust active routes BEFORE
    // opening a free route, enabling opportunistic route drops.
    if (forceScan) {
      for (int r : activeR) {
        if constexpr (NumForbid == 1) {
          if (r == forbid1) continue;
        } else if constexpr (NumForbid == 2) {
          if (r == forbid1 || r == forbid2) continue;
        }
        const int rload = rldArr[r];
        if (rload > qLim) continue;
        const int tr = T(r);
        for (int a = S(r); a != tr; a = (int)dArr[a].nx) {
          if (dArr[a].Dep > cl) break;
          considerGenericFast<CapTight>(a, qLim, rload, ce, cl, cs, cx, cy);
        }
      }
      if (bestAfter >= 0) return true;
    }

    if constexpr (NumForbid == 0) {
      if (used < maxRoutes) {
        bestAfter = S(peekFreeRoute());
        bestAc = depotDist[c];
        bestCb = depotDist[c];
        return true;
      }
    }

    // 4. Compact O(used) active-route scan when uninserted (with Dep monotonicity break)
    bool doScan = fleetMode ? ((capTight && absent.size() <= 16) || rng.real() < (capTight ? 0.15 : 0.10))
                            : (rng.real() < 0.08);
    if (doScan) {
      uint32_t* mark = NumForbid == 0 && nextRouteId <= noW ? noIns.p + (size_t)c * noW : nullptr;
      for (int r : activeR) {
        if constexpr (NumForbid == 1) {
          if (r == forbid1) continue;
        } else if constexpr (NumForbid == 2) {
          if (r == forbid1 || r == forbid2) continue;
        }
        const int rload = rldArr[r];
        if (rload > qLim || (mark && mark[r] == Rver[r])) continue;
        if (routeRejects(c, r)) {
          if (mark && rstamp[r] != epoch) mark[r] = Rver[r];
          continue;
        }
        const int tr = T(r);
        for (int a = S(r); a != tr; a = (int)dArr[a].nx) {
          if (dArr[a].Dep > cl) break;
          considerGenericFast<CapTight>(a, qLim, rload, ce, cl, cs, cx, cy);
        }
      }
    }
    if constexpr (NumForbid == 0) {
      if (noW) insFail[c] = bestAfter < 0;
    }
    return bestAfter >= 0;
  }

  inline bool findInsertion(int c, bool fastOnly = false, int forbid1 = -1,
                            int forbid2 = -1, bool forceScan = false) {
    if (!capTight) {
      if (forbid1 < 0 && forbid2 < 0)
        return findInsertionImpl<false, 0>(c, fastOnly, -1, -1, forceScan);
      else if (forbid2 < 0)
        return findInsertionImpl<false, 1>(c, fastOnly, forbid1, -1, forceScan);
      else
        return findInsertionImpl<false, 2>(c, fastOnly, forbid1, forbid2, forceScan);
    } else {
      if (forbid1 < 0 && forbid2 < 0)
        return findInsertionImpl<true, 0>(c, fastOnly, -1, -1, forceScan);
      else if (forbid2 < 0)
        return findInsertionImpl<true, 1>(c, fastOnly, forbid1, -1, forceScan);
      else
        return findInsertionImpl<true, 2>(c, fastOnly, forbid1, forbid2, forceScan);
    }
  }

  inline bool findInsertionNoBlink(int c, bool fastOnly = false, int forbid1 = -1,
                                   int forbid2 = -1, bool forceScan = false) {
    int saved = blinkLeft;
    blinkLeft = 1 << 30;
    bool ok = findInsertion(c, fastOnly, forbid1, forbid2, forceScan);
    blinkLeft = saved;
    return ok;
  }

  // Exact deterministic zero-sqrt no-blink insertion forbidding up to 4 routes (never opens new route)
  bool findInsertionExactNoBlink(int c, int f1, int f2, int f3, int& outAfter,
                                 int& outDelta, int& outAc, int& outCb,
                                 int nbrLim = 24, int f4 = -1) const {
    tick(OP_EXACT);
    outAfter = -1;
    outDelta = INF_SCORE;
    outAc = 0;
    outCb = 0;
    const StaticNode TC = TW[c];
    const int ce = TC.e, cl = TC.l, cs = TC.s, qLim = Q - TC.q;
    const int cx = XY[c].x, cy = XY[c].y;
    const Dyn* __restrict dArr = D.data();
    const XY16* __restrict xyArr = XY.data();
    const int32_t* __restrict rldArr = Rload.data();

    {
      const int pc = predCnt[c];
      const Nbr* __restrict pn = predNbr.data() + (size_t)c * Kd;
      for (int k0 = 0; k0 < pc; k0 += 8)
        for (unsigned m = predMask(pn + k0, std::min(8, pc - k0), TC, cx, cy, qLim, outDelta); m; m &= m - 1) {
        const int k = k0 + __builtin_ctz(m);
        const int u = pn[k].id;
        const Dyn A = dArr[u];
        const int r = (int)A.rt;
        const int ac = pn[k].d;
        const int arr = A.Dep + ac;
        if (r < 0 || r == f1 || r == f2 || r == f3 || r == f4 || arr > cl ||
            rldArr[r] > qLim)
          continue;
        const int depC = (arr > ce ? arr : ce) + cs;
        const int b = (int)A.nx;
        const int twLim = dArr[b].L - depC;
        const int scLim = outDelta - 1 - ac + (int)A.dn;
        const int cbLim = twLim < scLim ? twLim : scLim;
        if (cbLim < 0) continue;
        const int64_t dx = (int64_t)cx - xyArr[b].x, dy = (int64_t)cy - xyArr[b].y;
        const int64_t sq = dx * dx + dy * dy;
        if (sq > (int64_t)cbLim * cbLim + cbLim) continue;
        const int cb = exactSqrt(sq);
        outDelta = ac + cb - (int)A.dn;
        outAfter = u;
        outAc = ac;
        outCb = cb;
      }
    }

    {
      const int sc = succCnt[c];
      const Nbr* __restrict sn = succNbr.data() + (size_t)c * Kd;
      for (int k0 = 0; k0 < sc; k0 += 8)
        for (unsigned m = succMask(sn + k0, std::min(8, sc - k0), TC, cx, cy, qLim, outDelta); m; m &= m - 1) {
        const int k = k0 + __builtin_ctz(m);
        const int v = sn[k].id;
        const Dyn B = dArr[v];
        const int r = (int)B.rt;
        const int cb = sn[k].d;
        const int maxArrB = B.L - cs - cb;
        if (r < 0 || r == f1 || r == f2 || r == f3 || r == f4 || ce > maxArrB ||
            rldArr[r] > qLim)
          continue;
        const int a = (int)B.pv;
        const Dyn A = dArr[a];
        const int maxStart = cl < maxArrB ? cl : maxArrB;
        const int twLim = maxStart - A.Dep;
        const int scLim = outDelta - 1 - cb + (int)A.dn;
        const int acLim = twLim < scLim ? twLim : scLim;
        if (acLim < 0) continue;
        const int64_t dx = (int64_t)cx - xyArr[a].x, dy = (int64_t)cy - xyArr[a].y;
        const int64_t sq = dx * dx + dy * dy;
        if (sq > (int64_t)acLim * acLim + acLim) continue;
        const int ac = exactSqrt(sq);
        outDelta = ac + cb - (int)A.dn;
        outAfter = a;
        outAc = ac;
        outCb = cb;
      }
    }

    if (outAfter < 0 && nbrLim > 0) {
      const int nl = std::min(nbrLim, K);
      const Nbr* __restrict nb = nbr.data() + (size_t)c * K;
      for (int k0 = 1; k0 < nl; k0 += 8)
        for (unsigned m = nbrMask(nb + k0, std::min(8, nl - k0), TC, qLim); m; m &= m - 1) {
        const int k = k0 + __builtin_ctz(m);
        const int u = nb[k].id;
        const Dyn U = dArr[u];
        const int r = (int)U.rt;
        if (r < 0 || r == f1 || r == f2 || r == f3 || r == f4 || rldArr[r] > qLim)
          continue;
        const int d = nb[k].d;
        // Before u (cb = d)
        {
          const int maxArrB = U.L - cs - d;
          if (ce <= maxArrB) {
            const int a = (int)U.pv;
            const Dyn A = dArr[a];
            const int maxStart = cl < maxArrB ? cl : maxArrB;
            const int twLim = maxStart - A.Dep;
            const int scLim = outDelta - 1 - d + (int)A.dn;
            const int acLim = twLim < scLim ? twLim : scLim;
            if (acLim >= 0) {
              const int64_t dx = (int64_t)cx - xyArr[a].x, dy = (int64_t)cy - xyArr[a].y;
              const int64_t sq = dx * dx + dy * dy;
              if (sq <= (int64_t)acLim * acLim + acLim) {
                const int ac = exactSqrt(sq);
                outDelta = ac + d - (int)A.dn;
                outAfter = a;
                outAc = ac;
                outCb = d;
              }
            }
          }
        }
        // After u (ac = d)
        {
          const int arr = U.Dep + d;
          if (arr <= cl) {
            const int depC = (arr > ce ? arr : ce) + cs;
            const int b = (int)U.nx;
            const int twLim = dArr[b].L - depC;
            const int scLim = outDelta - 1 - d + (int)U.dn;
            const int cbLim = twLim < scLim ? twLim : scLim;
            if (cbLim >= 0) {
              const int64_t dx = (int64_t)cx - xyArr[b].x, dy = (int64_t)cy - xyArr[b].y;
              const int64_t sq = dx * dx + dy * dy;
              if (sq <= (int64_t)cbLim * cbLim + cbLim) {
                const int cb = exactSqrt(sq);
                outDelta = d + cb - (int)U.dn;
                outAfter = u;
                outAc = d;
                outCb = cb;
              }
            }
          }
        }
      }
    }
    return outAfter >= 0;
  }

  // ---- Local Search Operators (swarm_x10 zero-sqrt engine) ----
  inline int prefLoad(int a) const {
    int w = 0;
    while (isCust(a)) {
      w += TW[a].q;
      a = (int)D[a].pv;
    }
    return w;
  }

  // 2-opt* creating arc (a, d); accepts route merge even if delta >= 0!
  bool try2optStar(int a, int d, int adKnown = -1) {
    const Dyn A = D[a], DD = D[d];
    const int r1 = (int)A.rt, r2 = (int)DD.rt;
    if (r1 == r2 || r1 < 0 || r2 < 0) return false;
    const int b = (int)A.nx, c = (int)DD.pv;
    const int t1 = T(r1), t2 = T(r2);
    const bool e1 = (b == t1);
    const bool dropR2 = (e1 && c == S(r2));
    if (a == S(r1) && c == S(r2)) return false;

    const int ad = adKnown >= 0 ? adKnown : dist(a, d);
    if (A.Dep + ad > DD.L) return false;

    int cb = 0;
    int delta;
    if (!dropR2) {
      const Dyn C = D[c];
      const int dnSum = (int)A.dn + (int)C.dn;
      const int twLim = D[b].L - C.Dep;
      const int dlLim = dnSum - ad - 1;
      const int cbLim = twLim < dlLim ? twLim : dlLim;
      if (cbLim < 0) return false;
      const int64_t sqCB = sqdist(c, b);
      if (sqCB > (int64_t)cbLim * cbLim + cbLim) return false;
      const int p1 = prefLoad(a), p2 = prefLoad(c);
      const int s1 = Rload[r1] - p1, s2 = Rload[r2] - p2;
      if (p1 + s2 > Q || p2 + s1 > Q) return false;
      cb = exactSqrt(sqCB);
      delta = ad + cb - dnSum;

      const int l1 = (int)D[t1].pv, l2 = (int)D[t2].pv;
      touch(a);
      touch(c);
      touch(t1);
      touch(t2);
      touchR(r1);
      touchR(r2);
      int m1 = 0, m2 = 0;
      for (int v = d; v != t2; v = (int)D[v].nx) {
        touch(v);
        D[v].rt = (int16_t)r1;
        m2++;
      }
      if (!e1) {
        for (int v = b; v != t1; v = (int)D[v].nx) {
          touch(v);
          D[v].rt = (int16_t)r2;
          m1++;
        }
      }
      D[a].nx = (uint16_t)d;
      D[d].pv = (uint16_t)a;
      D[a].dn = (uint16_t)ad;
      D[l2].nx = (uint16_t)t1;
      D[t1].pv = (uint16_t)l2;
      if (!e1) {
        D[c].nx = (uint16_t)b;
        D[b].pv = (uint16_t)c;
        D[c].dn = (uint16_t)cb;
        D[l1].nx = (uint16_t)t2;
        D[t2].pv = (uint16_t)l1;
      } else {
        D[c].nx = (uint16_t)t2;
        D[t2].pv = (uint16_t)c;
        D[c].dn = (uint16_t)cb;
      }
      total += delta;
      Rcnt[r1] += m2 - m1;
      Rload[r1] = p1 + s2;
      Rcnt[r2] += m1 - m2;
      Rload[r2] = p2 + s1;

      fwd(a);
      int t1Arr = D[l2].Dep + (int)D[l2].dn;
      int t1Dep = t1Arr > e0 ? t1Arr : e0;
      if (D[t1].Dep != t1Dep) {
        touch(t1);
        D[t1].Dep = t1Dep;
      }
      fwd(c);
      int last2 = (int)D[t2].pv;
      int t2Arr = D[last2].Dep + (int)D[last2].dn;
      int t2Dep = t2Arr > e0 ? t2Arr : e0;
      if (D[t2].Dep != t2Dep) {
        touch(t2);
        D[t2].Dep = t2Dep;
      }
      bwd(d);
      bwd(e1 ? t2 : b);

      if (Rcnt[r2] == 0) {
        used--;
        activeDel(r2);
        freeAdd(r2);
      }
      return true;
    }

    // Route-merge case: e1 && c == S(r2), dropR2 == true, cb == 0
    if (Rload[r1] + Rload[r2] > Q) return false;
    delta = ad - (int)A.dn - (int)D[c].dn;
    const int l2 = (int)D[t2].pv;
    touch(a);
    touch(c);
    touch(t1);
    touch(t2);
    touchR(r1);
    touchR(r2);
    int m2 = 0;
    for (int v = d; v != t2; v = (int)D[v].nx) {
      touch(v);
      D[v].rt = (int16_t)r1;
      m2++;
    }
    D[a].nx = (uint16_t)d;
    D[d].pv = (uint16_t)a;
    D[a].dn = (uint16_t)ad;
    D[l2].nx = (uint16_t)t1;
    D[t1].pv = (uint16_t)l2;
    D[c].nx = (uint16_t)t2;
    D[t2].pv = (uint16_t)c;
    D[c].dn = 0;

    total += delta;
    Rcnt[r1] += m2;
    Rload[r1] += Rload[r2];
    Rcnt[r2] = 0;
    Rload[r2] = 0;

    fwd(a);
    int t1Arr = D[l2].Dep + (int)D[l2].dn;
    int t1Dep = t1Arr > e0 ? t1Arr : e0;
    if (D[t1].Dep != t1Dep) {
      touch(t1);
      D[t1].Dep = t1Dep;
    }
    if (D[t2].Dep != e0) {
      touch(t2);
      D[t2].Dep = e0;
    }
    bwd(d);
    bwd(t2);

    used--;
    activeDel(r2);
    freeAdd(r2);
    return true;
  }

  // Inter-route Or-opt 1..P.seg; accepts route-eliminating moves even if delta >= 0!
  bool tryMove(int u, int w, int wuKnown = -1) {
    const Dyn W = D[w], U = D[u];
    const int r = (int)W.rt, ru = (int)U.rt;
    if (r < 0 || ru < 0 || r == ru) return false;
    int load = Rload[r];
    if (load + TW[u].q > Q) return false;

    const int wu = wuKnown >= 0 ? wuKnown : dist(w, u);
    const StaticNode TU = TW[u];
    const int arr0 = W.Dep + wu;
    if (arr0 > TU.l) return false;
    int t = arr0 > TU.e ? arr0 : TU.e;

    const int x = (int)W.nx, p = (int)U.pv;
    const int Lx = D[x].L;
    const int dnW = (int)W.dn, dnP = (int)D[p].dn;
    const int ruCnt = Rcnt[ru];
    const int px = XY[p].x, py = XY[p].y;
    const int xx = XY[x].x, xy = XY[x].y;

    int v = u;
    int bestLen = 0, bestDelta = 0;
    for (int len = 1; len <= P.seg && isCust(v); len++) {
      const StaticNode TV = TW[v];
      load += TV.q;
      if (load > Q) break;
      const int depV = t + TV.s;
      const int vxTwLim = Lx - depV;
      if (vxTwLim < 0) break;

      const Dyn V = D[v];
      const int nv = (int)V.nx;
      const int dnV = (int)V.dn;
      const bool drops = (len == ruCnt);
      const int dnAll = dnP + dnV + dnW;

      int vxLim = vxTwLim;
      if (!drops) {
        const int dlLim = bestDelta - 1 - wu + dnAll;
        if (dlLim < vxLim) vxLim = dlLim;
      }
      if (vxLim >= 0) {
        const int64_t vdx = (int64_t)XY[v].x - xx, vdy = (int64_t)XY[v].y - xy;
        const int64_t sqVX = vdx * vdx + vdy * vdy;
        if (sqVX <= (int64_t)vxLim * vxLim + vxLim) {
          const int vx = exactSqrt(sqVX);
          if (drops) {
            const int64_t pdx = (int64_t)px - XY[nv].x, pdy = (int64_t)py - XY[nv].y;
            const int pnv = exactSqrt(pdx * pdx + pdy * pdy);
            bestDelta = pnv - dnAll + wu + vx;
            bestLen = len;
          } else {
            const int pnvLim = bestDelta - 1 - wu - vx + dnAll;
            if (pnvLim >= 0) {
              const int64_t pdx = (int64_t)px - XY[nv].x, pdy = (int64_t)py - XY[nv].y;
              const int64_t sqPNV = pdx * pdx + pdy * pdy;
              if (sqPNV <= (int64_t)pnvLim * pnvLim + pnvLim) {
                const int pnv = exactSqrt(sqPNV);
                bestDelta = pnv - dnAll + wu + vx;
                bestLen = len;
              }
            }
          }
        }
      }
      if (!isCust(nv)) break;
      const int nextArr = depV + dnV;
      if (nextArr > TW[nv].l) break;
      t = nextArr > TW[nv].e ? nextArr : TW[nv].e;
      v = nv;
    }
    if (!bestLen) return false;
    int seg[8];
    for (int i = 0, z = u; i < bestLen; i++, z = (int)D[z].nx) seg[i] = z;
    for (int i = 0; i < bestLen; i++) remove(seg[i]);
    int after = w;
    for (int i = 0; i < bestLen; i++) {
      insertAfter(seg[i], after);
      after = seg[i];
    }
    return true;
  }

  // Zero-sqrt fast inter-route 1-1 swap
  bool trySwap11(int u, int v) {
    const Dyn U = D[u], V = D[v];
    const int r1 = (int)U.rt, r2 = (int)V.rt;
    if (r1 < 0 || r2 < 0 || r1 == r2) return false;
    const StaticNode TU = TW[u], TV = TW[v];
    if (Rload[r1] - TU.q + TV.q > Q || Rload[r2] - TV.q + TU.q > Q) return false;

    const int pu = (int)U.pv, nu = (int)U.nx;
    const int pv = (int)V.pv, nv = (int)V.nx;
    const Dyn PU = D[pu], PV = D[pv];
    const int Lnu = D[nu].L, Lnv = D[nv].L;
    if (TV.e + TV.s > Lnu || TU.e + TU.s > Lnv) return false;

    const int d1Tw = (TV.l < Lnu - TV.s ? TV.l : Lnu - TV.s) - PU.Dep;
    const int d3Tw = (TU.l < Lnv - TU.s ? TU.l : Lnv - TU.s) - PV.Dep;
    if ((d1Tw | d3Tw) < 0) return false;

    const int base = (int)PU.dn + (int)U.dn + (int)PV.dn + (int)V.dn;
    const int d2TwMax = Lnu - TV.e - TV.s;
    const int d4TwMax = Lnv - TU.e - TU.s;

    const int vx = XY[v].x, vy = XY[v].y, ux = XY[u].x, uy = XY[u].y;
    const int dx1 = XY[pu].x - vx, dy1 = XY[pu].y - vy;
    const int lb1 = distLB_dxy(dx1, dy1);
    if (lb1 > d1Tw || lb1 >= base) return false;

    const int dx2 = vx - XY[nu].x, dy2 = vy - XY[nu].y;
    const int lb2 = distLB_dxy(dx2, dy2);
    if (lb2 > d2TwMax || lb1 + lb2 >= base) return false;

    const int dx3 = XY[pv].x - ux, dy3 = XY[pv].y - uy;
    const int lb3 = distLB_dxy(dx3, dy3);
    if (lb3 > d3Tw || lb1 + lb2 + lb3 >= base) return false;

    const int dx4 = ux - XY[nv].x, dy4 = uy - XY[nv].y;
    const int lb4 = distLB_dxy(dx4, dy4);
    if (lb4 > d4TwMax || lb1 + lb2 + lb3 + lb4 >= base) return false;

    const int d1Lim = d1Tw < (base - 1 - lb2 - lb3 - lb4) ? d1Tw : (base - 1 - lb2 - lb3 - lb4);
    const int64_t sq1 = (int64_t)dx1 * dx1 + (int64_t)dy1 * dy1;
    if (d1Lim < 0 || sq1 > (int64_t)d1Lim * d1Lim + d1Lim) return false;
    const int d1 = exactSqrt(sq1);

    const int arrV = PU.Dep + d1;
    const int tv = arrV > TV.e ? arrV : TV.e;
    const int d2Tw = Lnu - tv - TV.s;
    const int d2Lim = d2Tw < (base - 1 - d1 - lb3 - lb4) ? d2Tw : (base - 1 - d1 - lb3 - lb4);
    if (d2Lim < 0) return false;
    const int64_t sq2 = (int64_t)dx2 * dx2 + (int64_t)dy2 * dy2;
    if (sq2 > (int64_t)d2Lim * d2Lim + d2Lim) return false;
    const int d2 = exactSqrt(sq2);

    const int rem = base - 1 - d1 - d2;
    const int d3Lim = d3Tw < (rem - lb4) ? d3Tw : (rem - lb4);
    if (d3Lim < 0) return false;
    const int64_t sq3 = (int64_t)dx3 * dx3 + (int64_t)dy3 * dy3;
    if (sq3 > (int64_t)d3Lim * d3Lim + d3Lim) return false;
    const int d3 = exactSqrt(sq3);

    const int arrU = PV.Dep + d3;
    const int tu = arrU > TU.e ? arrU : TU.e;
    const int d4Tw = Lnv - tu - TU.s;
    const int d4Lim = d4Tw < (rem - d3) ? d4Tw : (rem - d3);
    if (d4Lim < 0) return false;
    const int64_t sq4 = (int64_t)dx4 * dx4 + (int64_t)dy4 * dy4;
    if (sq4 > (int64_t)d4Lim * d4Lim + d4Lim) return false;
    const int d4 = exactSqrt(sq4);

    remove(u);
    remove(v);
    insertAfterKnown(v, pu, d1, d2);
    insertAfterKnown(u, pv, d3, d4);
    return true;
  }

  // Inter-route CROSS-exchange (1..2 x 1..2)
  bool tryCross(int u, int v, int uvKnown = -1) {
    if (!isCust(v)) return false;
    const Dyn U = D[u], V = D[v];
    const int r1 = (int)U.rt, r2 = (int)V.rt;
    if (r1 < 0 || r2 < 0 || r1 == r2) return false;
    const int x = (int)U.nx;
    if (!isCust(x)) return false;
    const int pv = (int)V.pv;
    const int uv = uvKnown >= 0 ? uvKnown : dist(u, v);

    const int arrV = U.Dep + uv;
    if (arrV > TW[v].l) return false;

    const int dnU = (int)U.dn, dnPv = (int)D[pv].dn;
    const int pvxCut = (dnU > dnPv ? dnU : dnPv) + dnU + dnPv - uv - 1;
    const int pvxTw = TW[x].l - D[pv].Dep;
    const int pvxLim = pvxCut < pvxTw ? pvxCut : pvxTw;
    if (pvxLim < 0) return false;
    const int64_t sqPvx = sqdist(pv, x);
    if (sqPvx > (int64_t)pvxLim * pvxLim + pvxLim) return false;
    const int pvx = exactSqrt(sqPvx);

    int A[2], B[2], na = 0, nb = 0;
    for (int z = x; na < 2 && isCust(z); z = (int)D[z].nx) A[na++] = z;
    for (int z = v; nb < 2 && isCust(z); z = (int)D[z].nx) B[nb++] = z;

    int depB[2];
    depB[0] = (arrV > TW[B[0]].e ? arrV : TW[B[0]].e) + TW[B[0]].s;
    if (nb == 2) {
      int a1 = depB[0] + (int)D[B[0]].dn;
      if (a1 > TW[B[1]].l) nb = 1;
      else depB[1] = (a1 > TW[B[1]].e ? a1 : TW[B[1]].e) + TW[B[1]].s;
    }
    int depA[2];
    int arrX = D[pv].Dep + pvx;
    depA[0] = (arrX > TW[A[0]].e ? arrX : TW[A[0]].e) + TW[A[0]].s;
    if (na == 2) {
      int a1 = depA[0] + (int)D[A[0]].dn;
      if (a1 > TW[A[1]].l) na = 1;
      else depA[1] = (a1 > TW[A[1]].e ? a1 : TW[A[1]].e) + TW[A[1]].s;
    }
    if (na == 1 && nb == 1) return false;

    const int rl1 = Rload[r1], rl2 = Rload[r2];
    int best = 0, bi = 0, bj = 0, qa = 0;
    for (int i = 1; i <= na; i++) {
      const int al = A[i - 1], an = (int)D[al].nx;
      const int dnAl = (int)D[al].dn, Lan = D[an].L;
      qa += TW[al].q;
      int qb = 0;
      for (int j = 1; j <= nb; j++) {
        const int bl = B[j - 1], bn = (int)D[bl].nx;
        qb += TW[bl].q;
        if (i == 1 && j == 1) continue;
        if (rl1 - qa + qb > Q || rl2 - qb + qa > Q) continue;
        const int dBlAnTw = Lan - depB[j - 1];
        const int dAlBnTw = D[bn].L - depA[i - 1];
        if ((dBlAnTw | dAlBnTw) < 0) continue;

        const int dnSum = dnU + dnAl + dnPv + (int)D[bl].dn;
        const int remLim = best - 1 - uv - pvx + dnSum;
        if (remLim < 0) continue;

        const int dx1 = XY[bl].x - XY[an].x, dy1 = XY[bl].y - XY[an].y;
        const int lb1 = distLB_dxy(dx1, dy1);
        if (lb1 > dBlAnTw || lb1 > remLim) continue;
        const int dx2 = XY[al].x - XY[bn].x, dy2 = XY[al].y - XY[bn].y;
        const int lb2 = distLB_dxy(dx2, dy2);
        if (lb2 > dAlBnTw || lb1 + lb2 > remLim) continue;

        const int lim1 = dBlAnTw < (remLim - lb2) ? dBlAnTw : (remLim - lb2);
        const int64_t sq1 = (int64_t)dx1 * dx1 + (int64_t)dy1 * dy1;
        if (lim1 < 0 || sq1 > (int64_t)lim1 * lim1 + lim1) continue;
        const int dBlAn = exactSqrt(sq1);

        const int lim2 = dAlBnTw < (remLim - dBlAn) ? dAlBnTw : (remLim - dBlAn);
        const int64_t sq2 = (int64_t)dx2 * dx2 + (int64_t)dy2 * dy2;
        if (lim2 < 0 || sq2 > (int64_t)lim2 * lim2 + lim2) continue;
        const int dAlBn = exactSqrt(sq2);

        best = uv + dBlAn + pvx + dAlBn - dnSum;
        bi = i;
        bj = j;
      }
    }
    if (!bi) return false;
    for (int k = 0; k < bj; k++) remove(B[k]);
    for (int k = 0; k < bi; k++) remove(A[k]);
    for (int k = 0, a = u; k < bj; k++) insertAfter(B[k], a), a = B[k];
    for (int k = 0, a = pv; k < bi; k++) insertAfter(A[k], a), a = A[k];
    return true;
  }

  // Intra-route 2-opt: reverse segment [b .. c]
  bool tryIntra2opt(int a, int c, int acKnown = -1) {
    const Dyn A = D[a], C = D[c];
    const int r = (int)A.rt;
    if (r < 0 || (int)C.rt != r || a == c) return false;
    const int b = (int)A.nx;
    if (!isCust(b) || b == c) return false;
    const int d = (int)C.nx;
    const int ac = acKnown >= 0 ? acKnown : dist(a, c);
    const int arrC = A.Dep + ac;
    if (arrC > TW[c].l) return false;

    const int dnSum = (int)A.dn + (int)C.dn;
    const int bdLim = dnSum - ac - 1;
    if (bdLim < 0) return false;
    const int64_t sqBD = sqdist(b, d);
    if (sqBD > (int64_t)bdLim * bdLim + bdLim) return false;

    int seg[28];
    int len = 0;
    for (int z = b; isCust(z) && len < 26; z = (int)D[z].nx) {
      seg[len++] = z;
      if (z == c) break;
    }
    if (len < 2 || seg[len - 1] != c) return false;

    int t = arrC > TW[c].e ? arrC : TW[c].e;
    for (int k = len - 1; k >= 1; k--) {
      const int u = seg[k], v = seg[k - 1];
      const int arr = t + TW[u].s + (int)D[v].dn;
      if (arr > TW[v].l) return false;
      t = arr > TW[v].e ? arr : TW[v].e;
    }
    const int bdTwLim = D[d].L - t - TW[b].s;
    if (bdTwLim < 0 || sqBD > (int64_t)bdTwLim * bdTwLim + bdTwLim) return false;
    const int bd = exactSqrt(sqBD);
    const int delta = ac + bd - dnSum;

    uint16_t oldDn[28];
    for (int k = 0; k < len - 1; k++) oldDn[k] = D[seg[k]].dn;
    touchR((int)D[a].rt);
    touch(a);
    touch(d);
    for (int k = 0; k < len; k++) touch(seg[k]);

    D[a].nx = (uint16_t)c;
    D[a].dn = (uint16_t)ac;
    D[c].pv = (uint16_t)a;
    for (int k = len - 1; k >= 1; k--) {
      int u = seg[k], v = seg[k - 1];
      D[u].nx = (uint16_t)v;
      D[v].pv = (uint16_t)u;
      D[u].dn = oldDn[k - 1];
    }
    D[b].nx = (uint16_t)d;
    D[b].dn = (uint16_t)bd;
    D[d].pv = (uint16_t)b;
    total += delta;

    int curDep = D[a].Dep, prevDn = ac;
    for (int k = len - 1; k >= 0; k--) {
      int u = seg[k];
      int arr = curDep + prevDn;
      curDep = (arr > TW[u].e ? arr : TW[u].e) + TW[u].s;
      D[u].Dep = curDep;
      prevDn = (int)D[u].dn;
    }
    fwd(b);
    int curL = D[d].L;
    for (int k = 0; k < len; k++) {
      int u = seg[k];
      int candL = curL - (int)D[u].dn - TW[u].s;
      curL = TW[u].l < candL ? TW[u].l : candL;
      D[u].L = curL;
    }
    bwd(c);
    return true;
  }

  // Exact intra-route 1-relocate
  bool tryIntraReloc(int u, int w, int wuKnown = -1) {
    const Dyn U = D[u], W = D[w];
    const int r = (int)U.rt;
    if (r < 0 || (int)W.rt != r || w == u || (int)U.pv == w) return false;
    const int p = (int)U.pv, x = (int)U.nx, y = (int)W.nx;
    const int wu = wuKnown >= 0 ? wuKnown : dist(w, u);
    const int base = (int)D[p].dn + (int)U.dn + (int)W.dn - wu - 1;
    if (base < 0) return false;

    const int dx1 = XY[p].x - XY[x].x, dy1 = XY[p].y - XY[x].y;
    const int lb1 = distLB_dxy(dx1, dy1);
    if (lb1 > base) return false;
    const int dx2 = XY[u].x - XY[y].x, dy2 = XY[u].y - XY[y].y;
    const int lb2 = distLB_dxy(dx2, dy2);
    if (lb1 + lb2 > base) return false;

    const int lim1 = base - lb2;
    const int64_t sqPX = (int64_t)dx1 * dx1 + (int64_t)dy1 * dy1;
    if (sqPX > (int64_t)lim1 * lim1 + lim1) return false;
    const int px = exactSqrt(sqPX);

    const int lim2 = base - px;
    if (lim2 < 0) return false;
    const int64_t sqUY = (int64_t)dx2 * dx2 + (int64_t)dy2 * dy2;
    if (sqUY > (int64_t)lim2 * lim2 + lim2) return false;
    const int uy = exactSqrt(sqUY);

    bool uBeforeW = false, found = false;
    int z = x;
    for (int step = 0; step < 32 && z != NONE; step++, z = (int)D[z].nx) {
      if (z == w) {
        uBeforeW = true;
        found = true;
        break;
      }
    }
    if (!found) {
      z = p;
      for (int step = 0; step < 32 && z != NONE; step++, z = (int)D[z].pv) {
        if (z == w) {
          uBeforeW = false;
          found = true;
          break;
        }
      }
    }
    if (!found) return false;

    if (!uBeforeW) {
      int arr = W.Dep + wu;
      if (arr > TW[u].l) return false;
      int dep = (arr > TW[u].e ? arr : TW[u].e) + TW[u].s;
      int dq = uy;
      for (int q = y; q != u; q = (int)D[q].nx) {
        arr = dep + dq;
        if (arr > TW[q].l) return false;
        dep = (arr > TW[q].e ? arr : TW[q].e) + TW[q].s;
        dq = (int)D[q].dn;
      }
      if (dep + px > D[x].L) return false;
    } else {
      int arr = D[p].Dep + px;
      if (arr > TW[x].l) return false;
      int dep = (arr > TW[x].e ? arr : TW[x].e) + TW[x].s;
      for (int q = x; q != w;) {
        int nq = (int)D[q].nx;
        arr = dep + (int)D[q].dn;
        if (arr > TW[nq].l) return false;
        dep = (arr > TW[nq].e ? arr : TW[nq].e) + TW[nq].s;
        q = nq;
      }
      arr = dep + wu;
      if (arr > TW[u].l) return false;
      dep = (arr > TW[u].e ? arr : TW[u].e) + TW[u].s;
      if (dep + uy > D[y].L) return false;
    }
    remove(u);
    insertAfterKnown(u, w, wu, uy);
    return true;
  }

  // ============================================================================
  // DEEP EJECTION CHAINS (DEPTH 1-3, NAGATA & BRAYSY) ON ZERO-SQRT SoA ENGINE
  // ============================================================================

  // Generates exact single-customer ejection moves (insert c after a on route r,
  // eject u != a on route r), keeping route r 100% feasible (TW + capacity).
  // Combines:
  //   Case 1a/1b/1c: Adjacent replacement (u == D[a].nx) -- resolves TW &/or capacity.
  //   Case 2: Non-adjacent capacity ejection (u != a, b) when a->c->b is TW-feasible
  //           and pDist(pv(u), nx(u)) <= dn(pv(u)) + s[u] + dn(u) (exact monotonicity!).
  int genSingleEjectMoves(int c, int f1, int f2, int f3, EjectMove* out, int maxOut,
                          const vector<uint32_t>* wPtr, bool distMode,
                          int maxDelta = INF_SCORE) {
    const StaticNode TC = TW[c];
    const int qc = TC.q, ce = TC.e, cl = TC.l, cs = TC.s;
    const int cx = XY[c].x, cy = XY[c].y;
    const Dyn* __restrict dArr = D.data();
    const XY16* __restrict xyArr = XY.data();
    const int32_t* __restrict rldArr = Rload.data();

    EjectMove buf[48];
    int cnt = 0;

    auto pushMove = [&](int r, int a, int u, int ac, int cb, int delta) {
      if (delta > maxDelta) return;
      int sc;
      if (distMode) {
        sc = delta;
      } else {
        uint32_t wv = wPtr ? std::min(100000u, (*wPtr)[u]) : 1u;
        int tw = TW[u].l - TW[u].e;
        sc = (int)wv * 120 + (TW[u].q >> 3) + (delta >> 2) - (tw >> 4);
      }
      for (int i = 0; i < cnt; i++) {
        if (buf[i].r == r && buf[i].u == u) {
          if (sc < buf[i].score) buf[i] = EjectMove{r, a, u, ac, cb, delta, sc};
          return;
        }
      }
      if (cnt < 48) {
        buf[cnt++] = EjectMove{r, a, u, ac, cb, delta, sc};
      } else {
        int wi = 0;
        for (int i = 1; i < 48; i++)
          if (buf[i].score > buf[wi].score) wi = i;
        if (sc < buf[wi].score) buf[wi] = EjectMove{r, a, u, ac, cb, delta, sc};
      }
    };

    // Case 1a: Adjacent replacement u = D[a].nx from spatio-temporal neighbors
    {
      const int nl = std::min(distMode ? 18 : 24, K);
      const Nbr* __restrict nb = nbr.data() + (size_t)c * K;
      for (int k = 1; k < nl; k++) {
        const int u = nb[k].id;
        const Dyn U = dArr[u];
        const int r = (int)U.rt;
        if (r < 0 || r == f1 || r == f2 || r == f3) continue;
        if (rldArr[r] - TW[u].q + qc > Q) continue;
        const int a = (int)U.pv, b = (int)U.nx;
        const Dyn A = dArr[a];
        const int Lb = dArr[b].L;
        if (A.Dep > cl || ce + cs > Lb) continue;
        const int acTwLim = (cl < Lb - cs ? cl : Lb - cs) - A.Dep;
        if (acTwLim < 0) continue;
        const int64_t adx = (int64_t)cx - xyArr[a].x, ady = (int64_t)cy - xyArr[a].y;
        const int64_t sqAC = adx * adx + ady * ady;
        if (sqAC > (int64_t)acTwLim * acTwLim + acTwLim) continue;
        const int cbTwMax = Lb - ce - cs;
        const int64_t bdx = (int64_t)cx - xyArr[b].x, bdy = (int64_t)cy - xyArr[b].y;
        const int64_t sqCB = bdx * bdx + bdy * bdy;
        if (sqCB > (int64_t)cbTwMax * cbTwMax + cbTwMax) continue;
        const int ac = exactSqrt(sqAC);
        const int arr = A.Dep + ac;
        const int depC = (arr > ce ? arr : ce) + cs;
        const int cbTwLim = Lb - depC;
        const int dnOld = (int)A.dn + (int)U.dn;
        int cbLim = cbTwLim;
        if (maxDelta < INF_SCORE) {
          int dlLim = maxDelta - ac + dnOld;
          if (dlLim < cbLim) cbLim = dlLim;
        }
        if (cbLim < 0 || sqCB > (int64_t)cbLim * cbLim + cbLim) continue;
        const int cb = exactSqrt(sqCB);
        pushMove(r, a, u, ac, cb, ac + cb - dnOld);
      }
    }

    // Case 1b: Directed predecessor-blocked replacement (a -> c -> D[u].nx, eject u=D[a].nx)
    {
      const int pc1 = std::min(distMode ? 14 : 18, predCnt[c]);
      const Nbr* __restrict pn1 = predNbr.data() + (size_t)c * Kd;
      for (int k = 0; k < pc1; k++) {
        const int a = pn1[k].id;
        const Dyn A = dArr[a];
        const int r = (int)A.rt;
        if (r < 0 || r == f1 || r == f2 || r == f3) continue;
        const int u = (int)A.nx;
        if (!isCust(u) || rldArr[r] - TW[u].q + qc > Q) continue;
        const int ac = pn1[k].d;
        const int arr = A.Dep + ac;
        if (arr > cl) continue;
        const int depC = (arr > ce ? arr : ce) + cs;
        const Dyn U = dArr[u];
        const int b = (int)U.nx;
        const int dnOld = (int)A.dn + (int)U.dn;
        int cbLim = dArr[b].L - depC;
        if (maxDelta < INF_SCORE) {
          int dlLim = maxDelta - ac + dnOld;
          if (dlLim < cbLim) cbLim = dlLim;
        }
        if (cbLim < 0) continue;
        const int64_t bdx = (int64_t)cx - xyArr[b].x, bdy = (int64_t)cy - xyArr[b].y;
        const int64_t sqCB = bdx * bdx + bdy * bdy;
        if (sqCB > (int64_t)cbLim * cbLim + cbLim) continue;
        const int cb = exactSqrt(sqCB);
        pushMove(r, a, u, ac, cb, ac + cb - dnOld);
      }
    }

    // Case 1c: Directed successor-blocked replacement (D[u].pv -> c -> b, eject u=D[b].pv)
    {
      const int sc1 = std::min(distMode ? 14 : 18, succCnt[c]);
      const Nbr* __restrict sn1 = succNbr.data() + (size_t)c * Kd;
      for (int k = 0; k < sc1; k++) {
        const int b = sn1[k].id;
        const Dyn B = dArr[b];
        const int r = (int)B.rt;
        if (r < 0 || r == f1 || r == f2 || r == f3) continue;
        const int u = (int)B.pv;
        if (!isCust(u) || rldArr[r] - TW[u].q + qc > Q) continue;
        const int cb = sn1[k].d;
        const int maxArrB = B.L - cs - cb;
        if (ce > maxArrB) continue;
        const Dyn U = dArr[u];
        const int a = (int)U.pv;
        const Dyn A = dArr[a];
        const int maxStart = cl < maxArrB ? cl : maxArrB;
        const int dnOld = (int)A.dn + (int)U.dn;
        int acLim = maxStart - A.Dep;
        if (maxDelta < INF_SCORE) {
          int dlLim = maxDelta - cb + dnOld;
          if (dlLim < acLim) acLim = dlLim;
        }
        if (acLim < 0) continue;
        const int64_t adx = (int64_t)cx - xyArr[a].x, ady = (int64_t)cy - xyArr[a].y;
        const int64_t sqAC = adx * adx + ady * ady;
        if (sqAC > (int64_t)acLim * acLim + acLim) continue;
        const int ac = exactSqrt(sqAC);
        pushMove(r, a, u, ac, cb, ac + cb - dnOld);
      }
    }

    // Case 2: Non-adjacent capacity ejection on routes where a->c->b is TW-feasible
    if (++ejEpoch == 0) {
      std::fill(ejRtSeen.begin(), ejRtSeen.end(), 0);
      ejEpoch = 1;
    }
    const uint32_t mark = ejEpoch;

    auto checkNonAdjAt = [&](int a, int ac, int r) {
      const int need = rldArr[r] + qc - Q;
      if (need <= 0 || need > maxQ) return;
      const Dyn A = dArr[a];
      const int arr = A.Dep + ac;
      if (arr > cl) return;
      const int depC = (arr > ce ? arr : ce) + cs;
      const int b = (int)A.nx;
      const int cbTwLim = dArr[b].L - depC;
      if (cbTwLim < 0) return;
      const int64_t bdx = (int64_t)cx - xyArr[b].x, bdy = (int64_t)cy - xyArr[b].y;
      const int64_t sqCB = bdx * bdx + bdy * bdy;
      if (sqCB > (int64_t)cbTwLim * cbTwLim + cbTwLim) return;
      const int cb = exactSqrt(sqCB);
      const int insDelta = ac + cb - (int)A.dn;

      int bestU = -1, bestUDelta = 0, bestUScore = INF_SCORE;
      const int tr = T(r);
      for (int u = (int)dArr[S(r)].nx; u != tr; u = (int)dArr[u].nx) {
        if (u == a || u == b || TW[u].q < need) continue;
        const Dyn U = dArr[u];
        const int pu = (int)U.pv, nu = (int)U.nx;
        const int oldPair = (int)dArr[pu].dn + (int)U.dn;
        const int monoLim = oldPair + TW[u].s;
        int dpnLim = monoLim;
        if (maxDelta < INF_SCORE) {
          int dlLim = maxDelta - insDelta + oldPair;
          if (dlLim < dpnLim) dpnLim = dlLim;
        }
        if (dpnLim < 0) continue;
        const int64_t sqPN = sqdist(pu, nu);
        if (sqPN > (int64_t)dpnLim * dpnLim + dpnLim) continue;
        const int dpn = exactSqrt(sqPN);
        const int del = insDelta + (dpn - oldPair);
        if (del > maxDelta) continue;
        const int sc = distMode
                           ? del
                           : (int)(wPtr ? std::min(100000u, (*wPtr)[u]) : 1u) * 120 +
                                 (TW[u].q >> 3) + (del >> 2);
        if (sc < bestUScore) {
          bestUScore = sc;
          bestU = u;
          bestUDelta = del;
        }
      }
      if (bestU > 0) pushMove(r, a, bestU, ac, cb, bestUDelta);
    };

    {
      const int pc = std::min(distMode ? 12 : 16, predCnt[c]);
      const Nbr* __restrict pn = predNbr.data() + (size_t)c * Kd;
      for (int k = 0; k < pc; k++) {
        const int a = pn[k].id, r = (int)dArr[a].rt;
        if (r < 0 || r == f1 || r == f2 || r == f3 || rldArr[r] + qc <= Q) continue;
        if (ejRtSeen[r] == mark) continue;
        ejRtSeen[r] = mark;
        checkNonAdjAt(a, pn[k].d, r);
      }
    }
    {
      const int scCnt = std::min(distMode ? 10 : 12, succCnt[c]);
      const Nbr* __restrict sn = succNbr.data() + (size_t)c * Kd;
      for (int k = 0; k < scCnt; k++) {
        const int b = sn[k].id, r = (int)dArr[b].rt;
        if (r < 0 || r == f1 || r == f2 || r == f3 || rldArr[r] + qc <= Q) continue;
        if (ejRtSeen[r] == mark) continue;
        ejRtSeen[r] = mark;
        const int a = (int)dArr[b].pv;
        if (dArr[a].Dep > cl) continue;
        checkNonAdjAt(a, pDist(a, c), r);
      }
    }

    int ret = std::min(cnt, maxOut);
    if (cnt > 1) {
      std::sort(buf, buf + cnt,
                [](const EjectMove& x, const EjectMove& y) { return x.score < y.score; });
    }
    for (int i = 0; i < ret; i++) out[i] = buf[i];
    return ret;
  }

  // Depth 1-3 Feasible Ejection Chain (Nagata & Braysy) to insert uninserted customer c0
  // with ZERO net increase in absent (purely shrinks |absent| by 1!).
  bool tryFeasibleEjectionChain(int c0, int maxDepth, const vector<uint32_t>* wPtr,
                                int forbidInitRt = -1, bool distMode = false) {
    tick(OP_CHAIN);
    EjectMove m1[18];
    int n1 = genSingleEjectMoves(c0, forbidInitRt, -1, -1, m1, distMode ? 12 : 16, wPtr,
                                 distMode);
    if (n1 == 0) return false;

    // --- Depth 1 closing: c0 -> r1 (eject u1) -> r2 ---
    int bestI = -1, bestAfter1 = -1, bestAc1 = 0, bestCb1 = 0, bestTot1 = INF_SCORE;
    for (int i = 0; i < n1; i++) {
      int aClose, dClose, acC, cbC;
      if (findInsertionExactNoBlink(m1[i].u, m1[i].r, forbidInitRt, -1, aClose, dClose,
                                    acC, cbC, 24)) {
        int tot = m1[i].delta + dClose;
        if (tot < bestTot1) {
          bestTot1 = tot;
          bestI = i;
          bestAfter1 = aClose;
          bestAc1 = acC;
          bestCb1 = cbC;
          if (!distMode) break;
        }
      }
    }
    if (bestI >= 0) {
      remove(m1[bestI].u);
      insertAfterKnown(c0, m1[bestI].a, m1[bestI].ac, m1[bestI].cb);
      insertAfterKnown(m1[bestI].u, bestAfter1, bestAc1, bestCb1);
      st.ejFleetD1++;
      return true;
    }
    if (maxDepth < 2) return false;

    // --- Depth 2 closing: c0 -> r1 (u1) -> r2 (u2) -> r3 ---
    struct State2 {
      EjectMove m1, m2;
      int score;
    };
    State2 beam2[14];
    int nb2 = 0;
    int w1 = std::min(n1, distMode ? 6 : 8);
    for (int i = 0; i < w1; i++) {
      EjectMove m2[12];
      int n2 = genSingleEjectMoves(m1[i].u, m1[i].r, forbidInitRt, -1, m2,
                                   distMode ? 7 : 9, wPtr, distMode);
      for (int j = 0; j < n2; j++) {
        int aClose, dClose, acC, cbC;
        if (findInsertionExactNoBlink(m2[j].u, m1[i].r, m2[j].r, forbidInitRt, aClose,
                                      dClose, acC, cbC, 20)) {
          remove(m1[i].u);
          insertAfterKnown(c0, m1[i].a, m1[i].ac, m1[i].cb);
          remove(m2[j].u);
          insertAfterKnown(m1[i].u, m2[j].a, m2[j].ac, m2[j].cb);
          insertAfterKnown(m2[j].u, aClose, acC, cbC);
          st.ejFleetD2++;
          return true;
        }
        if (maxDepth >= 3) {
          int sc = m2[j].score + (m1[i].score >> 2);
          if (nb2 < 12) {
            beam2[nb2++] = State2{m1[i], m2[j], sc};
          } else {
            int wi = 0;
            for (int t = 1; t < 12; t++)
              if (beam2[t].score > beam2[wi].score) wi = t;
            if (sc < beam2[wi].score) beam2[wi] = State2{m1[i], m2[j], sc};
          }
        }
      }
    }
    if (maxDepth < 3 || nb2 == 0) return false;

    // --- Depth 3 closing: c0 -> r1 (u1) -> r2 (u2) -> r3 (u3) -> r4 ---
    std::sort(beam2, beam2 + nb2,
              [](const State2& x, const State2& y) { return x.score < y.score; });
    for (int b = 0; b < nb2; b++) {
      const EjectMove& s1 = beam2[b].m1;
      const EjectMove& s2 = beam2[b].m2;
      EjectMove m3[8];
      int n3 = genSingleEjectMoves(s2.u, s1.r, s2.r, forbidInitRt, m3, 7, wPtr, distMode);
      for (int k = 0; k < n3; k++) {
        int aClose, dClose, acC, cbC;
        if (findInsertionExactNoBlink(m3[k].u, s1.r, s2.r, m3[k].r, aClose, dClose,
                                      acC, cbC, 18, forbidInitRt)) {
          remove(s1.u);
          insertAfterKnown(c0, s1.a, s1.ac, s1.cb);
          remove(s2.u);
          insertAfterKnown(s1.u, s2.a, s2.ac, s2.cb);
          remove(m3[k].u);
          insertAfterKnown(s2.u, m3[k].a, m3[k].ac, m3[k].cb);
          insertAfterKnown(m3[k].u, aClose, acC, cbC);
          st.ejFleetD3++;
          return true;
        }
      }
    }
    return false;
  }

  // Closing insertion helper for Distance Ejection Chains (supports BOTH open paths
  // into any untouched route AND cyclic transfers back into r0 after removing u0!).
  bool findDistCloseInsertion(int u, int f1, int f2, int f3, int r0, int u0, int p0,
                              int n0, int d_p0n0, bool allowCyclicR0, int& outAfter,
                              int& outDelta, int& outAc, int& outCb,
                              bool& outIsCyclic) const {
    outAfter = -1;
    outDelta = INF_SCORE;
    outAc = 0;
    outCb = 0;
    outIsCyclic = false;
    const StaticNode TU = TW[u];
    const int ue = TU.e, ul = TU.l, us = TU.s, qu = TU.q, qLim = Q - qu;
    const int ux = XY[u].x, uy = XY[u].y;
    const Dyn* __restrict dArr = D.data();
    const XY16* __restrict xyArr = XY.data();
    const int32_t* __restrict rldArr = Rload.data();

    // 1. Open path closing into untouched routes != {r0, f1, f2, f3}
    const int pc = std::min(20, predCnt[u]);
    const Nbr* __restrict pn = predNbr.data() + (size_t)u * Kd;
    for (int k = 0; k < pc; k++) {
      const int a = pn[k].id;
      const Dyn A = dArr[a];
      const int r = (int)A.rt;
      const int ac = pn[k].d;
      const int arr = A.Dep + ac;
      if (r < 0 || r == r0 || r == f1 || r == f2 || r == f3 || arr > ul ||
          rldArr[r] > qLim)
        continue;
      const int depU = (arr > ue ? arr : ue) + us;
      const int b = (int)A.nx;
      const int twLim = dArr[b].L - depU;
      const int scLim = outDelta - 1 - ac + (int)A.dn;
      const int cbLim = twLim < scLim ? twLim : scLim;
      if (cbLim < 0) continue;
      const int64_t dx = (int64_t)ux - xyArr[b].x, dy = (int64_t)uy - xyArr[b].y;
      const int64_t sq = dx * dx + dy * dy;
      if (sq > (int64_t)cbLim * cbLim + cbLim) continue;
      const int cb = exactSqrt(sq);
      outDelta = ac + cb - (int)A.dn;
      outAfter = a;
      outAc = ac;
      outCb = cb;
      outIsCyclic = false;
    }

    const int sc = std::min(20, succCnt[u]);
    const Nbr* __restrict sn = succNbr.data() + (size_t)u * Kd;
    for (int k = 0; k < sc; k++) {
      const int b = sn[k].id;
      const Dyn B = dArr[b];
      const int r = (int)B.rt;
      const int cb = sn[k].d;
      const int maxArrB = B.L - us - cb;
      if (r < 0 || r == r0 || r == f1 || r == f2 || r == f3 || ue > maxArrB ||
          rldArr[r] > qLim)
        continue;
      const int a = (int)B.pv;
      const Dyn A = dArr[a];
      const int maxStart = ul < maxArrB ? ul : maxArrB;
      const int twLim = maxStart - A.Dep;
      const int scLim = outDelta - 1 - cb + (int)A.dn;
      const int acLim = twLim < scLim ? twLim : scLim;
      if (acLim < 0) continue;
      const int64_t dx = (int64_t)ux - xyArr[a].x, dy = (int64_t)uy - xyArr[a].y;
      const int64_t sq = dx * dx + dy * dy;
      if (sq > (int64_t)acLim * acLim + acLim) continue;
      const int ac = exactSqrt(sq);
      outDelta = ac + cb - (int)A.dn;
      outAfter = a;
      outAc = ac;
      outCb = cb;
      outIsCyclic = false;
    }

    // 2. Cyclic transfer closing back into r0 (after removing u0 from r0!)
    if (allowCyclicR0 && rldArr[r0] - TW[u0].q + qu <= Q) {
      // 2a. Exact gap (p0, n0) where u0 was removed
      const int depP0 = dArr[p0].Dep, Ln0 = dArr[n0].L;
      if (depP0 <= ul && ue + us <= Ln0) {
        const int acTwLim = (ul < Ln0 - us ? ul : Ln0 - us) - depP0;
        if (acTwLim >= 0) {
          const int64_t adx = (int64_t)ux - xyArr[p0].x, ady = (int64_t)uy - xyArr[p0].y;
          const int64_t sqAC = adx * adx + ady * ady;
          if (sqAC <= (int64_t)acTwLim * acTwLim + acTwLim) {
            const int ac = exactSqrt(sqAC);
            const int arr = depP0 + ac;
            const int depU = (arr > ue ? arr : ue) + us;
            const int twLim = Ln0 - depU;
            const int scLim = outDelta - 1 - ac + d_p0n0;
            const int cbLim = twLim < scLim ? twLim : scLim;
            if (cbLim >= 0) {
              const int64_t bdx = (int64_t)ux - xyArr[n0].x, bdy = (int64_t)uy - xyArr[n0].y;
              const int64_t sqCB = bdx * bdx + bdy * bdy;
              if (sqCB <= (int64_t)cbLim * cbLim + cbLim) {
                const int cb = exactSqrt(sqCB);
                outDelta = ac + cb - d_p0n0;
                outAfter = p0;
                outAc = ac;
                outCb = cb;
                outIsCyclic = true;
              }
            }
          }
        }
      }
      // 2b. Any other slot (a, b) on r0 (a != p0 && a != u0): guaranteed TW-feasible
      //     with old Dep[a], L[b] because d_p0n0 <= D[p0].dn + s[u0] + D[u0].dn!
      for (int k = 0; k < pc; k++) {
        const int a = pn[k].id;
        if ((int)dArr[a].rt != r0 || a == p0 || a == u0) continue;
        const Dyn A = dArr[a];
        const int ac = pn[k].d;
        const int arr = A.Dep + ac;
        if (arr > ul) continue;
        const int depU = (arr > ue ? arr : ue) + us;
        const int b = (int)A.nx;
        const int twLim = dArr[b].L - depU;
        const int scLim = outDelta - 1 - ac + (int)A.dn;
        const int cbLim = twLim < scLim ? twLim : scLim;
        if (cbLim < 0) continue;
        const int64_t dx = (int64_t)ux - xyArr[b].x, dy = (int64_t)uy - xyArr[b].y;
        const int64_t sq = dx * dx + dy * dy;
        if (sq > (int64_t)cbLim * cbLim + cbLim) continue;
        const int cb = exactSqrt(sq);
        outDelta = ac + cb - (int)A.dn;
        outAfter = a;
        outAc = ac;
        outCb = cb;
        outIsCyclic = true;
      }
      for (int k = 0; k < sc; k++) {
        const int b = sn[k].id;
        if ((int)dArr[b].rt != r0) continue;
        const Dyn B = dArr[b];
        const int a = (int)B.pv;
        if (a == p0 || a == u0) continue;
        const int cb = sn[k].d;
        const int maxArrB = B.L - us - cb;
        if (ue > maxArrB) continue;
        const Dyn A = dArr[a];
        const int maxStart = ul < maxArrB ? ul : maxArrB;
        const int twLim = maxStart - A.Dep;
        const int scLim = outDelta - 1 - cb + (int)A.dn;
        const int acLim = twLim < scLim ? twLim : scLim;
        if (acLim < 0) continue;
        const int64_t dx = (int64_t)ux - xyArr[a].x, dy = (int64_t)uy - xyArr[a].y;
        const int64_t sq = dx * dx + dy * dy;
        if (sq > (int64_t)acLim * acLim + acLim) continue;
        const int ac = exactSqrt(sq);
        outDelta = ac + cb - (int)A.dn;
        outAfter = a;
        outAc = ac;
        outCb = cb;
        outIsCyclic = true;
      }
    }
    return outAfter >= 0;
  }

  // Improving Distance Ejection Chain (Depth 1-3: open paths & 2/3/4-route cyclic transfers)
  bool tryDistEjectionChain(int u0, int maxDepth = 3) {
    tick(OP_DISTCH);
    const int r0 = (int)D[u0].rt;
    if (r0 < 0) return false;
    const int p0 = (int)D[u0].pv, n0 = (int)D[u0].nx;
    const int oldDn0 = (int)D[p0].dn + (int)D[u0].dn;
    const int d_p0n0 = pDist(p0, n0);
    // Exact monotonicity guard so removing u0 cannot violate TW on r0
    if (d_p0n0 > oldDn0 + TW[u0].s) return false;

    const bool dropsR0 = (Rcnt[r0] == 1);
    const bool allowCyc = !dropsR0;
    const int d0 = d_p0n0 - oldDn0;  // <= 0 saving from removing u0

    // Level 1: insert u0 into r1 != r0, eject u1
    int cap1 = dropsR0 ? INF_SCORE : (25 - d0);
    EjectMove m1[14];
    int n1 = genSingleEjectMoves(u0, r0, -1, -1, m1, 12, nullptr, true, cap1);
    if (n1 == 0) return false;

    int bestDepth = 0, bestDelta = 0, bestCloseA = -1, bestCloseAc = 0, bestCloseCb = 0;
    bool bestIsCyc = false;
    EjectMove bm1{}, bm2{}, bm3{};

    // --- Depth 1 closing (r0->r1->r2 or generalized 2-cycle r0->r1->r0) ---
    for (int i = 0; i < n1; i++) {
      int d1 = d0 + m1[i].delta;
      if (!dropsR0 && d1 >= bestDelta) continue;
      int aClose, cDelta, cAc, cCb;
      bool isCyc = false;
      if (findDistCloseInsertion(m1[i].u, m1[i].r, -1, -1, r0, u0, p0, n0, d_p0n0,
                                 allowCyc, aClose, cDelta, cAc, cCb, isCyc)) {
        int tot = d1 + cDelta;
        if (dropsR0 || tot < bestDelta) {
          bestDepth = 1;
          bestDelta = tot;
          bestCloseA = aClose;
          bestCloseAc = cAc;
          bestCloseCb = cCb;
          bestIsCyc = isCyc;
          bm1 = m1[i];
          if (dropsR0) break;
        }
      }
    }
    if (bestDepth == 1 && (dropsR0 || bestDelta <= -4)) {
      remove(u0);
      remove(bm1.u);
      insertAfterKnown(u0, bm1.a, bm1.ac, bm1.cb);
      insertAfterKnown(bm1.u, bestCloseA, bestCloseAc, bestCloseCb);
      st.ejDistD1++;
      if (bestIsCyc) st.ejDistCyc++;
      if (dropsR0) st.ejDistDrop++;
      return true;
    }

    if (maxDepth >= 2) {
      struct Beam2 {
        EjectMove m1, m2;
        int d2;
      };
      Beam2 beam2[12];
      int nb2 = 0;
      int w1 = std::min(n1, 6);

      // --- Depth 2 closing (r0->r1->r2->r3 or 3-route cycle r0->r1->r2->r0!) ---
      for (int i = 0; i < w1; i++) {
        int d1 = d0 + m1[i].delta;
        if (!dropsR0 && d1 > 20) continue;
        int cap2 = dropsR0 ? INF_SCORE : (15 - d1);
        EjectMove m2[10];
        int n2 = genSingleEjectMoves(m1[i].u, r0, m1[i].r, -1, m2, 8, nullptr, true, cap2);
        for (int j = 0; j < n2; j++) {
          int d2 = d1 + m2[j].delta;
          if (dropsR0 || d2 < bestDelta) {
            int aClose, cDelta, cAc, cCb;
            bool isCyc = false;
            if (findDistCloseInsertion(m2[j].u, m1[i].r, m2[j].r, -1, r0, u0, p0, n0,
                                       d_p0n0, allowCyc, aClose, cDelta, cAc, cCb, isCyc)) {
              int tot = d2 + cDelta;
              if (dropsR0 || tot < bestDelta) {
                bestDepth = 2;
                bestDelta = tot;
                bestCloseA = aClose;
                bestCloseAc = cAc;
                bestCloseCb = cCb;
                bestIsCyc = isCyc;
                bm1 = m1[i];
                bm2 = m2[j];
                if (dropsR0) break;
              }
            }
          }
          if (maxDepth >= 3 && (dropsR0 || d2 < 12)) {
            if (nb2 < 10) {
              beam2[nb2++] = Beam2{m1[i], m2[j], d2};
            } else {
              int wi = 0;
              for (int t = 1; t < 10; t++)
                if (beam2[t].d2 > beam2[wi].d2) wi = t;
              if (d2 < beam2[wi].d2) beam2[wi] = Beam2{m1[i], m2[j], d2};
            }
          }
        }
        if (dropsR0 && bestDepth > 0) break;
      }

      // --- Depth 3 closing (r0->r1->r2->r3->r4 or 4-route cycle r0->r1->r2->r3->r0!) ---
      if (maxDepth >= 3 && !(dropsR0 && bestDepth > 0) && bestDelta >= -2 && nb2 > 0) {
        std::sort(beam2, beam2 + nb2,
                  [](const Beam2& x, const Beam2& y) { return x.d2 < y.d2; });
        int limB = std::min(nb2, 6);
        for (int b = 0; b < limB; b++) {
          const EjectMove& s1 = beam2[b].m1;
          const EjectMove& s2 = beam2[b].m2;
          int d2 = beam2[b].d2;
          int cap3 = dropsR0 ? INF_SCORE : (bestDelta - 1 - d2);
          EjectMove m3[8];
          int n3 = genSingleEjectMoves(s2.u, r0, s1.r, s2.r, m3, 6, nullptr, true, cap3);
          for (int k = 0; k < n3; k++) {
            int d3 = d2 + m3[k].delta;
            if (!dropsR0 && d3 >= bestDelta) continue;
            int aClose, cDelta, cAc, cCb;
            bool isCyc = false;
            if (findDistCloseInsertion(m3[k].u, s1.r, s2.r, m3[k].r, r0, u0, p0, n0,
                                       d_p0n0, allowCyc, aClose, cDelta, cAc, cCb, isCyc)) {
              int tot = d3 + cDelta;
              if (dropsR0 || tot < bestDelta) {
                bestDepth = 3;
                bestDelta = tot;
                bestCloseA = aClose;
                bestCloseAc = cAc;
                bestCloseCb = cCb;
                bestIsCyc = isCyc;
                bm1 = s1;
                bm2 = s2;
                bm3 = m3[k];
                if (dropsR0) break;
              }
            }
          }
          if (dropsR0 && bestDepth > 0) break;
        }
      }
    }

    if (bestDepth == 0) return false;
    remove(u0);
    remove(bm1.u);
    insertAfterKnown(u0, bm1.a, bm1.ac, bm1.cb);
    if (bestDepth == 1) {
      insertAfterKnown(bm1.u, bestCloseA, bestCloseAc, bestCloseCb);
      st.ejDistD1++;
    } else if (bestDepth == 2) {
      remove(bm2.u);
      insertAfterKnown(bm1.u, bm2.a, bm2.ac, bm2.cb);
      insertAfterKnown(bm2.u, bestCloseA, bestCloseAc, bestCloseCb);
      st.ejDistD2++;
    } else {
      remove(bm2.u);
      insertAfterKnown(bm1.u, bm2.a, bm2.ac, bm2.cb);
      remove(bm3.u);
      insertAfterKnown(bm2.u, bm3.a, bm3.ac, bm3.cb);
      insertAfterKnown(bm3.u, bestCloseA, bestCloseAc, bestCloseCb);
      st.ejDistD3++;
    }
    if (bestIsCyc) st.ejDistCyc++;
    if (dropsR0) st.ejDistDrop++;
    return true;
  }

  // Budgeted Depth 2-3 Distance Ejection Chain Polish (prioritizes singleton routes & high detours)
  int distEjectionPolish(double maxSec, int maxDepth = 3) {
    double tStart = elapsed();
    fkeys.clear();
    for (int u = 1; u <= n; u++) {
      int r = (int)D[u].rt;
      if (r < 0) continue;
      int p = (int)D[u].pv, nx = (int)D[u].nx;
      int det = (int)D[p].dn + (int)D[u].dn - pDist(p, nx);
      double score = (Rcnt[r] == 1) ? 1e9 : (det + 3.0 * rng.real());
      fkeys.push_back({-score, u});
    }
    int m = (int)fkeys.size();
    int scanLim = std::min(m, std::max(240, m / 2));
    if (scanLim < m) {
      std::nth_element(fkeys.begin(), fkeys.begin() + scanLim, fkeys.end(),
                       [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    std::sort(fkeys.begin(), fkeys.begin() + scanLim,
              [](const auto& a, const auto& b) { return a.first < b.first; });

    int improved = 0;
    for (int i = 0; i < scanLim; i++) {
      if ((i & 15) == 0 && (g_stop || elapsed() - tStart > maxSec)) break;
      int u = fkeys[i].second;
      if (D[u].rt < 0) continue;
      if (tryDistEjectionChain(u, maxDepth)) {
        improved++;
        if (D[u].rt >= 0) polishNodeFull(u, 10);
      }
    }
    return improved;
  }

  // Lean inline LS inside SA
  void leanLocalSearch(const vector<int>& who, int lim) {
    tick(OP_LEAN, who.size());
    for (int u : who) {
      int ru = (int)D[u].rt;
      if (ru < 0) continue;
      const int uDep = D[u].Dep;
      const int sc = std::min(lim, succCnt[u]);
      const Nbr* __restrict sn = succNbr.data() + (size_t)u * Kd;
      for (int k = 0; k < sc; k++) {
        const int v = sn[k].id, d = sn[k].d;
        const int rv = (int)D[v].rt;
        if (rv < 0) continue;
        if (uDep + d > TW[v].l) continue;
        if (rv == ru) {
          if (tryIntra2opt(u, v, d)) break;
          continue;
        }
        if (try2optStar(u, v, d) || tryMove(v, u, d)) break;
        if (k < 4 && tryCross(u, v, d)) break;
      }
      ru = (int)D[u].rt;
      if (ru < 0) continue;
      const int nl = std::min(5, K);
      const Nbr* __restrict nb = nbr.data() + (size_t)u * K;
      for (int k = 1; k < nl; k++) {
        const int v = nb[k].id;
        const int rv = (int)D[v].rt;
        if (rv < 0 || rv == ru) continue;
        if (trySwap11(u, v)) break;
      }
    }
  }

  // Thorough node polish for active-queue VND
  bool polishNodeFull(int u, int lim) {
    tick(OP_NODE);
    if (D[u].rt < 0) return false;
    bool improved = false;

    {
      const int sc = std::min(lim, succCnt[u]);
      const Nbr* __restrict sn = succNbr.data() + (size_t)u * Kd;
      for (int k = 0; k < sc; k++) {
        const int v = sn[k].id, d = sn[k].d;
        const int ru = (int)D[u].rt, rv = (int)D[v].rt;
        if (rv < 0) continue;
        if (rv == ru) {
          if (tryIntra2opt(u, v, d) || tryIntraReloc(v, u, d)) {
            improved = true;
            if (D[u].rt < 0) return true;
          }
          continue;
        }
        if (D[u].Dep + d > TW[v].l) continue;
        if (try2optStar(u, v, d) || tryMove(v, u, d) || tryCross(u, v, d)) {
          improved = true;
          if (D[u].rt < 0) return true;
        }
      }
    }

    {
      const int uL = TW[u].l;
      const int pc = std::min(lim, predCnt[u]);
      const Nbr* __restrict pn = predNbr.data() + (size_t)u * Kd;
      for (int k = 0; k < pc; k++) {
        const int w = pn[k].id, d = pn[k].d;
        const int ru = (int)D[u].rt, rw = (int)D[w].rt;
        if (rw < 0) continue;
        if (rw == ru) {
          if (tryIntraReloc(u, w, d)) {
            improved = true;
            if (D[u].rt < 0) return true;
          }
          continue;
        }
        if (D[w].Dep + d > uL) continue;
        if (try2optStar(w, u, d) || tryMove(u, w, d)) {
          improved = true;
          if (D[u].rt < 0) return true;
        }
      }
    }

    {
      const int nl = std::min(lim, K);
      const Nbr* __restrict nb = nbr.data() + (size_t)u * K;
      for (int k = 1; k < nl; k++) {
        const int v = nb[k].id;
        const int ru = (int)D[u].rt, rv = (int)D[v].rt;
        if (rv < 0 || rv == ru) continue;
        if (trySwap11(u, v)) {
          improved = true;
          if (D[u].rt < 0) return true;
        }
      }
    }
    return improved;
  }

  // Active-queue VND (optional initSeeds for SREX seam polish + optional Depth 2-3 Ejection Polish)
  void fullVND(int lim = 16, double maxSec = 0.4,
               const vector<int>* initSeeds = nullptr, bool withEjection = false) {
    double tStart = elapsed();
    double vndBudget = withEjection ? maxSec * 0.65 : maxSec;
    begin();
    vndQ.clear();
    if (initSeeds && !initSeeds->empty()) {
      for (int u : *initSeeds) {
        if (isCust(u) && D[u].rt >= 0 && !inVndQ[u]) {
          vndQ.push_back(u);
          inVndQ[u] = 1;
        }
      }
    } else {
      for (int i = 1; i <= n; i++) {
        if (D[i].rt >= 0) {
          vndQ.push_back(i);
          inVndQ[i] = 1;
        } else {
          inVndQ[i] = 0;
        }
      }
    }
    for (int i = (int)vndQ.size() - 1; i > 0; i--)
      std::swap(vndQ[i], vndQ[rng.below(i + 1)]);

    auto enqueueNbrs = [&](int u) {
      if (isCust(u) && !inVndQ[u] && D[u].rt >= 0) inVndQ[u] = 1, vndQ.push_back(u);
      int pu = (int)D[u].pv, nu = (int)D[u].nx;
      if (isCust(pu) && !inVndQ[pu]) inVndQ[pu] = 1, vndQ.push_back(pu);
      if (isCust(nu) && !inVndQ[nu]) inVndQ[nu] = 1, vndQ.push_back(nu);
      int kmax = std::min(6, K);
      const Nbr* nb = nbr.data() + (size_t)u * K;
      for (int k = 1; k < kmax; k++) {
        int v = nb[k].id;
        if (!inVndQ[v] && D[v].rt >= 0) inVndQ[v] = 1, vndQ.push_back(v);
      }
    };

    size_t head = 0;
    int ops = 0;
    while (head < vndQ.size()) {
      if ((++ops & 255) == 0 && (g_stop || elapsed() - tStart > vndBudget)) break;
      int u = vndQ[head++];
      inVndQ[u] = 0;
      if (D[u].rt < 0) continue;
      if (polishNodeFull(u, lim)) enqueueNbrs(u);
    }
    while (head < vndQ.size()) inVndQ[vndQ[head++]] = 0;

    // Explicit route-to-route merge check
    for (int idx = 0; idx < (int)activeR.size(); idx++) {
      int r1 = activeR[idx];
      if (!Rcnt[r1]) continue;
      int last1 = (int)D[T(r1)].pv;
      if (!isCust(last1)) continue;
      int sc = succCnt[last1];
      const Nbr* sn = succNbr.data() + (size_t)last1 * Kd;
      for (int k = 0; k < sc; k++) {
        int d = sn[k].id, r2 = (int)D[d].rt;
        if (r2 < 0 || r2 == r1 || (int)D[d].pv != S(r2)) continue;
        if (Rload[r1] + Rload[r2] <= Q && try2optStar(last1, d, sn[k].d)) break;
      }
    }

    double rem = maxSec - (elapsed() - tStart);
    if (withEjection && !g_stop && rem > 0.015) {
      distEjectionPolish(rem, 3);
    }
    commit();
  }

  // Targeted local neighborhood VND around absent customers' routes (frees time slack fast)
  void targetedCompress(const vector<int>& absList, double maxSec = 0.045) {
    if (absList.empty()) return;
    double tStart = elapsed();
    begin();
    vndQ.clear();
    int limN = std::min(16, K);
    for (int c : absList) {
      const Nbr* nb = nbr.data() + (size_t)c * K;
      for (int k = 1; k < limN; k++) {
        int r = (int)D[nb[k].id].rt;
        if (r < 0 || ruined[r] == epoch) continue;
        ruined[r] = epoch;
        const int tr = T(r);
        for (int u = (int)D[S(r)].nx; u != tr; u = (int)D[u].nx) {
          if (!inVndQ[u]) {
            inVndQ[u] = 1;
            vndQ.push_back(u);
          }
        }
      }
    }
    size_t head = 0;
    int ops = 0;
    while (head < vndQ.size()) {
      if ((++ops & 63) == 0 && (g_stop || elapsed() - tStart > maxSec)) break;
      int u = vndQ[head++];
      inVndQ[u] = 0;
      if (D[u].rt < 0) continue;
      if (polishNodeFull(u, 14)) {
        if (isCust(u) && !inVndQ[u] && D[u].rt >= 0) inVndQ[u] = 1, vndQ.push_back(u);
        int pu = (int)D[u].pv, nu = (int)D[u].nx;
        if (isCust(pu) && !inVndQ[pu]) inVndQ[pu] = 1, vndQ.push_back(pu);
        if (isCust(nu) && !inVndQ[nu]) inVndQ[nu] = 1, vndQ.push_back(nu);
      }
    }
    while (head < vndQ.size()) inVndQ[vndQ[head++]] = 0;
    commit();
  }

  // ============================================================================
  // ZERO-ALLOC RECREATE + ZERO-SQRT STATIC REGRET-2 + COUPLED OVERLAP RUIN
  // ============================================================================

  static inline void sortPackedKeys(uint64_t* a, int m) {
    if (m <= 32) {
      for (int i = 1; i < m; i++) {
        uint64_t key = a[i];
        int j = i - 1;
        while (j >= 0 && a[j] > key) {
          a[j + 1] = a[j];
          j--;
        }
        a[j + 1] = key;
      }
    } else {
      std::sort(a, a + m);
    }
  }

  // Zero-sqrt fast static regret-2 score (best2 - best1 across distinct routes)
  int computeStaticRegret(int c) const {
    const StaticNode TC = TW[c];
    const int ce = TC.e, cl = TC.l, cs = TC.s, qLim = Q - TC.q;
    const int cx = XY[c].x, cy = XY[c].y;
    const Dyn* __restrict dArr = D.data();
    const XY16* __restrict xyArr = XY.data();
    const int32_t* __restrict rldArr = Rload.data();

    int b1 = INF_SCORE, r1 = -1, b2 = INF_SCORE;

    auto upd = [&](int r, int sc) {
      if (sc < b1) {
        if (r != r1) b2 = b1;
        b1 = sc;
        r1 = r;
      } else if (r != r1 && sc < b2) {
        b2 = sc;
      }
    };

    const int pc = std::min(14, predCnt[c]);
    const Nbr* __restrict pn = predNbr.data() + (size_t)c * Kd;
    for (int k = 0; k < pc; k++) {
      const int a = pn[k].id;
      const Dyn A = dArr[a];
      const int r = (int)A.rt;
      const int ac = pn[k].d;
      const int arr = A.Dep + ac;
      if (r < 0 || arr > cl || rldArr[r] > qLim) continue;
      const int depC = (arr > ce ? arr : ce) + cs;
      const int b = (int)A.nx;
      const int twLim = dArr[b].L - depC;
      const int bound = (r == r1) ? b1 : b2;
      const int scLim = bound - 1 - ac + (int)A.dn;
      const int cbLim = twLim < scLim ? twLim : scLim;
      if (cbLim < 0) continue;
      const int64_t dx = (int64_t)cx - xyArr[b].x, dy = (int64_t)cy - xyArr[b].y;
      const int64_t sq = dx * dx + dy * dy;
      if (sq > (int64_t)cbLim * cbLim + cbLim) continue;
      upd(r, ac + exactSqrt(sq) - (int)A.dn);
    }

    const int sc = std::min(14, succCnt[c]);
    const Nbr* __restrict sn = succNbr.data() + (size_t)c * Kd;
    for (int k = 0; k < sc; k++) {
      const int b = sn[k].id;
      const Dyn B = dArr[b];
      const int r = (int)B.rt;
      const int cb = sn[k].d;
      const int maxArrB = B.L - cs - cb;
      if (r < 0 || ce > maxArrB || rldArr[r] > qLim) continue;
      const int a = (int)B.pv;
      const Dyn A = dArr[a];
      const int maxStart = cl < maxArrB ? cl : maxArrB;
      const int twLim = maxStart - A.Dep;
      const int bound = (r == r1) ? b1 : b2;
      const int scLim = bound - 1 - cb + (int)A.dn;
      const int acLim = twLim < scLim ? twLim : scLim;
      if (acLim < 0) continue;
      const int64_t dx = (int64_t)cx - xyArr[a].x, dy = (int64_t)cy - xyArr[a].y;
      const int64_t sq = dx * dx + dy * dy;
      if (sq > (int64_t)acLim * acLim + acLim) continue;
      upd(r, exactSqrt(sq) + cb - (int)A.dn);
    }

    if (b1 == INF_SCORE) return 200000;
    if (b2 == INF_SCORE) return 100000;
    return b2 - b1;
  }

  // Early abort of doomed SA iterations. `failMax`: give up once more than this many customers
  // failed to fit. `costMax`: give up once the partial cost cannot come back under the
  // acceptance limit (each remaining insertion lowers EUC_2D cost by at most 1, rounding).
  // An aborted recreate always leaves `absent` non-empty and larger than failMax.
  void recreate(bool preferRegret = false, int failMax = INT32_MAX,
                long long costMax = LLONG_MAX) {
    tick(OP_RECREATE);
    order.swap(absent);
    absent.clear();
    const int m = (int)order.size();
    int* __restrict ord = order.data();
    for (int i = m - 1; i > 0; i--) std::swap(ord[i], ord[rng.below(i + 1)]);

    if (m > 1) {
      uint64_t* __restrict sk = sortKeys.data();
      bool doSort = false;
      bool useRegret = (preferRegret && m > 2 && m <= 36 && rng.real() < 0.25);
      if (useRegret) {
        for (int i = 0; i < m; i++) {
          int c = ord[i];
          int reg = computeStaticRegret(c) + rng.below(9);
          uint32_t inv = UINT32_MAX - (uint32_t)(reg ^ 0x80000000u);
          sk[i] = ((uint64_t)inv << 32) | ((uint64_t)(uint32_t)i << 16) | (uint32_t)c;
        }
        doSort = true;
      } else if (absW && rng.real() < 0.30) {
        const uint32_t* __restrict aw = absW->data();
        for (int i = 0; i < m; i++) {
          int c = ord[i];
          sk[i] = ((uint64_t)(UINT32_MAX - aw[c]) << 32) | ((uint64_t)(uint32_t)i << 16) |
                  (uint32_t)c;
        }
        doSort = true;
      } else if ((capTight && rng.real() < 0.40) || (tightCapP2 && rng.real() < 0.25)) {
        for (int i = 0; i < m; i++) {
          int c = ord[i];
          sk[i] = ((uint64_t)(UINT32_MAX - (uint32_t)(TW[c].q ^ 0x80000000u)) << 32) |
                  ((uint64_t)(uint32_t)i << 16) | (uint32_t)c;
        }
        doSort = true;
      } else {
        double tot = P.wr + P.wq + P.wfar + P.wclose + P.we + P.wl + P.ww;
        double u = rng.real() * tot;
        int mode = 0;
        double acc = P.wr;
        const double w[] = {P.wq, P.wfar, P.wclose, P.we, P.wl, P.ww};
        while (u >= acc && mode < 6) acc += w[mode++];
        if (mode) {
          switch (mode) {
            case 1:
              for (int i = 0; i < m; i++) {
                int c = ord[i];
                sk[i] = ((uint64_t)(UINT32_MAX - (uint32_t)(TW[c].q ^ 0x80000000u)) << 32) |
                        ((uint64_t)(uint32_t)i << 16) | (uint32_t)c;
              }
              break;
            case 2:
              for (int i = 0; i < m; i++) {
                int c = ord[i];
                sk[i] = ((uint64_t)(UINT32_MAX - (uint32_t)depotDist[c]) << 32) |
                        ((uint64_t)(uint32_t)i << 16) | (uint32_t)c;
              }
              break;
            case 3:
              for (int i = 0; i < m; i++) {
                int c = ord[i];
                sk[i] = ((uint64_t)(uint32_t)depotDist[c] << 32) |
                        ((uint64_t)(uint32_t)i << 16) | (uint32_t)c;
              }
              break;
            case 4:
              for (int i = 0; i < m; i++) {
                int c = ord[i];
                sk[i] = ((uint64_t)(uint32_t)(TW[c].e ^ 0x80000000u) << 32) |
                        ((uint64_t)(uint32_t)i << 16) | (uint32_t)c;
              }
              break;
            case 5:
              for (int i = 0; i < m; i++) {
                int c = ord[i];
                sk[i] = ((uint64_t)(UINT32_MAX - (uint32_t)(TW[c].l ^ 0x80000000u)) << 32) |
                        ((uint64_t)(uint32_t)i << 16) | (uint32_t)c;
              }
              break;
            default:
              for (int i = 0; i < m; i++) {
                int c = ord[i];
                sk[i] = ((uint64_t)(uint32_t)((TW[c].l - TW[c].e) ^ 0x80000000u) << 32) |
                        ((uint64_t)(uint32_t)i << 16) | (uint32_t)c;
              }
              break;
          }
          doSort = true;
        }
      }
      if (doSort) {
        sortPackedKeys(sk, m);
        for (int i = 0; i < m; i++) ord[i] = (int)(sk[i] & 0xFFFFu);
      }
    }

    auto prefetchLists = [&](int c) {
      const char* p = (const char*)(predNbr.data() + (size_t)c * Kd);
      const char* q = (const char*)(succNbr.data() + (size_t)c * Kd);
      for (int o = 0; o < Kd * (int)sizeof(Nbr); o += 64) {
        __builtin_prefetch(p + o);
        __builtin_prefetch(q + o);
      }
    };
    if (m) prefetchLists(ord[0]);
#ifndef DEPOT_STRIDE
#define DEPOT_STRIDE 8
#endif
    const bool prevDep = checkDepotEnds;
    const uint32_t depStride = activeR.size() <= 96 ? DEPOT_STRIDE
                               : (activeR.size() <= 192 ? (DEPOT_STRIDE << 1)
                                  : (activeR.size() <= 384 ? (DEPOT_STRIDE << 2) : (DEPOT_STRIDE << 3)));
    checkDepotEnds = (allowDepotEnds && !fleetMode && !activeR.empty() &&
                      ((++depotRecCtr & (depStride - 1)) == 0));
    if (checkDepotEnds) {
      for (uint32_t bm = depHeadMask; bm; bm &= bm - 1) depHeadBin[__builtin_ctz(bm)].clear();
      for (uint32_t bm = depTailMask; bm; bm &= bm - 1) depTailBin[__builtin_ctz(bm)].clear();
      depHeadMask = depTailMask = 0;
      const Dyn* __restrict dArr = D.data();
      const int* __restrict ddArr = depotDist.data();
      const uint8_t* __restrict abArr = angBin.data();
      const int n1 = n + 1;
      for (int r : activeR) {
        const int sr = n1 + (r << 1);
        const Dyn SR = dArr[sr];
        const int v = (int)SR.nx;
        const int u = (int)dArr[sr + 1].pv;
        const uint8_t bh = abArr[v];
        const uint8_t bt = abArr[u];
        depHeadBin[bh].push_back(((uint32_t)SR.dn << 16) | (uint32_t)r);
        depTailBin[bt].push_back(((uint32_t)ddArr[u] << 16) | (uint32_t)r);
        depHeadMask |= (1u << bh);
        depTailMask |= (1u << bt);
      }
    }
    for (int i = 0; i < m; i++) {
      int c = ord[i];
      if (i + 1 < m) prefetchLists(ord[i + 1]);
      if (findInsertion(c))
        insertAfterKnown(c, bestAfter, bestAc, bestCb);
      else
        absent.push_back(c);
      if ((int)absent.size() > failMax) {
        checkDepotEnds = prevDep;
        return;
      }
      if (total - (m - i) > costMax && used >= oUsed) {
        absent.assign((size_t)std::min(failMax, n) + 1, c);
        checkDepotEnds = prevDep;
        return;
      }
    }
    checkDepotEnds = prevDep;
  }

  // Deterministic/greedy recreate with forceScan (for SREX child reconstruction)
  void recreateGreedy(int orderMode) {
    order.swap(absent);
    absent.clear();
    const int m = (int)order.size();
    if (m == 0) return;

    int* __restrict ord = order.data();
    uint64_t* __restrict sk = sortKeys.data();
    for (int i = 0; i < m; i++) {
      int c = ord[i];
      uint32_t key;
      if (orderMode == 0)
        key = (uint32_t)((TW[c].l - TW[c].e) ^ 0x80000000u);
      else if (orderMode == 1)
        key = UINT32_MAX - (uint32_t)(TW[c].q ^ 0x80000000u);
      else
        key = UINT32_MAX - (uint32_t)depotDist[c];
      sk[i] = ((uint64_t)key << 32) | ((uint64_t)(uint32_t)i << 16) | (uint32_t)c;
    }
    sortPackedKeys(sk, m);
    for (int i = 0; i < m; i++) ord[i] = (int)(sk[i] & 0xFFFFu);

    int savedBlink = blinkLeft;
    blinkLeft = 1 << 30;
    for (int i = 0; i < m; i++) {
      int c = ord[i];
      if (findInsertion(c, false, -1, -1, true))
        insertAfterKnown(c, bestAfter, bestAc, bestCb);
      else
        absent.push_back(c);
    }
    blinkLeft = savedBlink;
  }

  int pickSeed(bool detourBias) {
    if (!absent.empty() && rng.real() < P.aseed)
      return absent[rng.below((int)absent.size())];
    if (focusSeeds && !focusSeeds->empty() && rng.real() < focusProb)
      return (*focusSeeds)[rng.below((int)focusSeeds->size())];
    if (avoidNx && used > 0 && rng.real() < avoidProb) {
      int bestC = 1 + rng.below(n);
      int bestScoreS = -1000000;
      for (int t = 0; t < 5; t++) {
        int c = 1 + rng.below(n);
        if (D[c].rt < 0) continue;
        int nxv = (int)D[c].nx;
        int curNx = isCust(nxv) ? nxv : 0;
        int matchBonus = (curNx == (*avoidNx)[c]) ? 500000 : 0;
        int pv = (int)D[c].pv;
        int det = (int)D[pv].dn + (int)D[c].dn - pDist(pv, nxv);
        int sc = matchBonus + det;
        if (sc > bestScoreS) bestScoreS = sc, bestC = c;
      }
      return bestC;
    }
    if (!detourBias || used == 0) return 1 + rng.below(n);
    int bestC = 1 + rng.below(n);
    int bestDetour = -1000000;
    for (int t = 0; t < 4; t++) {
      int c = 1 + rng.below(n);
      if (D[c].rt < 0) continue;
      int pv = (int)D[c].pv, nx = (int)D[c].nx;
      int det = (int)D[pv].dn + (int)D[c].dn - pDist(pv, nx);
      if (det > bestDetour) bestDetour = det, bestC = c;
    }
    return bestC;
  }

  void ruin(double cbarUse, double lmaxUse, bool detourBias = false) {
    tick(OP_RUIN);
    double avg = used ? (double)(n - absent.size()) / used : 1.0;
    double lsmax = std::min(lmaxUse, avg);
    double ksmax = std::max(1.0, 4.0 * cbarUse / (1.0 + lsmax) - 1.0);
    int ks = (int)(1 + rng.real() * ksmax);
    int seed = pickSeed(detourBias);
    int done = 0;
    const Nbr* __restrict nb = nbr.data() + (size_t)seed * K;
    int candBuf[256];
    for (int k = 0; k < K && done < ks; k++) {
      int c = nb[k].id, r = (int)D[c].rt;
      if (r < 0 || ruined[r] == epoch) continue;
      ruined[r] = epoch;
      done++;
      int m = Rcnt[r];
      int lt = (int)(1 + rng.real() * std::min((double)m, lsmax));
      int keep = 0;
      if (lt < m && rng.real() < P.split) {
        keep = 1;
        while (lt + keep < m && rng.real() > P.beta) keep++;
      }
      int len = lt + keep;
      int back = rng.below(len), stNode = c;
      for (int i = 0; i < back && isCust((int)D[stNode].pv); i++) stNode = (int)D[stNode].pv;

      int left = 128, right = 128;
      if (len <= 128) {
        for (int i = 0, v = stNode; i < len && isCust(v); i++, v = (int)D[v].nx)
          candBuf[right++] = v;
        for (int v = (int)D[stNode].pv; right - left < len && isCust(v); v = (int)D[v].pv)
          candBuf[--left] = v;
        int sz = right - left;
        int kf = keep ? rng.below(len - keep + 1) : 0;
        const int* cb = candBuf + left;
        const int e1 = keep ? std::min(kf, sz) : sz, b2 = keep ? std::min(kf + keep, sz) : sz;
        removeRun(cb, e1);
        removeRun(cb + b2, sz - b2);
        absent.insert(absent.end(), cb, cb + e1);
        absent.insert(absent.end(), cb + b2, cb + sz);
      } else {
        still.clear();
        outBuf.clear();
        for (int i = 0, v = stNode; i < len && isCust(v); i++, v = (int)D[v].nx)
          still.push_back(v);
        int extra = 0;
        for (int v = (int)D[stNode].pv; (int)still.size() + extra < len && isCust(v);
             v = (int)D[v].pv) {
          outBuf.push_back(v);
          extra++;
        }
        int kf = keep ? rng.below(len - keep + 1) : 0;
        int idx = 0;
        for (int i = extra - 1; i >= 0; i--, idx++) {
          if (!keep || idx < kf || idx >= kf + keep) {
            remove(outBuf[i]);
            absent.push_back(outBuf[i]);
          }
        }
        outBuf.clear();
        for (int i = 0; i < (int)still.size(); i++, idx++) {
          if (!keep || idx < kf || idx >= kf + keep) {
            remove(still[i]);
            absent.push_back(still[i]);
          }
        }
      }
    }
  }

  // ---- Coupled Ruin of Overlapping Routes (Zero-Alloc, O(touched) SoA) ----
  int pickOverlapSeed() {
    if (!absent.empty() && rng.real() < P.aseed) {
      int a = absent[rng.below((int)absent.size())];
      const Nbr* nb = nbr.data() + (size_t)a * K;
      int lim = std::min(16, K);
      for (int k = 1; k < lim; k++) {
        if (D[nb[k].id].rt >= 0) return nb[k].id;
      }
    }
    if (focusSeeds && !focusSeeds->empty() && rng.real() < focusProb) {
      int a = (*focusSeeds)[rng.below((int)focusSeeds->size())];
      if (isCust(a) && D[a].rt >= 0) return a;
    }
    int bestC = -1;
    double bestScoreS = -1e18;
    const int kCheck = std::min(7, K);
    for (int t = 0; t < 5; t++) {
      int c = 1 + rng.below(n);
      int r = (int)D[c].rt;
      if (r < 0) continue;
      int ec = D[c].Dep - TW[c].s;
      int lc = D[c].L;
      int crossHits = 0;
      double sc = 0.0;
      const Nbr* __restrict nb = nbr.data() + (size_t)c * K;
      for (int k = 1; k < kCheck; k++) {
        int v = nb[k].id, rv = (int)D[v].rt;
        if (rv < 0 || rv == r) continue;
        int ev = D[v].Dep - TW[v].s;
        int timeGap = std::max(0, std::max(ev - lc, ec - D[v].L));
        crossHits++;
        sc += (timeGap == 0 ? 25.0 : 6.0) / (1.0 + 0.05 * nb[k].d);
      }
      int pv = (int)D[c].pv, nx = (int)D[c].nx;
      int det = (int)D[pv].dn + (int)D[c].dn - pDist(pv, nx);
      sc += 0.35 * det + 4.0 * crossHits;
      if (sc > bestScoreS) bestScoreS = sc, bestC = c;
    }
    return bestC > 0 ? bestC : (1 + rng.below(n));
  }

  void scanRouteOverlap(int r0, int anchor, int halfSpan, int& tLo, int& tHi) {
    int corBuf[64];
    int left = 32, right = 32;
    int maxLen = std::min(31, 2 * halfSpan + 1);
    int stNode = anchor;
    for (int i = 0; i < halfSpan && isCust((int)D[stNode].pv); i++) stNode = (int)D[stNode].pv;
    for (int v = stNode, i = 0; isCust(v) && i < maxLen; v = (int)D[v].nx, i++)
      corBuf[right++] = v;
    for (int v = (int)D[stNode].pv; right - left < maxLen && isCust(v); v = (int)D[v].pv)
      corBuf[--left] = v;

    if (right == left) {
      tLo = e0;
      tHi = H;
      ovRtList.clear();
      return;
    }
    int firstU = corBuf[left], lastU = corBuf[right - 1];
    tLo = D[firstU].Dep - TW[firstU].s;
    tHi = D[lastU].Dep - TW[lastU].s;

    if (++ovEpoch == 0) {
      std::fill(ovRtStamp.begin(), ovRtStamp.end(), 0);
      std::fill(ovNodeStamp.begin(), ovNodeStamp.end(), 0);
      ovEpoch = 1;
    }
    const uint32_t mark = ovEpoch;
    ovRtList.clear();
    const int kScan = std::min(12, K);
    const Dyn* __restrict dArr = D.data();
    for (int idx = left; idx < right; idx++) {
      const int u = corBuf[idx];
      ovNodeStamp[u] = mark;
      const int eu = dArr[u].Dep - TW[u].s;
      const int lu = dArr[u].L;
      const Nbr* __restrict nb = nbr.data() + (size_t)u * K;
      for (int k = 1; k < kScan; k++) {
        const int v = nb[k].id, rv = (int)dArr[v].rt;
        if (rv < 0 || rv == r0) continue;
        const int ev = dArr[v].Dep - TW[v].s;
        const int timeGap = std::max(0, std::max(ev - lu, eu - dArr[v].L));
        const int curDiff = std::abs(ev - eu);
        const float w = (timeGap == 0 ? 3.0f : 0.7f) /
                        (1.0f + 0.05f * nb[k].d + 0.008f * curDiff);
        if (ovRtStamp[rv] != mark) {
          ovRtStamp[rv] = mark;
          ovRtScore[rv] = w;
          ovBestHitW[rv] = w;
          ovRtAnchor[rv] = v;
          ovRtList.push_back(rv);
        } else {
          ovRtScore[rv] += w;
          if (w > ovBestHitW[rv] || (w > 0.7f * ovBestHitW[rv] && rng.real() < 0.25)) {
            ovBestHitW[rv] = w;
            ovRtAnchor[rv] = v;
          }
        }
        ovNodeStamp[v] = mark;
      }
    }
  }

  int removeAlignedSegment(int r, int anchor, int tLo, int tHi, int maxRem,
                           bool allowSplit, uint32_t mark) {
    if (r < 0 || Rcnt[r] == 0 || maxRem <= 0) return 0;
    int a = anchor;
    if (!isCust(a) || (int)D[a].rt != r) a = (int)D[S(r)].nx;
    if (!isCust(a)) return 0;

    int backSteps = std::min(maxRem, 1 + rng.below(std::max(1, maxRem)));
    int cur = a;
    for (int i = 0; i < backSteps && isCust((int)D[cur].pv); i++) {
      int p = (int)D[cur].pv;
      int ep = D[p].Dep - TW[p].s;
      bool inSpan = (ovNodeStamp[p] == mark) || (ep >= tLo - 40 && ep <= tHi + 40);
      cur = p;
      if (!inSpan && i >= 2) break;
    }

    int keep = 0;
    if (allowSplit && maxRem < Rcnt[r] && maxRem >= 4 && rng.real() < 0.35) {
      keep = 1 + (rng.real() < 0.35 ? 1 : 0);
    }
    int targetLen = std::min({Rcnt[r], maxRem + keep, 60});

    int segBuf[128];
    int left = 64, right = 64;
    for (int v = cur; isCust(v) && (right - left) < targetLen; v = (int)D[v].nx)
      segBuf[right++] = v;
    for (int v = (int)D[cur].pv; isCust(v) && (right - left) < targetLen; v = (int)D[v].pv)
      segBuf[--left] = v;

    int len = right - left;
    int kf = (keep > 0 && len > keep) ? rng.below(len - keep + 1) : -1;
    int removed = 0;
    for (int i = 0; i < len; i++) {
      if (kf >= 0 && i >= kf && i < kf + keep) continue;
      int v = segBuf[left + i];
      if (D[v].rt < 0) continue;
      remove(v);
      absent.push_back(v);
      removed++;
    }
    return removed;
  }

  // Coupled Ruin of Overlapping Routes (Modes A: aligned corridor, B: deep 2-3 route
  // overlap dissolution, C: transitive overlap chain r0->r1->r2->r3[->r4])
  bool ruinOverlapping(bool phase1Mode = false) {
    tick(OP_OVER);
    if (used < 2) return false;
    int seed = pickOverlapSeed();
    int r0 = (int)D[seed].rt;
    if (r0 < 0) return false;

    double uMode = rng.real();
    int totalRemoved = 0;

    if (uMode < 0.50) {
      // Mode A: Aligned Multi-Route Overlap Corridor
      int halfSpan = phase1Mode ? (3 + rng.below(5)) : (2 + rng.below(4));
      int tLo = e0, tHi = H;
      scanRouteOverlap(r0, seed, halfSpan, tLo, tHi);
      if (ovRtList.empty()) return false;
      uint32_t mark = ovEpoch;

      fkeys.clear();
      for (int rv : ovRtList)
        fkeys.push_back({-(double)ovRtScore[rv] * (0.75 + 0.5 * rng.real()), rv});
      std::sort(fkeys.begin(), fkeys.end(),
                [](const auto& a, const auto& b) { return a.first < b.first; });

      int M = std::min((int)fkeys.size() + 1,
                       phase1Mode ? (3 + rng.below(4)) : (3 + rng.below(3)));
      int budget = phase1Mode ? (18 + rng.below(22)) : (14 + rng.below(15));
      int perRt = std::max(3, budget / M);

      totalRemoved += removeAlignedSegment(r0, seed, tLo, tHi, perRt, true, mark);
      for (int i = 0; i < M - 1 && totalRemoved < budget + 4; i++) {
        int rv = fkeys[i].second;
        int anch = ovRtAnchor[rv];
        int rem = std::min(perRt + (rng.below(3) - 1), budget + 4 - totalRemoved);
        if (rem < 2) rem = 2;
        totalRemoved += removeAlignedSegment(rv, anch, tLo, tHi, rem, true, mark);
      }
    } else if (uMode < 0.75) {
      // Mode B: Deep 2-3 Route Overlap Dissolution
      int halfSpan = phase1Mode ? (5 + rng.below(6)) : (4 + rng.below(5));
      int tLo = e0, tHi = H;
      scanRouteOverlap(r0, seed, halfSpan, tLo, tHi);
      if (ovRtList.empty()) return false;
      uint32_t mark = ovEpoch;

      fkeys.clear();
      for (int rv : ovRtList)
        fkeys.push_back({-(double)ovRtScore[rv] * (0.8 + 0.4 * rng.real()), rv});
      std::sort(fkeys.begin(), fkeys.end(),
                [](const auto& a, const auto& b) { return a.first < b.first; });

      int M = std::min((int)fkeys.size() + 1, 2 + (rng.real() < 0.45 ? 1 : 0));
      int budget = phase1Mode ? (20 + rng.below(24)) : (15 + rng.below(16));
      int perRt = std::max(5, budget / M);

      totalRemoved += removeAlignedSegment(r0, seed, tLo, tHi, perRt, false, mark);
      for (int i = 0; i < M - 1 && totalRemoved < budget + 6; i++) {
        int rv = fkeys[i].second;
        int anch = ovRtAnchor[rv];
        int rem = std::min(perRt, budget + 6 - totalRemoved);
        totalRemoved += removeAlignedSegment(rv, anch, tLo, tHi, rem, false, mark);
      }
    } else {
      // Mode C: Transitive Overlap Chain (r0 -> r1 -> r2 -> r3 [-> r4])
      int chainLen = phase1Mode ? (3 + rng.below(3)) : (3 + rng.below(2));
      int chainRts[8], chainAnchors[8];
      int M = 0;
      chainRts[M] = r0;
      chainAnchors[M] = seed;
      M++;
      ruined[r0] = epoch;

      int curR = r0, curA = seed;
      int tLo = D[seed].Dep - TW[seed].s, tHi = tLo;
      for (int step = 1; step < chainLen; step++) {
        int stepLo = e0, stepHi = H;
        scanRouteOverlap(curR, curA, 3, stepLo, stepHi);
        int bestNext = -1;
        double bestSc = -1.0;
        for (int rv : ovRtList) {
          if (ruined[rv] == epoch) continue;
          double sc = (double)ovRtScore[rv] * (0.7 + 0.6 * rng.real());
          if (sc > bestSc) bestSc = sc, bestNext = rv;
        }
        if (bestNext < 0) break;
        ruined[bestNext] = epoch;
        chainRts[M] = bestNext;
        chainAnchors[M] = ovRtAnchor[bestNext];
        M++;
        curR = bestNext;
        curA = ovRtAnchor[bestNext];
        int ea = D[curA].Dep - TW[curA].s;
        tLo = std::min(tLo, ea);
        tHi = std::max(tHi, ea);
      }
      if (M < 2) return false;
      int budget = phase1Mode ? (18 + rng.below(18)) : (14 + rng.below(12));
      int perRt = std::max(3, budget / M);
      uint32_t mark = ovEpoch;
      for (int i = 0; i < M; i++) {
        totalRemoved +=
            removeAlignedSegment(chainRts[i], chainAnchors[i], tLo, tHi, perRt, true, mark);
      }
    }

    return totalRemoved > 0;
  }

  // ---- Guided Ejection Search Operators (Nagata & Braysy + Zero-Sqrt SoA) ----

  // Feasible local perturbation around a stuck customer to refresh TW/cap slacks
  void perturbAround(int seedCust, int maxMoves = 5) {
    const int nl = std::min(24, K);
    const Nbr* __restrict nb = nbr.data() + (size_t)seedCust * K;
    int done = 0;
    for (int tries = 0; tries < maxMoves * 4 && done < maxMoves; tries++) {
      int u = nb[1 + rng.below(std::max(1, nl - 1))].id;
      int r1 = (int)D[u].rt;
      if (r1 < 0) continue;

      if (rng.real() < 0.55) {
        int pc = predCnt[u];
        if (pc == 0) continue;
        int kpick = rng.below(std::min(16, pc));
        const Nbr pnEntry = predNbr[(size_t)u * Kd + kpick];
        int a = pnEntry.id, r2 = (int)D[a].rt;
        if (r2 < 0 || r2 == r1 || Rload[r2] + TW[u].q > Q) continue;
        int pu = (int)D[u].pv, nu = (int)D[u].nx;
        int monoLim = (int)D[pu].dn + TW[u].s + (int)D[u].dn;
        if (sqdist(pu, nu) > (int64_t)monoLim * monoLim + monoLim) continue;
        int b = (int)D[a].nx;
        int au = pnEntry.d;
        const StaticNode TU = TW[u];
        int arr = D[a].Dep + au;
        if (arr > TU.l) continue;
        int depU = (arr > TU.e ? arr : TU.e) + TU.s;
        int cbLim = D[b].L - depU;
        if (cbLim < 0) continue;
        int64_t sqUB = sqdist(u, b);
        if (sqUB > (int64_t)cbLim * cbLim + cbLim) continue;
        remove(u);
        insertAfterKnown(u, a, au, exactSqrt(sqUB));
        done++;
      } else {
        const Nbr* __restrict unb = nbr.data() + (size_t)u * K;
        int v = unb[1 + rng.below(std::max(1, std::min(12, K - 1)))].id;
        int r2 = (int)D[v].rt;
        if (r2 < 0 || r2 == r1) continue;
        const StaticNode TU = TW[u], TV = TW[v];
        if (Rload[r1] - TU.q + TV.q > Q || Rload[r2] - TV.q + TU.q > Q) continue;
        int pu = (int)D[u].pv, nu = (int)D[u].nx;
        int pv = (int)D[v].pv, nv = (int)D[v].nx;
        int depPu = D[pu].Dep, Lnu = D[nu].L, depPv = D[pv].Dep, Lnv = D[nv].L;
        if (TV.e + TV.s > Lnu || TU.e + TU.s > Lnv) continue;
        int d1Tw = (TV.l < Lnu - TV.s ? TV.l : Lnu - TV.s) - depPu;
        int d3Tw = (TU.l < Lnv - TU.s ? TU.l : Lnv - TU.s) - depPv;
        if ((d1Tw | d3Tw) < 0) continue;
        int64_t sq1 = sqdist(pu, v);
        if (sq1 > (int64_t)d1Tw * d1Tw + d1Tw) continue;
        int64_t sq3 = sqdist(pv, u);
        if (sq3 > (int64_t)d3Tw * d3Tw + d3Tw) continue;
        int d1 = exactSqrt(sq1);
        int tv = (depPu + d1 > TV.e ? depPu + d1 : TV.e);
        int d2Tw = Lnu - tv - TV.s;
        int64_t sq2 = sqdist(v, nu);
        if (d2Tw < 0 || sq2 > (int64_t)d2Tw * d2Tw + d2Tw) continue;
        int d3 = exactSqrt(sq3);
        int tu = (depPv + d3 > TU.e ? depPv + d3 : TU.e);
        int d4Tw = Lnv - tu - TU.s;
        int64_t sq4 = sqdist(u, nv);
        if (d4Tw < 0 || sq4 > (int64_t)d4Tw * d4Tw + d4Tw) continue;
        remove(u);
        remove(v);
        insertAfterKnown(v, pu, d1, exactSqrt(sq2));
        insertAfterKnown(u, pv, d3, exactSqrt(sq4));
        done++;
      }
    }
  }

  // Cumulative Capacity-Slack Consolidating 1-1 Swaps (up to maxSwaps swaps, no need>50 cutoff!)
  bool tryCapFreeSwap(int c, int maxSwaps = 3) {
    tick(OP_CAPSW);
    const StaticNode TC = TW[c];
    const int qc = TC.q, ce = TC.e, cl = TC.l, cs = TC.s;
    const int cx = XY[c].x, cy = XY[c].y;
    const int pc = std::min(16, predCnt[c]);
    const Nbr* __restrict pn = predNbr.data() + (size_t)c * Kd;
    for (int k = 0; k < pc; k++) {
      const int a = pn[k].id;
      const Dyn A = D[a];
      const int r = (int)A.rt;
      if (r < 0) continue;
      const int need = Rload[r] + qc - Q;
      if (need <= 0 || need > maxQ) continue;
      const int arr = A.Dep + pn[k].d;
      if (arr > cl) continue;
      const int depC = (arr > ce ? arr : ce) + cs;
      const int b = (int)A.nx;
      const int cbTwLim = D[b].L - depC;
      if (cbTwLim < 0 || sqdist(c, b) > (int64_t)cbTwLim * cbTwLim + cbTwLim) continue;

      const int tr = T(r);
      int swapsDone = 0;
      while (Rload[r] + qc > Q && swapsDone < maxSwaps) {
        const int curNeed = Rload[r] + qc - Q;
        int bestU = -1, bestV = -1, bestGain = 0;
        int bD1 = 0, bD2 = 0, bD3 = 0, bD4 = 0;
        for (int u = (int)D[S(r)].nx; u != tr; u = (int)D[u].nx) {
          const StaticNode TU = TW[u];
          const int qu = TU.q;
          if (qu <= minQ) continue;
          const Dyn U = D[u];
          const int pu = (int)U.pv, nu = (int)U.nx;
          const int depPu = D[pu].Dep, Lnu = D[nu].L;
          const Nbr* __restrict unb = nbr.data() + (size_t)u * K;
          const int ulim = std::min(18, K);
          for (int j = 1; j < ulim; j++) {
            const int v = unb[j].id;
            const Dyn V = D[v];
            const int r2 = (int)V.rt;
            if (r2 < 0 || r2 == r) continue;
            const StaticNode TV = TW[v];
            const int qv = TV.q;
            const int gain = qu - qv;
            if (gain <= bestGain) continue;
            if (Rload[r2] + gain > Q) continue;
            const int pv = (int)V.pv, nv = (int)V.nx;
            const int depPv = D[pv].Dep, Lnv = D[nv].L;

            if (TV.e + TV.s > Lnu || TU.e + TU.s > Lnv) continue;
            const int d1Tw = (TV.l < Lnu - TV.s ? TV.l : Lnu - TV.s) - depPu;
            const int d3Tw = (TU.l < Lnv - TU.s ? TU.l : Lnv - TU.s) - depPv;
            if ((d1Tw | d3Tw) < 0) continue;

            const int64_t sq1 = sqdist(pu, v);
            if (sq1 > (int64_t)d1Tw * d1Tw + d1Tw) continue;
            const int64_t sq3 = sqdist(pv, u);
            if (sq3 > (int64_t)d3Tw * d3Tw + d3Tw) continue;

            const int d1 = exactSqrt(sq1);
            const int tv = (depPu + d1 > TV.e ? depPu + d1 : TV.e);
            const int d2Tw = Lnu - tv - TV.s;
            const int64_t sq2 = sqdist(v, nu);
            if (d2Tw < 0 || sq2 > (int64_t)d2Tw * d2Tw + d2Tw) continue;

            const int d3 = exactSqrt(sq3);
            const int tu = (depPv + d3 > TU.e ? depPv + d3 : TU.e);
            const int d4Tw = Lnv - tu - TU.s;
            const int64_t sq4 = sqdist(u, nv);
            if (d4Tw < 0 || sq4 > (int64_t)d4Tw * d4Tw + d4Tw) continue;

            bestGain = gain;
            bestU = u;
            bestV = v;
            bD1 = d1;
            bD2 = exactSqrt(sq2);
            bD3 = d3;
            bD4 = exactSqrt(sq4);
            if (bestGain >= curNeed) break;
          }
          if (bestGain >= curNeed) break;
        }
        if (bestU > 0) {
          int pu = (int)D[bestU].pv, pv = (int)D[bestV].pv;
          remove(bestU);
          remove(bestV);
          insertAfterKnown(bestV, pu, bD1, bD2);
          insertAfterKnown(bestU, pv, bD3, bD4);
          swapsDone++;
        } else {
          break;
        }
      }

      if (Rload[r] + qc <= Q) {
        int savedBlink = blinkLeft;
        blinkLeft = 1 << 30;
        bestScore = INF_SCORE;
        bestAfter = -1;
        const int qLim = Q - qc;
        const int rload = Rload[r];
        for (int pos = S(r); pos != tr; pos = (int)D[pos].nx) {
          if (D[pos].Dep > cl) break;
          if (capTight)
            considerGenericFast<true>(pos, qLim, rload, ce, cl, cs, cx, cy);
          else
            considerGenericFast<false>(pos, qLim, rload, ce, cl, cs, cx, cy);
        }
        blinkLeft = savedBlink;
        if (bestAfter >= 0) {
          insertAfterKnown(c, bestAfter, bestAc, bestCb);
          return true;
        }
      }
      if (swapsDone > 0) return false;
    }
    return false;
  }

  // Generalized Nagata & Braysy Ejection:
  //  1. Contiguous block ejection (k=1..P.elen) with sum(cnt) < cnt[c].
  //  2. Non-contiguous 1..2-customer capacity ejection on TW-feasible slots (a, b).
  //  3. Cascade closing of each ejected customer: direct insert -> Depth-2 Ejection Chain!
  bool tryEjectDeep(int c, const vector<uint32_t>& cnt, vector<int>& out,
                    bool allowCascadeChain = true) {
    tick(OP_EJDEEP);
    const uint32_t cntC = cnt[c];
    uint32_t bestW = cntC;
    int ba = -1, bk = 0, ties = 0;
    bool bestNonAdj = false;
    int bestU1 = -1, bestU2 = -1;
    const StaticNode TC = TW[c];
    const int qc = TC.q, ce = TC.e, cl = TC.l, cs = TC.s;
    const int cx = XY[c].x, cy = XY[c].y;
    const Dyn* __restrict dArr = D.data();
    const XY16* __restrict xyArr = XY.data();
    const uint32_t* __restrict cntArr = cnt.data();

    // 1. Contiguous TW/capacity ejection
    {
      const int lim = std::min(40, K);
      const Nbr* __restrict nb = nbr.data() + (size_t)c * K;
      for (int z = 1; z < lim; z++) {
        const int u = nb[z].id;
        const int r = (int)dArr[u].rt;
        if (r < 0) continue;
        int a0 = (int)dArr[u].pv;
        if (isCust(a0)) a0 = (int)dArr[a0].pv;
        const int baseLoad = Rload[r] + qc;

        for (int j = 0, a = a0; j < 3 && dArr[a].nx != NONE; j++, a = (int)dArr[a].nx) {
          const int depA = dArr[a].Dep;
          const int acTwLim = cl - depA;
          if (acTwLim < 0) break;

          int tc;
          if (a == u) {
            const int arr = depA + nb[z].d;
            if (arr > cl) continue;
            tc = arr > ce ? arr : ce;
          } else {
            const int64_t adx = (int64_t)cx - xyArr[a].x, ady = (int64_t)cy - xyArr[a].y;
            const int64_t sqAC = adx * adx + ady * ady;
            if (sqAC > (int64_t)acTwLim * acTwLim + acTwLim) continue;
            const int ceGap = ce - depA;
            if (ceGap >= 0 && sqAC <= (int64_t)ceGap * ceGap + ceGap) {
              tc = ce;
            } else {
              const int arr = depA + exactSqrt(sqAC);
              tc = arr > ce ? arr : ce;
            }
          }
          const int depC = tc + cs;

          uint32_t w = 0;
          int load = baseLoad, v = (int)dArr[a].nx;
          for (int k = 1; k <= P.elen && isCust(v); k++, v = (int)dArr[v].nx) {
            w += cntArr[v];
            load -= TW[v].q;
            if (w >= cntC || w > bestW) break;
            if (load > Q) continue;
            const int b = (int)dArr[v].nx;
            const int cbTwLim = dArr[b].L - depC;
            if (cbTwLim < 0) continue;
            const int64_t bdx = (int64_t)cx - xyArr[b].x, bdy = (int64_t)cy - xyArr[b].y;
            if (bdx * bdx + bdy * bdy > (int64_t)cbTwLim * cbTwLim + cbTwLim) continue;
            if (w < bestW) bestW = w, ties = 0;
            if (w == bestW && rng.below(++ties) == 0) {
              ba = a;
              bk = k;
              bestNonAdj = false;
            }
            break;
          }
        }
      }
    }

    // 2. Non-contiguous 1..2-customer capacity ejection on TW-feasible slots
    if (capTight) {
      const int pc = std::min(14, predCnt[c]);
      const Nbr* __restrict pn = predNbr.data() + (size_t)c * Kd;
      for (int k = 0; k < pc; k++) {
        const int a = pn[k].id;
        const Dyn A = dArr[a];
        const int r = (int)A.rt;
        if (r < 0) continue;
        const int need = Rload[r] + qc - Q;
        if (need <= 0) continue;
        const int arr = A.Dep + pn[k].d;
        if (arr > cl) continue;
        const int depC = (arr > ce ? arr : ce) + cs;
        const int b = (int)A.nx;
        const int cbTwLim = dArr[b].L - depC;
        if (cbTwLim < 0) continue;
        const int64_t bdx = (int64_t)cx - xyArr[b].x, bdy = (int64_t)cy - xyArr[b].y;
        if (bdx * bdx + bdy * bdy > (int64_t)cbTwLim * cbTwLim + cbTwLim) continue;

        int candU[32];
        int nCand = 0;
        const int tr = T(r);
        for (int u = (int)dArr[S(r)].nx; u != tr; u = (int)dArr[u].nx) {
          if (u == a || u == b || cntArr[u] >= cntC || cntArr[u] > bestW) continue;
          const Dyn U = dArr[u];
          const int pu = (int)U.pv, nu = (int)U.nx;
          const int monoLim = (int)dArr[pu].dn + TW[u].s + (int)U.dn;
          if (sqdist(pu, nu) > (int64_t)monoLim * monoLim + monoLim) continue;
          if (TW[u].q >= need) {
            uint32_t w = cntArr[u];
            if (w < bestW) bestW = w, ties = 0;
            if (w == bestW && rng.below(++ties) == 0) {
              ba = a;
              bk = 1;
              bestNonAdj = true;
              bestU1 = u;
              bestU2 = -1;
            }
          } else if (nCand < 32) {
            candU[nCand++] = u;
          }
        }
        for (int i = 0; i < nCand; i++) {
          int u1 = candU[i];
          uint32_t w1 = cntArr[u1];
          if (w1 >= bestW) continue;
          int remNeed = need - TW[u1].q;
          for (int j = i + 1; j < nCand; j++) {
            int u2 = candU[j];
            if (TW[u2].q < remNeed) continue;
            if ((int)dArr[u1].nx == u2 || (int)dArr[u2].nx == u1) continue;
            uint32_t w = w1 + cntArr[u2];
            if (w >= cntC || w > bestW) continue;
            if (w < bestW) bestW = w, ties = 0;
            if (w == bestW && rng.below(++ties) == 0) {
              ba = a;
              bk = 2;
              bestNonAdj = true;
              bestU1 = u1;
              bestU2 = u2;
            }
          }
        }
      }
    }

    if (ba < 0) return false;
    int targetR = (int)D[ba].rt;
    int ejected[12];
    if (!bestNonAdj) {
      for (int k = 0; k < bk; k++) {
        int v = (int)D[ba].nx;
        ejected[k] = v;
        remove(v);
      }
    } else {
      st.ejNonAdjCap++;
      ejected[0] = bestU1;
      remove(bestU1);
      if (bk == 2) {
        ejected[1] = bestU2;
        remove(bestU2);
      }
    }
    insertAfter(c, ba);

    for (int k = 0; k < bk; k++) {
      int v = ejected[k];
      int aClose, dClose, acC, cbC;
      if (findInsertionExactNoBlink(v, targetR, -1, -1, aClose, dClose, acC, cbC, 24)) {
        insertAfterKnown(v, aClose, acC, cbC);
      } else if (allowCascadeChain &&
                 tryFeasibleEjectionChain(v, 2, &cnt, targetR, false)) {
        st.ejCascadeClose++;
      } else {
        out.push_back(v);
      }
    }
    return true;
  }


  // Exact forward check of route r if customer u is removed and c is inserted after a1
  // (where isCust(a1), u != a1, and u != D[a1].nx).
  bool checkRouteRemoveInsert(int r, int u, int a1, int c, int a1cDist = -1) const {
    if (Rload[r] - TW[u].q + TW[c].q > Q) return false;
    int dep = e0;
    int prev = S(r);
    const int tr = T(r);
    for (int v = (int)D[S(r)].nx;; v = (int)D[v].nx) {
      if (v == u) continue;
      int d;
      if (prev == (int)D[v].pv) {
        d = (int)D[prev].dn;
      } else {
        d = pDist(prev, v);
      }
      int arr = dep + d;
      const StaticNode& TV = TW[v];
      if (arr > TV.l) return false;
      dep = (arr > TV.e ? arr : TV.e) + TV.s;
      prev = v;
      if (v == a1) {
        int dc = (a1cDist >= 0) ? a1cDist : dist(prev, c);
        int arrC = dep + dc;
        const StaticNode& TC = TW[c];
        if (arrC > TC.l) return false;
        dep = (arrC > TC.e ? arrC : TC.e) + TC.s;
        prev = c;
      }
      if (v == tr) break;
    }
    return true;
  }

  // Enhanced 1-step squeeze: in-place OR decoupled capacity-freeing ejection
  bool trySqueeze1(int c) {
    tick(OP_SQ1);
    const StaticNode TC = TW[c];
    const int qc = TC.q, ce = TC.e, cl = TC.l, cs = TC.s;
    const int cx = XY[c].x, cy = XY[c].y;
    const int lim = std::min(24, K);
    const Nbr* __restrict nb = nbr.data() + (size_t)c * K;
    for (int z = 1; z < lim; z++) {
      const int u = nb[z].id;
      const Dyn U = D[u];
      const int r = (int)U.rt;
      if (r < 0) continue;
      if (Rload[r] - TW[u].q + qc <= Q) {
        const int a = (int)U.pv, b = (int)U.nx;
        const int depA = D[a].Dep, Lb = D[b].L;
        const int acTwLim = (cl < Lb - cs ? cl : Lb - cs) - depA;
        if (acTwLim < 0 || ce + cs > Lb) continue;
        const int64_t adx = (int64_t)cx - XY[a].x, ady = (int64_t)cy - XY[a].y;
        const int64_t sqAC = adx * adx + ady * ady;
        if (sqAC > (int64_t)acTwLim * acTwLim + acTwLim) continue;
        const int cbMax = Lb - ce - cs;
        const int64_t bdx = (int64_t)cx - XY[b].x, bdy = (int64_t)cy - XY[b].y;
        const int64_t sqCB = bdx * bdx + bdy * bdy;
        if (sqCB > (int64_t)cbMax * cbMax + cbMax) continue;
        const int ac = exactSqrt(sqAC);
        const int arr = depA + ac;
        const int tc = arr > ce ? arr : ce;
        const int cbLim = Lb - tc - cs;
        if (cbLim < 0 || sqCB > (int64_t)cbLim * cbLim + cbLim) continue;
        if (findInsertionNoBlink(u, true, r)) {
          int dest = bestAfter, dAc = bestAc, dCb = bestCb;
          int cb = exactSqrt(sqCB);
          remove(u);
          insertAfterKnown(c, a, ac, cb);
          insertAfterKnown(u, dest, dAc, dCb);
          return true;
        }
      }
    }
    // Decoupled 1-step squeeze when capacity-tight
    if (capTight) {
      const int pc = std::min(12, predCnt[c]);
      const Nbr* __restrict pn = predNbr.data() + (size_t)c * Kd;
      for (int k = 0; k < pc; k++) {
        const int a1 = pn[k].id;
        const Dyn A1 = D[a1];
        const int r = (int)A1.rt;
        if (r < 0) continue;
        const int need = Rload[r] + qc - Q;
        if (need <= 0 || need > maxQ) continue;
        const int ac = pn[k].d;
        const int arr = A1.Dep + ac;
        if (arr > cl) continue;
        const int depC = (arr > ce ? arr : ce) + cs;
        const int b1 = (int)A1.nx;
        const int cbLim = D[b1].L - depC;
        if (cbLim < 0) continue;
        const int64_t sqCB = sqdist(c, b1);
        if (sqCB > (int64_t)cbLim * cbLim + cbLim) continue;
        const int tr = T(r);
        for (int u = (int)D[S(r)].nx; u != tr; u = (int)D[u].nx) {
          if (u == a1 || u == b1 || TW[u].q < need) continue;
          if (!findInsertionNoBlink(u, true, r)) continue;
          int dest = bestAfter, dAc = bestAc, dCb = bestCb;
          if (!checkRouteRemoveInsert(r, u, a1, c, ac)) continue;
          int cb = exactSqrt(sqCB);
          remove(u);
          insertAfterKnown(c, a1, ac, cb);
          insertAfterKnown(u, dest, dAc, dCb);
          return true;
        }
      }
    }
    return false;
  }

  // True 2-Step Chain Squeeze: c -> r1 (eject u) -> r2 (eject v) -> r3 (direct fit)
  bool trySqueeze2(int c) {
    tick(OP_SQ2);
    struct Step1 {
      int score, r1, a1, u, ac1, cb1;
    };
    Step1 cands[16];
    int nc = 0;
    const StaticNode TC = TW[c];
    const int qc = TC.q, ce = TC.e, cl = TC.l, cs = TC.s;
    const int cx = XY[c].x, cy = XY[c].y;

    // Gather in-place Step-1 replacements for c
    const int lim = std::min(28, K);
    const Nbr* __restrict nb = nbr.data() + (size_t)c * K;
    for (int z = 1; z < lim && nc < 12; z++) {
      const int u = nb[z].id;
      const Dyn U = D[u];
      const int r1 = (int)U.rt;
      if (r1 < 0 || Rload[r1] - TW[u].q + qc > Q) continue;
      const int a1 = (int)U.pv, b1 = (int)U.nx;
      const int depA = D[a1].Dep, Lb = D[b1].L;
      const int acTwLim = (cl < Lb - cs ? cl : Lb - cs) - depA;
      if (acTwLim < 0 || ce + cs > Lb) continue;
      const int64_t adx = (int64_t)cx - XY[a1].x, ady = (int64_t)cy - XY[a1].y;
      const int64_t sqAC = adx * adx + ady * ady;
      if (sqAC > (int64_t)acTwLim * acTwLim + acTwLim) continue;
      const int cbMax = Lb - ce - cs;
      const int64_t bdx = (int64_t)cx - XY[b1].x, bdy = (int64_t)cy - XY[b1].y;
      const int64_t sqCB = bdx * bdx + bdy * bdy;
      if (sqCB > (int64_t)cbMax * cbMax + cbMax) continue;
      const int ac = exactSqrt(sqAC);
      const int arr = depA + ac;
      const int tc = arr > ce ? arr : ce;
      const int cbLim = Lb - tc - cs;
      if (cbLim < 0 || sqCB > (int64_t)cbLim * cbLim + cbLim) continue;
      const int cb = exactSqrt(sqCB);
      int sc = capTight ? TW[u].q : -(TW[u].l - TW[u].e);
      cands[nc++] = {sc, r1, a1, u, ac, cb};
    }

    // Decoupled bucket-brigade candidates in cap-tight regimes
    if (capTight && nc < 14) {
      const int pc = std::min(10, predCnt[c]);
      const Nbr* __restrict pn = predNbr.data() + (size_t)c * Kd;
      for (int k = 0; k < pc && nc < 16; k++) {
        const int a1 = pn[k].id;
        const Dyn A1 = D[a1];
        const int r1 = (int)A1.rt;
        if (r1 < 0) continue;
        const int need = Rload[r1] + qc - Q;
        if (need <= 0 || need > maxQ) continue;
        const int ac = pn[k].d;
        const int arr = A1.Dep + ac;
        if (arr > cl) continue;
        const int depC = (arr > ce ? arr : ce) + cs;
        const int b1 = (int)A1.nx;
        const int cbLim = D[b1].L - depC;
        if (cbLim < 0) continue;
        const int64_t sqCB = sqdist(c, b1);
        if (sqCB > (int64_t)cbLim * cbLim + cbLim) continue;
        int bestU = -1, bestUq = INT32_MAX;
        const int tr1 = T(r1);
        for (int u = (int)D[S(r1)].nx; u != tr1; u = (int)D[u].nx) {
          if (u == a1 || u == b1) continue;
          int qu = TW[u].q;
          if (qu >= need && qu < bestUq) {
            bestUq = qu;
            bestU = u;
          }
        }
        if (bestU > 0 && checkRouteRemoveInsert(r1, bestU, a1, c, ac)) {
          cands[nc++] = {bestUq, r1, a1, bestU, ac, exactSqrt(sqCB)};
        }
      }
    }
    if (nc == 0) return false;
    std::sort(cands, cands + nc,
              [](const Step1& x, const Step1& y) { return x.score < y.score; });

    int try1 = std::min(nc, 8);
    for (int i = 0; i < try1; i++) {
      const int r1 = cands[i].r1, a1 = cands[i].a1, u = cands[i].u;
      const int ac1 = cands[i].ac1, cb1 = cands[i].cb1;
      if (findInsertionNoBlink(u, true, r1)) {
        int dest = bestAfter, dAc = bestAc, dCb = bestCb;
        remove(u);
        insertAfterKnown(c, a1, ac1, cb1);
        insertAfterKnown(u, dest, dAc, dCb);
        return true;
      }

      // Step 2: u replaces v in r2 != r1, and v directly fits in r3 != r1, r2
      const StaticNode TU = TW[u];
      const int qu = TU.q, ue = TU.e, ul = TU.l, us = TU.s;
      const int ux = XY[u].x, uy = XY[u].y;
      const int ulim = std::min(24, K);
      const Nbr* __restrict unb = nbr.data() + (size_t)u * K;
      int tried2 = 0;
      for (int j = 1; j < ulim && tried2 < 8; j++) {
        const int v = unb[j].id;
        const Dyn V = D[v];
        const int r2 = (int)V.rt;
        if (r2 < 0 || r2 == r1) continue;
        if (capTight && TW[v].q >= qu) continue;
        if (Rload[r2] - TW[v].q + qu > Q) continue;
        const int a2 = (int)V.pv, b2 = (int)V.nx;
        const int depA2 = D[a2].Dep, Lb2 = D[b2].L;
        const int ac2Lim = (ul < Lb2 - us ? ul : Lb2 - us) - depA2;
        if (ac2Lim < 0 || ue + us > Lb2) continue;
        const int64_t adx2 = (int64_t)ux - XY[a2].x, ady2 = (int64_t)uy - XY[a2].y;
        const int64_t sqAC2 = adx2 * adx2 + ady2 * ady2;
        if (sqAC2 > (int64_t)ac2Lim * ac2Lim + ac2Lim) continue;
        const int cb2Max = Lb2 - ue - us;
        const int64_t bdx2 = (int64_t)ux - XY[b2].x, bdy2 = (int64_t)uy - XY[b2].y;
        const int64_t sqCB2 = bdx2 * bdx2 + bdy2 * bdy2;
        if (sqCB2 > (int64_t)cb2Max * cb2Max + cb2Max) continue;
        const int ac2 = exactSqrt(sqAC2);
        const int arrU = depA2 + ac2;
        const int tu = arrU > ue ? arrU : ue;
        const int cb2Lim = Lb2 - tu - us;
        if (cb2Lim < 0 || sqCB2 > (int64_t)cb2Lim * cb2Lim + cb2Lim) continue;

        tried2++;
        if (findInsertionNoBlink(v, true, r1, r2)) {
          int dest3 = bestAfter, d3Ac = bestAc, d3Cb = bestCb;
          int cb2 = exactSqrt(sqCB2);
          remove(u);
          insertAfterKnown(c, a1, ac1, cb1);
          remove(v);
          insertAfterKnown(u, a2, ac2, cb2);
          insertAfterKnown(v, dest3, d3Ac, d3Cb);
          return true;
        }
      }
    }
    return false;
  }

  // Up to three positions around u (in route r) with the smallest number of following customers to
  // eject so that c fits. Depends only on the content of r.
  void ejectSlot(int c, int u, int du, int r, EjSlot& e) const {
    const StaticNode TC = TW[c];
    const int ce = TC.e, cl = TC.l, cs = TC.s;
    const int cx = XY[c].x, cy = XY[c].y;
    const Dyn* __restrict dArr = D.data();
    const XY16* __restrict xyArr = XY.data();
    int cntSlots = 0;
    e.k[0] = e.k[1] = e.k[2] = 0;
    int a0 = (int)dArr[u].pv;
    if (isCust(a0)) a0 = (int)dArr[a0].pv;
    const int baseLoad = Rload[r] + TC.q;
    for (int j = 0, a = a0; j < 3 && dArr[a].nx != NONE; j++, a = (int)dArr[a].nx) {
      const int depA = dArr[a].Dep;
      const int acTwLim = cl - depA;
      if (acTwLim < 0) break;
      int tc;
      if (a == u) {
        const int arr = depA + du;
        if (arr > cl) continue;
        tc = arr > ce ? arr : ce;
      } else {
        const int64_t adx = (int64_t)cx - xyArr[a].x;
        const int64_t ady = (int64_t)cy - xyArr[a].y;
        const int64_t sqAC = adx * adx + ady * ady;
        if (sqAC > (int64_t)acTwLim * acTwLim + acTwLim) continue;
        const int arr = depA + exactSqrt(sqAC);
        tc = arr > ce ? arr : ce;
      }
      const int depC = tc + cs;
      int load = baseLoad, v = (int)dArr[a].nx;
      for (int k = 1; k <= P.elen && isCust(v); k++) {
        load -= TW[v].q;
        const int b = (int)dArr[v].nx;
        v = b;
        if (load > Q) continue;
        const int cbTwLim = dArr[b].L - depC;
        if (cbTwLim < 0) continue;
        const int64_t bdx = (int64_t)cx - xyArr[b].x;
        const int64_t bdy = (int64_t)cy - xyArr[b].y;
        if (bdx * bdx + bdy * bdy > (int64_t)cbTwLim * cbTwLim + cbTwLim) continue;
        e.a[cntSlots] = (uint16_t)a;
        e.k[cntSlots++] = (uint8_t)k;
        break;
      }
    }
  }

  bool tryEject(int c, const vector<uint32_t>& cnt, vector<int>& out) {
    tick(OP_EJECT);
    const uint32_t cntC = cnt[c];
    uint32_t bestW = cntC;
    int ba = -1, bk = 0, ties = 0;
    const int lim = std::min(EJ_Z, K);
    const Nbr* __restrict nb = nbr.data() + (size_t)c * K;
    const Dyn* __restrict dArr = D.data();
    const uint32_t* __restrict cntArr = cnt.data();

    if (cntC <= 1) return false;  // every candidate costs at least 1
    // Slots pay off only for customers that keep failing, i.e. with a high absence count
    EjSlot* slots = noW && cntC >= EJ_CNT ? ejCache.data() + (size_t)c * EJ_Z : nullptr;
    const StaticNode TC = TW[c];
    const int qc = TC.q, ce = TC.e, cl = TC.l, cs = TC.s;
    const int cx = XY[c].x, cy = XY[c].y;
    const XY16* __restrict xyArr = XY.data();
    auto offer = [&](int a, int k, uint32_t w) {
      if (w < bestW) bestW = w, ties = 0;
      if (rng.below(++ties) == 0) ba = a, bk = k;
    };
    for (int z = 1; z < lim; z++) {
      const int u = nb[z].id;
      const Dyn U = dArr[u];
      const int r = (int)U.rt;
      if (r < 0) continue;
      if (slots) {
        EjSlot& e = slots[z];
        // Versions born in this epoch die at rollback: keep the slot of the committed content
        if (e.ver != Rver[r] && rstamp[r] != epoch) {
          e.ver = Rver[r];
          ejectSlot(c, u, nb[z].d, r, e);
        }
        if (e.ver == Rver[r]) {
          for (int j = 0; j < 3 && e.k[j]; j++) {
            uint32_t w = 0;
            int v = e.a[j];
            for (int i = 0; i < e.k[j]; i++) v = (int)dArr[v].nx, w += cntArr[v];
            if (w < cntC && w <= bestW) offer(e.a[j], e.k[j], w);
          }
          continue;
        }
      }
      int a = (int)U.pv;
      if (isCust(a)) a = (int)dArr[a].pv;
      const int baseLoad = Rload[r] + qc;
      for (int j = 0; j < 3; j++) {
        const int at = a;
        const Dyn A = dArr[at];
        if (A.Dep > cl || A.nx == NONE) break;
        a = (int)A.nx;
        // The first ejected customer alone may already cost too much: cheapest test first
        if (!isCust(a) || cntArr[a] >= cntC || cntArr[a] > bestW) continue;
        const int acTwLim = cl - A.Dep;
        int tc;
        if (at == u) {
          const int arr = A.Dep + nb[z].d;
          if (arr > cl) continue;
          tc = arr > ce ? arr : ce;
        } else {
          const int64_t adx = (int64_t)cx - xyArr[at].x;
          const int64_t ady = (int64_t)cy - xyArr[at].y;
          const int64_t sqAC = adx * adx + ady * ady;
          if (sqAC > (int64_t)acTwLim * acTwLim + acTwLim) continue;
          const int arr = A.Dep + exactSqrt(sqAC);
          tc = arr > ce ? arr : ce;
        }
        const int depC = tc + cs;
        uint32_t w = 0;
        int load = baseLoad, v = a;
        for (int k = 1; k <= P.elen && isCust(v); k++) {
          w += cntArr[v];
          if (w >= cntC || w > bestW) break;
          load -= TW[v].q;
          v = (int)dArr[v].nx;
          if (load > Q) continue;
          const int cbTwLim = dArr[v].L - depC;
          if (cbTwLim < 0) continue;
          const int64_t bdx = (int64_t)cx - xyArr[v].x;
          const int64_t bdy = (int64_t)cy - xyArr[v].y;
          if (bdx * bdx + bdy * bdy > (int64_t)cbTwLim * cbTwLim + cbTwLim) continue;
          offer(at, k, w);
          break;
        }
      }
    }
    if (ba < 0) return false;
    int ejected[12];
    for (int k = 0; k < bk; k++) {
      int v = (int)D[ba].nx;
      ejected[k] = v;
      remove(v);
    }
    insertAfter(c, ba);
    for (int k = 0; k < bk; k++) {
      int v = ejected[k];
      if (findInsertion(v, true))
        insertAfterKnown(v, bestAfter, bestAc, bestCb);
      else
        out.push_back(v);
    }
    return true;
  }

  // ============================================================================
  // Adaptive-Penalty Infeasible Squeeze Engine (Nagata-Braysy O(1) Time-Warp)
  // Accelerated with 32-byte PDyn (DepF=Ef+s), XY16, SSE2 exactSqrt & depotDist
  // ============================================================================

  inline void pInfeasAdd(int r) {
    if (pIpos[r] >= 0) return;
    pIpos[r] = (int)pInfeasR.size();
    pInfeasR.push_back(r);
  }
  inline void pInfeasDel(int r) {
    int p = pIpos[r];
    if (p < 0) return;
    int top = pInfeasR.back();
    pInfeasR[p] = top;
    pIpos[top] = p;
    pInfeasR.pop_back();
    pIpos[r] = -1;
  }

  // Extra lateness of an arc that is late even on the earliest possible departure (penalised search only)
  int pImp = 0;
  vector<int> pE;
  inline int pX(int a, int c, int d) const {
    if (!pImp) return 0;
    const int ex = pE[a] + d - TW[c].l;
    return ex > 0 ? pImp * ex : 0;
  }
  void pRecomputeRoute(int r, bool reuseDn = false) {
    pTotCapV -= PR[r].capV;
    pTotTwV -= PR[r].twV;
    const int sr = S(r), tr = T(r);
    PD[sr].rt = (int16_t)r;
    PD[sr].pv = NONE;
    PD[sr].DepF = e0;
    PD[sr].TWf = 0;
    PD[sr].prefQ = 0;
    int cur = sr;
    int cnt = 0, load = 0;
    while (true) {
      int nx = (int)PD[cur].nx;
      int d;
      if (reuseDn) {
        d = (int)PD[cur].dn;
      } else {
        d = (cur == sr && nx == tr) ? 0 : pDist(cur, nx);
        PD[cur].dn = (uint16_t)d;
      }
      PD[nx].pv = (uint16_t)cur;
      PD[nx].rt = (int16_t)r;
      const StaticNode& TN = TW[nx];
      int arr = PD[cur].DepF + d;
      int tw = arr > TN.l ? arr - TN.l : 0;
      int ef = arr < TN.e ? TN.e : (arr > TN.l ? TN.l : arr);
      PD[nx].TWf = PD[cur].TWf + tw + pX(cur, nx, d);
      PD[nx].DepF = ef + TN.s;
      if (nx == tr) {
        PD[nx].nx = NONE;
        PD[nx].dn = 0;
        PD[nx].prefQ = load;
        break;
      }
      cnt++;
      load += TN.q;
      PD[nx].prefQ = load;
      cur = nx;
    }

    PD[tr].Lb = H;
    PD[tr].TWb = 0;
    cur = tr;
    while (cur != sr) {
      int pv = (int)PD[cur].pv;
      const StaticNode& TP = TW[pv];
      int dep = PD[cur].Lb - (int)PD[pv].dn - TP.s;
      int tw = dep < TP.e ? TP.e - dep : 0;
      PD[pv].TWb = PD[cur].TWb + tw + pX(pv, cur, (int)PD[pv].dn);
      PD[pv].Lb = dep > TP.l ? TP.l : (dep < TP.e ? TP.e : dep);
      cur = pv;
    }

    PR[r].cnt = cnt;
    PR[r].load = load;
    PR[r].capV = load > Q ? load - Q : 0;
    PR[r].twV = PD[tr].TWf;
    pTotCapV += PR[r].capV;
    pTotTwV += PR[r].twV;
    if (PR[r].capV > 0 || PR[r].twV > 0)
      pInfeasAdd(r);
    else
      pInfeasDel(r);
  }

  void pLoadFromSolver() {
    for (int r : pInfeasR) pIpos[r] = -1;
    pInfeasR.clear();
    pActiveR = activeR;
    pTotCapV = 0;
    pTotTwV = 0;
    for (int i = 1; i <= n; i++) PD[i].rt = -1;
    for (int r : pActiveR) {
      const int sr = S(r), tr = T(r);
      int cur = sr;
      while (true) {
        PD[cur].nx = D[cur].nx;
        PD[cur].pv = D[cur].pv;
        PD[cur].rt = (int16_t)r;
        PD[cur].dn = D[cur].dn;
        if (cur == tr) break;
        cur = (int)D[cur].nx;
      }
      PR[r].capV = 0;
      PR[r].twV = 0;
      pRecomputeRoute(r, true);  // reuses exact D[].dn -> zero sqrts on load!
    }
  }

  inline int pEvalRemoveTW(int u) const {
    const PDyn& U = PD[u];
    const int p = (int)U.pv, x = (int)U.nx, r = (int)U.rt;
    const int dpx = pDist(p, x);
    const int arr = PD[p].DepF + dpx;
    const int tw = arr > PD[x].Lb ? arr - PD[x].Lb : 0;
    return (PD[p].TWf + PD[x].TWb + tw) - PR[r].twV;
  }

  inline int pEvalInsertTW(int a, int c, int ac, int& cbOut) const {
    const PDyn& A = PD[a];
    const StaticNode& TC = TW[c];
    const int b = (int)A.nx, r = (int)A.rt;
    const int arr = A.DepF + ac;
    const int tw1 = arr > TC.l ? arr - TC.l : 0;
    const int ec = arr < TC.e ? TC.e : (arr > TC.l ? TC.l : arr);
    const int cb = isCust(b) ? dist(c, b) : depotDist[c];
    cbOut = cb;
    const int arr2 = ec + TC.s + cb;
    const int tw2 = arr2 > PD[b].Lb ? arr2 - PD[b].Lb : 0;
    return (A.TWf + PD[b].TWb + tw1 + tw2) - PR[r].twV + pX(a, c, ac) + pX(c, b, cb);
  }

  inline int pEvalInsertTWKnownCB(int a, int c, int ac, int cb) const {
    const PDyn& A = PD[a];
    const StaticNode& TC = TW[c];
    const int b = (int)A.nx, r = (int)A.rt;
    const int arr = A.DepF + ac;
    const int tw1 = arr > TC.l ? arr - TC.l : 0;
    const int ec = arr < TC.e ? TC.e : (arr > TC.l ? TC.l : arr);
    const int arr2 = ec + TC.s + cb;
    const int tw2 = arr2 > PD[b].Lb ? arr2 - PD[b].Lb : 0;
    return (A.TWf + PD[b].TWb + tw1 + tw2) - PR[r].twV + pX(a, c, ac) + pX(c, b, cb);
  }

  inline int pEvalReplace1TW(int u, int v, int& d1Out, int& d2Out) const {
    const PDyn& U = PD[u];
    const StaticNode& TV = TW[v];
    const int p = (int)U.pv, x = (int)U.nx, r = (int)U.rt;
    const int d1 = isCust(p) ? dist(p, v) : depotDist[v];
    const int d2 = isCust(x) ? dist(v, x) : depotDist[v];
    d1Out = d1;
    d2Out = d2;
    const int arr = PD[p].DepF + d1;
    const int tw1 = arr > TV.l ? arr - TV.l : 0;
    const int ev = arr < TV.e ? TV.e : (arr > TV.l ? TV.l : arr);
    const int arr2 = ev + TV.s + d2;
    const int tw2 = arr2 > PD[x].Lb ? arr2 - PD[x].Lb : 0;
    return (PD[p].TWf + PD[x].TWb + tw1 + tw2) - PR[r].twV;
  }

  // ---- Penalised fleet search: every customer stays inside K-1 routes; lateness and overload
  // are priced, so the search crosses infeasible space and keeps its progress ----
  inline void pLink(int a, int b) { PD[a].nx = (uint16_t)b, PD[b].pv = (uint16_t)a; }
  void pFix(int r) {
    pRecomputeRoute(r);
    pVer[r] = ++pClock;
    int k = 0;
    double w = 0;
    pPre[S(r)] = 0;
    for (int v = (int)PD[S(r)].nx; v != T(r); v = (int)PD[v].nx) pPos[v] = ++k, pPre[v] = w += pC[v];
    pPos[T(r)] = k + 1, pPre[T(r)] = w;
  }
  long long pRouteDist(int r) const {
    long long d = 0;
    for (int v = S(r); v != T(r); v = (int)PD[v].nx) d += PD[v].dn;
    return d;
  }
  void pTouch(int r) {
    if (pSaved[r]) return;
    pSaved[r] = 1;
    if (pUndoLen == (int)pUndo.size()) pUndo.emplace_back();
    PUndo& u = pUndo[pUndoLen++];
    u.r = r, u.dist = pRouteDist(r), u.late = pLate(r), u.seq.clear();
    for (int v = (int)PD[S(r)].nx; v != T(r); v = (int)PD[v].nx) u.seq.push_back(v);
  }
  void pSetRoute(int r, const vector<int>& seq) {
    int a = S(r);
    for (int v : seq) pLink(a, v), a = v;
    pLink(a, T(r));
    pFix(r);
  }
  void pPush(int c) {
    if (isCust(c) && !pInQ[c]) pInQ[c] = 1, pQueue.push_back(c);
  }
  // Earliest departure and lateness carried along a path being rebuilt
  struct PPath { int at, dep, tw; long long d; };
  inline PPath pFrom(int a) const { return {a, PD[a].DepF, PD[a].TWf, 0}; }
  inline void pAdd(PPath& p, int v) const {
    const StaticNode& N = TW[v];
    const int d = pDist(p.at, v), arr = p.dep + d;
    p.d += d, p.tw += pX(p.at, v, d), p.at = v;
    if (arr > N.l) p.tw += arr - N.l, p.dep = N.l + N.s;
    else p.dep = std::max(arr, N.e) + N.s;
  }
  inline void pEnd(PPath& p, int b) const {
    const int d = pDist(p.at, b);
    p.d += d, p.tw += PD[b].TWb + std::max(0, p.dep + d - PD[b].Lb) + pX(p.at, b, d);
  }

  // Best penalised move around u over its granular neighbours; applies it when it improves
  bool pImprove(int u, double wT, double wC) {
    enum { NO, SWAP, STAR, INTRA };
    struct { int type = NO, i = 0, j = 0, a = 0, b = 0; } m;
    double best = -1e-6;
    const int ru = (int)PD[u].rt, seen = pTested[u];
    pTested[u] = pClock;
    const bool fresh = pVer[ru] > seen;
    int dNew = 0;  // length of the neighbour arc every move below creates
    // Swap the i customers starting at x with the j customers after a (j = 0: relocate)
    auto seg = [&](int x, int i, int a, int j) {
      const int ra = (int)PD[a].rt, p = (int)PD[x].pv;
      long long d0 = PD[p].dn, d1 = PD[a].dn;
      int xe = x, qx = TW[x].q;
      for (int k = 1; k < i; k++) d0 += PD[xe].dn, xe = (int)PD[xe].nx, qx += TW[xe].q;
      d0 += PD[xe].dn;
      int ye = a, qy = 0;
      for (int k = 0; k < j; k++) {
        ye = (int)PD[ye].nx;
        if (!isCust(ye)) return;
        d1 += PD[ye].dn, qy += TW[ye].q;
      }
      const double pen = wT * (pLate(ru) + pLate(ra)) + wC * (PR[ru].capV + PR[ra].capV);
      const int y = (int)PD[xe].nx, z = (int)PD[ye].nx;
      const int kept = PD[a].TWf + PD[z].TWb + PD[p].TWf + PD[y].TWb;  // lateness no swap removes
      if (PF_DW * (double)(dNew - d0 - d1) + wT * kept - pen >= best) return;
      PPath A = pFrom(a);
      for (int k = 0, v = x; k < i; k++, v = (int)PD[v].nx) pAdd(A, v);
      pEnd(A, z);
      if (PF_DW * (double)(A.d - d0 - d1) - pen >= best) return;
      PPath B = pFrom(p);
      for (int k = 0, v = (int)PD[a].nx; k < j; k++, v = (int)PD[v].nx) pAdd(B, v);
      pEnd(B, y);
      const double dp = pPre[xe] - pPre[p] - pPre[ye] + pPre[a];  // weight moved from ru to ra
      const double c = PF_DW * (double)(A.d + B.d - d0 - d1) + wT * (pLam(pSumOf(ra) + dp) * A.tw + pLam(pSumOf(ru) - dp) * B.tw) +
                       wC * (std::max(0, PR[ru].load - qx + qy - Q) +
                             std::max(0, PR[ra].load + qx - qy - Q)) - pen;
      if (c < best) best = c, m = {SWAP, i, j, x, a};
    };
    // New arc a -> b between two routes, tails exchanged
    auto star = [&](int a, int b) {
      const int r1 = (int)PD[a].rt, r2 = (int)PD[b].rt, a2 = (int)PD[b].pv, b2 = (int)PD[a].nx;
      const double pen = wT * (pLate(r1) + pLate(r2)) + wC * (PR[r1].capV + PR[r2].capV);
      const long long d0 = (long long)PD[a].dn + PD[a2].dn;
      const int kept = PD[a].TWf + PD[b].TWb + PD[a2].TWf + PD[b2].TWb;
      if (PF_DW * (double)(dNew - d0) + wT * kept - pen >= best) return;
      PPath A = pFrom(a), B = pFrom(a2);
      const int dA = pDist(a, b), dB = pDist(a2, b2);
      if (PF_DW * (double)(dA + dB - d0) - pen >= best) return;
      pEnd(A, b), pEnd(B, b2);
      const int q1 = PD[a].prefQ + PR[r2].load - PD[a2].prefQ;
      const int q2 = PD[a2].prefQ + PR[r1].load - PD[a].prefQ;
      const double c = PF_DW * (double)(A.d + B.d - d0) + wT * (pLam(pPre[a] + pSumOf(r2) - pPre[a2]) * A.tw + pLam(pPre[a2] + pSumOf(r1) - pPre[a]) * B.tw) +
                       wC * (std::max(0, q1 - Q) + std::max(0, q2 - Q)) - pen;
      if (c < best) best = c, m = {STAR, 0, 0, a, b};
    };
    // Move i customers starting at x to right after a, same route
    auto intra = [&](int x, int i, int a) {
      const int p = (int)PD[x].pv;
      int xe = x;
      for (int k = 1; k < i; k++) xe = (int)PD[xe].nx;
      const int px = pPos[x], pa = isCust(a) ? pPos[a] : 0;
      if (a == p || (pa >= px && pa < px + i)) return;
      const int y = (int)PD[xe].nx, z = (int)PD[a].nx;
      const long long d0 = (long long)PD[p].dn + PD[xe].dn + PD[a].dn;
      if (PF_DW * (double)(dNew - d0) - wT * pLate(ru) >= best) return;
      const long long d1 = (long long)pDist(p, y) + pDist(a, x) + pDist(xe, z);
      if (PF_DW * (double)(d1 - d0) - wT * pLate(ru) >= best) return;
      PPath A = pFrom(pa < px ? a : p);
      auto run = [&](int v, int e) { for (;; v = (int)PD[v].nx) { pAdd(A, v); if (v == e) break; } };
      if (pa < px) run(x, xe), run(z, p), pEnd(A, y);
      else run(y, a), run(x, xe), pEnd(A, z);
      const double c = PF_DW * (double)(d1 - d0) + wT * (pLam(pSumOf(ru)) * A.tw - pLate(ru));
      if (c < best) best = c, m = {INTRA, i, 0, x, a};
    };
    const int x2 = (int)PD[u].pv, dInU = (int)PD[x2].dn, x3 = isCust(x2) ? (int)PD[x2].pv : NONE;
    const int len = 1 + isCust((int)PD[u].nx) +
                    (isCust((int)PD[u].nx) && isCust((int)PD[(int)PD[u].nx].nx));
    // Every swap of 1..len customers from u with 0..2 after a, sharing the partial paths
    struct { int y; long long d0; int q; double w; } X[4];
    {
      long long d0 = dInU;
      double w = 0;
      for (int i = 1, v = u, q = 0; i <= len; i++, v = (int)PD[v].nx)
        d0 += PD[v].dn, q += TW[v].q, w += pC[v], X[i] = {(int)PD[v].nx, d0, q, w};
    }
    auto block = [&](int a) {
      const int ra = (int)PD[a].rt;
      const double pen = wT * (pLate(ru) + pLate(ra)) + wC * (PR[ru].capV + PR[ra].capV);
      struct { int z; long long d1; int q; PPath B; double w; } Y[3];
      int js = 1;
      Y[0] = {(int)PD[a].nx, PD[a].dn, 0, pFrom(x2), 0.0};
      for (; js <= 2 && isCust(Y[js - 1].z); js++) {
        const int v = Y[js - 1].z;
        Y[js] = {(int)PD[v].nx, Y[js - 1].d1 + PD[v].dn, Y[js - 1].q + TW[v].q, Y[js - 1].B, Y[js - 1].w + pC[v]};
        pAdd(Y[js].B, v);
      }
      PPath A0 = pFrom(a);
      for (int i = 1, v = u; i <= len; i++, v = (int)PD[v].nx) {
        pAdd(A0, v);
        const int y = X[i].y;
        for (int j = 0; j < js; j++) {
          const double base = PF_DW * (double)(A0.d + Y[j].B.d - X[i].d0 - Y[j].d1) - pen;
          const double dp = X[i].w - Y[j].w, lA = pLam(pSumOf(ra) + dp), lB = pLam(pSumOf(ru) - dp);
          if (base + wT * (lA * (A0.tw + PD[Y[j].z].TWb) + lB * (Y[j].B.tw + PD[y].TWb)) >= best) continue;
          PPath A = A0, B = Y[j].B;
          pEnd(A, Y[j].z), pEnd(B, y);
          const double c = PF_DW * (double)(A.d + B.d - X[i].d0 - Y[j].d1) + wT * (lA * A.tw + lB * B.tw) +
                           wC * (std::max(0, PR[ru].load - X[i].q + Y[j].q - Q) +
                                 std::max(0, PR[ra].load + X[i].q - Y[j].q - Q)) - pen;
          if (c < best) best = c, m = {SWAP, i, j, u, a};
        }
      }
    };
    auto after = [&](int a) {  // u right after a
      if ((int)PD[a].rt == ru) {
        for (int i = 1; i <= len; i++) intra(u, i, a);
        return;
      }
      block(a);
      star(a, u);
    };
    // Between two routes without violation a new arc must beat one of the arcs it replaces
    auto hopeless = [&](int r, int d, int oldA, int oldB) {
      return PF_GAIN && PF_DW > 0 && PR[ru].twV + PR[ru].capV + PR[r].twV + PR[r].capV == 0 && d >= std::max(oldA, oldB);
    };
    const int dOut = (int)PD[u].dn;
    const Nbr* pn = predNbr.data() + (size_t)u * Kd;
    for (int k = 0, e = std::min(16, predCnt[u]); k < e && m.type == NO; k++) {
      if (hopeless((int)PD[pn[k].id].rt, pn[k].d, dInU, (int)PD[pn[k].id].dn)) continue;
      if (!fresh && pVer[(int)PD[pn[k].id].rt] <= seen) continue;
      dNew = pn[k].d;
      after(pn[k].id);
    }
    const Nbr* sn = succNbr.data() + (size_t)u * Kd;
    for (int k = 0, e = std::min(16, succCnt[u]); k < e && m.type == NO; k++) {  // u right before v
      const int v = sn[k].id, a = (int)PD[v].pv;
      if (!fresh && pVer[(int)PD[v].rt] <= seen) continue;
      if (hopeless((int)PD[v].rt, sn[k].d, dOut, (int)PD[a].dn)) continue;
      dNew = sn[k].d;
      if ((int)PD[v].rt == ru) {
        intra(u, 1, a);
        continue;
      }
      seg(u, 1, a, 0);
      if (isCust(a)) seg(u, 1, (int)PD[a].pv, 1);
      if (isCust(x2)) {
        seg(x2, 2, a, 0);
        if (isCust(x3)) seg(x3, 3, a, 0);
      }
      star(u, v);
    }
    // First in some route: the only place for a customer that hardly anyone can precede
    if (PF_HEAD && m.type == NO && (predCnt[u] < PF_HEAD || (PR[ru].twV && pPos[u] <= 2))) {
      dNew = depotDist[u];
      for (int r : pActiveR) after(S(r));
    }
    if (m.type == NO) return false;
    if (m.type == STAR) {
      const int a = m.a, b = m.b, r1 = (int)PD[a].rt, r2 = (int)PD[b].rt;
      const int a2 = (int)PD[b].pv, b2 = (int)PD[a].nx, l1 = (int)PD[T(r1)].pv, l2 = (int)PD[T(r2)].pv;
      pTouch(r1), pTouch(r2);
      pLink(a, b), pLink(l2, T(r1));
      if (b2 == T(r1)) pLink(a2, T(r2));
      else pLink(a2, b2), pLink(l1, T(r2));
      pFix(r1), pFix(r2);
      pPush(a), pPush(b), pPush(a2), pPush(b2);
      return true;
    }
    const int x = m.a, a = m.b, p = (int)PD[x].pv, ra = (int)PD[a].rt;
    int xe = x, ye = a;
    for (int k = 1; k < m.i; k++) xe = (int)PD[xe].nx;
    for (int k = 0; k < m.j; k++) ye = (int)PD[ye].nx;
    const int y = (int)PD[xe].nx, ys = (int)PD[a].nx, z = (int)PD[ye].nx;
    pTouch(ru), pTouch(ra);
    if (m.j) pLink(p, ys), pLink(ye, y);
    else pLink(p, y);
    pLink(a, x), pLink(xe, z);
    pFix(ru);
    if (ra != ru) pFix(ra);
    for (int v : {p, x, xe, y, a, z, ys, ye}) pPush(v);
    return true;
  }

  // Lateness without the extra charge of the impossible arcs
  int pRawLate() const {
    int late = 0;
    for (int r : pActiveR) {
      int dep = e0;
      for (int a = S(r), v; a != T(r); a = v) {
        v = (int)PD[a].nx;
        const int arr = dep + (int)PD[a].dn, l = TW[v].l;
        late += std::max(0, arr - l), dep = std::max(std::min(arr, l), (int)TW[v].e) + TW[v].s;
      }
    }
    return late;
  }
  // Customers of late routes get dearer, all weights fade
  void pReprice() {
    for (int c = 1; c <= n; c++) pC[c] *= PF_DECAY;
    const double g = PF_GROW * (double)pActiveR.size() / n;
    for (int r : pActiveR) {
      const double add = PR[r].twV ? g : 0.0;
      double w = 0;
      for (int v = (int)PD[S(r)].nx; v != T(r); v = (int)PD[v].nx) pPre[v] = w += pC[v] += add;
      pPre[T(r)] = w, pVer[r] = ++pClock;
    }
  }
  // Take out up to l customers from a on
  void pCut(int a, int l) {
    const int r = (int)PD[a].rt, p = (int)PD[a].pv;
    pTouch(r);
    for (int i = 0; i < l && isCust(a); i++) {
      const int nx = (int)PD[a].nx;
      order.push_back(a), PD[a].rt = -1, a = nx;
    }
    pLink(p, a);
    pFix(r);
    pPush(p), pPush(a);
  }
  void pCutAround(int c) {
    const int l = 1 + rng.below(std::min(PF_KL, PR[(int)PD[c].rt].cnt));
    int a = c;
    for (int back = rng.below(l); back > 0 && isCust((int)PD[a].pv); back--) a = (int)PD[a].pv;
    pCut(a, l);
  }

  // Strings around a seed (half the time from a late route) leave and come back at least penalty
  void pKick(double wT, double wC) {
    int seed = 1 + rng.below(n);
    if (!pInfeasR.empty() && rng.real() < (pTotTwV <= PF_NEAR ? 0.9 : 0.5)) {
      const int r = pInfeasR[rng.below((int)pInfeasR.size())];
      int k = rng.below(std::max(1, PR[r].cnt)), v = (int)PD[S(r)].nx;
      while (k-- > 0) v = (int)PD[v].nx;
      if (isCust(v)) seed = v;
    }
    const int routes = 1 + rng.below(PF_KR), first = pUndoLen;
    order.clear();
    if (PF_FOCUS > 0 && pTotTwV > 0 && rng.real() < PF_FOCUS) {
      int top = -1;
      for (int r : pInfeasR)
        if (top < 0 || PR[r].twV > PR[top].twV) top = r;
      if (top >= 0 && 2 * PR[top].twV >= pTotTwV && PR[top].cnt > 1) {
        // A string of the late route, its tail half of the time, and then strings of the routes whose
        // customers can directly precede or follow one of the removed ones in time
        const int l = 1 + rng.below(std::min(PF_KL, PR[top].cnt));
        int a = (int)PD[T(top)].pv;
        for (int back = rng.below(2) ? 0 : rng.below(PR[top].cnt); back > 0; back--) a = (int)PD[a].pv;
        for (int k = 1; k < l && isCust((int)PD[a].pv); k++) a = (int)PD[a].pv;
        pCut(a, l);
        const int c = order[rng.below((int)order.size())];
        const Nbr *pn = predNbr.data() + (size_t)c * Kd, *sn = succNbr.data() + (size_t)c * Kd;
        const int extra = 1 + rng.below(std::max(1, PF_KR - 1));
        for (int k = 0; k < 2 * Kd && pUndoLen - first <= extra; k++) {
          const int h = k / 2;
          if (h >= (k & 1 ? predCnt[c] : succCnt[c])) continue;
          const int v = (k & 1 ? pn : sn)[h].id, r = (int)PD[v].rt;
          if (r >= 0 && !pSaved[r]) pCutAround(v);
        }
        seed = 0;
      }
    }
    const Nbr* nb = nbr.data() + (size_t)seed * K;
    for (int k = 0; seed && k < K && pUndoLen - first < routes; k++) {
      const int c = nb[k].id, r = (int)PD[c].rt;
      if (r >= 0 && !pSaved[r]) pCutAround(c);
    }
    const int m = (int)order.size(), how = rng.below(3);
    for (int i = m - 1; i > 0; i--) std::swap(order[i], order[rng.below(i + 1)]);
    if (how == 1)
      std::stable_sort(order.begin(), order.end(), [&](int i, int j) { return TW[i].l - TW[i].e < TW[j].l - TW[j].e; });
    else if (how == 2)
      std::stable_sort(order.begin(), order.end(), [&](int i, int j) { return depotDist[i] > depotDist[j]; });
    for (int c : order) {
      pInsertMinPen(c, wC, wT, PF_DW, 0.01);
      pPush(c), pPush((int)PD[c].pv), pPush((int)PD[c].nx);
    }
    for (int k = first; k < pUndoLen; k++) pFix(pUndo[k].r);
  }

#ifdef PF_LOG
  // Where the lateness is: per late route, customers and minutes late at each
  void pLogLate(const char* tag, long long it) const {
    fprintf(stderr, "onde %s it=%lld tw=%d", tag, it, pTotTwV);
    for (int r : pActiveR) {
      if (PR[r].twV == 0) continue;
      fprintf(stderr, " | rota %d cli=%d carga=%d/%d tw=%d:", r, PR[r].cnt, PR[r].load, Q, PR[r].twV);
      for (int a = S(r), v = (int)PD[a].nx;; a = v, v = (int)PD[v].nx) {
        const int late = PD[v].TWf - PD[a].TWf;
        if (late > 0) fprintf(stderr, " %d+%d(pos %d)", isCust(v) ? v : 0, late, isCust(v) ? pPos[v] : PR[r].cnt + 1);
        if (v == T(r)) break;
      }
    }
    fprintf(stderr, "\n");
  }
#endif

  // From the loaded complete solution, look for one with a route less. True: loaded and verified.
  bool penalisedFleet(double deadline, long long& itTotal) {
    pLog = false;
    pE.assign(3 * n + 3, e0);
    for (int c = 1; c <= n; c++) pE[c] = std::max(e0 + depotDist[c], (int)TW[c].e) + TW[c].s;
    pImp = PF_IMP;
    pLoadFromSolver();
    pVer.assign(n + 1, 0), pTested.assign(n + 1, -1), pClock = 0;
    pSaved.assign(n + 1, 0), pPos.assign(3 * n + 3, 0), pInQ.assign(n + 1, 0);
    pC.assign(3 * n + 3, 0.0), pPre.assign(3 * n + 3, 0.0);
    pQueue.clear(), pUndoLen = 0;
    const double avgE = (double)total / std::max(1, n + used);
    double wT = PF_W0;
    const double wC = 20.0 * avgE / std::max(1.0, avgQ);
    int drop = pActiveR[0];
    for (int r : pActiveR)
      if (PR[r].cnt < PR[drop].cnt) drop = r;
    vector<int> out;
    for (int v = (int)PD[S(drop)].nx; v != T(drop); v = (int)PD[v].nx) out.push_back(v);
    for (int v : out) PD[v].rt = -1;
    pLink(S(drop), T(drop));
    pRecomputeRoute(drop);
    pActiveR.erase(std::find(pActiveR.begin(), pActiveR.end(), drop));
    for (int c : out) pInsertMinPen(c, wC, wT, PF_DW);
    for (int r : pActiveR) pFix(r);
    pLog = true;

    long long D0 = 0, it = 0;
    for (int r : pActiveR) D0 += pRouteDist(r);
    double T = PF_T0 * avgE;
    const double start = elapsed(), span = std::max(1e-9, deadline - start);
    const int tw0 = pTotTwV;
    int minTw = tw0, minRaw = pRawLate();
#ifdef PF_REAL  // tuning runs: same real time for every variant
    const double wall0 = wall();
#endif
    while (pTotTwV > 0 || pTotCapV > 0) {
      if ((it & 15) == 0) {
        #ifdef PF_REAL
        const double t = start + wall() - wall0, g = (t - start) / span * PF_CYC, f = g - std::floor(g);
#else
        const double t = elapsed(), g = (t - start) / span * PF_CYC, f = g - std::floor(g);
#endif
        if (g_stop || t >= deadline) break;
        // A reachable target loses most of its lateness early; otherwise leave the time to Phase 2
        if (t - start > PF_QUIT * span && minTw > 0.5 * tw0 && minTw > 5 * avgE) break;
        T = PF_T0 * avgE * std::pow(PF_T1 / PF_T0, f);
        wT = PF_W0 * std::pow(PF_W1 / PF_W0, f);
#ifdef PF_LOG
        if (it % 100000 == 0) {
          fprintf(stderr, "penal k=%d f=%.2f tw=%d cap=%d dist=%lld w=%.1f menor=%d real=%.0f\n",
                  (int)pActiveR.size(), g, pTotTwV, pTotCapV, D0, wT, minTw, wall()), pLogLate("amostra", it);
        }
#endif
      }
      it++, itTotal++;
      tick(OP_PSTEP, 4);
      const int cap0 = pTotCapV;
      for (int k = 0; k < pUndoLen; k++) pSaved[pUndo[k].r] = 0;
      pUndoLen = 0;
      pKick(wT, wC);
      int pCalls = 0;
      for (size_t h = 0; h < pQueue.size() && h < 400; h++) {
        const int u = pQueue[h];
        pInQ[u] = 0;
        for (int g = 0; g < 8; g++) {
          pCalls++;
          if (!pImprove(u, wT, wC)) break;
        }
      }
      tick(OP_PSTEP, pCalls);
      for (int u : pQueue) pInQ[u] = 0;
      pQueue.clear();
      long long D1 = D0;
      double dLate = 0;
      for (int k = 0; k < pUndoLen; k++) {
        const int r = pUndo[k].r;
        D1 += pRouteDist(r) - pUndo[k].dist, dLate += pLate(r) - pUndo[k].late;
      }
      const double delta = PF_DW * (double)(D1 - D0) + wT * dLate + wC * (pTotCapV - cap0);
      if (delta < -T * std::log(rng.real() + 1e-300)) {
        D0 = D1;
      } else {
        for (int k = 0; k < pUndoLen; k++) pSetRoute(pUndo[k].r, pUndo[k].seq);
      }
      if (PF_GROW > 0 && it % PF_EVERY == 0) pReprice();
#ifdef PF_LOG
      if (pTotTwV < minTw && pTotTwV <= 60) pLogLate("menor", it);
#endif
      if (pTotTwV < minTw) {
        minTw = pTotTwV;
        if (PF_IMP) minRaw = std::min(minRaw, pRawLate());
        else minRaw = minTw;
      }
    }
    pLog = false, pImp = 0;
    if (pTotTwV > 0 || pTotCapV > 0) {
      fprintf(stderr, "sem corte penal k=%d tw=%d menor=%d it=%lld virtual=%.2f real=%.2f\n",
              (int)pActiveR.size(), pRawLate(), minRaw, it, elapsed(), wall());
      return false;
    }
    maxRoutes = (int)pActiveR.size();
    if (!pVerifyAndImport({})) return false;
    syncBestFull();
    fprintf(stderr, "corte penal rotas=%d dist=%lld it=%lld virtual=%.2f\n", used, total, it, elapsed());
    return true;
  }

  // ---- Recombination of complete K-1 solutions that still have lateness (PF_SREX) ----
  struct PSol { vector<vector<int>> r; int tw = 1 << 30; long long d = 0; };
  void pSnap(PSol& o) const {
    o.r.resize(pActiveR.size()), o.tw = pTotTwV, o.d = 0;
    for (size_t i = 0; i < pActiveR.size(); i++) {
      const int r = pActiveR[i];
      o.r[i].clear(), o.d += pRouteDist(r);
      for (int v = (int)PD[S(r)].nx; v != T(r); v = (int)PD[v].nx) o.r[i].push_back(v);
    }
  }
  void pLoad(const vector<vector<int>>& R) {
    for (int c = 1; c <= n; c++) PD[c].rt = -1, pC[c] = 0;
    for (size_t i = 0; i < pActiveR.size(); i++) pSetRoute(pActiveR[i], R[i]);
  }
  void pSearchQueue(double wT, double wC) {
    for (size_t h = 0; h < pQueue.size() && h < 400; h++) {
      const int u = pQueue[h];
      pInQ[u] = 0;
      for (int g = 0; g < 8 && pImprove(u, wT, wC); g++) {}
    }
    for (int u : pQueue) pInQ[u] = 0;
    pQueue.clear();
  }
  // Annealing from the loaded state until endT or maxIt steps; best = least late state seen. True: feasible.
  bool pAnneal(double endT, long long maxIt, double Ta, double Tb, double wa, double wb, double wC, PSol& best,
               long long& itTotal) {
    long long D0 = 0;
    for (int r : pActiveR) D0 += pRouteDist(r);
    const double start = elapsed(), span = std::max(1e-9, endT - start);
    double T = Ta, wT = wa;
    pSnap(best);
    for (long long it = 0; pTotTwV > 0 || pTotCapV > 0; it++, itTotal++) {
      if ((it & 15) == 0) {
        const double t = elapsed(), f = std::min(1.0, std::max((t - start) / span, (double)it / maxIt));
        if (g_stop || f >= 1.0) return false;
        T = Ta * std::pow(Tb / Ta, f), wT = wa * std::pow(wb / wa, f);
      }
      tick(OP_PSTEP);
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
      if (PF_GROW > 0 && it % PF_EVERY == PF_EVERY - 1) pReprice();
      if (pTotCapV == 0 && pTotTwV < best.tw) pSnap(best);
    }
    return true;
  }
  // Child of A: the routes around a late one are replaced by the routes of B that share their customers
  void pCross(const PSol& A, const PSol& B, double wT, double wC) {
    const int R = (int)A.r.size(), m = 1 + rng.below(std::min(8, R / 2));
    vector<int> late, inA(R, 0), inB(R, 0), ownA(n + 1), ownB(n + 1), cnt(R);
    for (int i = 0; i < R; i++) {
      if (PR[pActiveR[i]].twV) late.push_back(i);
      for (int c : A.r[i]) ownA[c] = i;
      for (int c : B.r[i]) ownB[c] = i;
    }
    vector<int> sa{late.empty() ? rng.below(R) : late[rng.below((int)late.size())]}, sb;
    inA[sa[0]] = 1;
    auto grow = [&](const vector<vector<int>>& from, const vector<int>& set, const vector<int>& own, vector<int>& in,
                    vector<int>& to) {
      std::fill(cnt.begin(), cnt.end(), 0);
      for (int i : set)
        for (int c : from[i]) cnt[own[c]]++;
      int b = -1;
      for (int i = 0; i < R; i++)
        if (!in[i] && (b < 0 || cnt[i] > cnt[b] || (cnt[i] == cnt[b] && rng.below(2)))) b = i;
      in[b] = 1, to.push_back(b);
    };
    while ((int)sb.size() < m) {
      grow(A.r, sa, ownB, inB, sb);
      if ((int)sa.size() < m) grow(B.r, sb, ownA, inA, sa);
    }
    vector<char> moved(n + 1, 0);
    for (int i : sb)
      for (int c : B.r[i]) moved[c] = 1;
    vector<vector<int>> ch(R);
    vector<int> out, touch;
    for (int i = 0; i < R; i++) {
      if (inA[i]) {
        for (int c : A.r[i])
          if (!moved[c]) out.push_back(c);
        continue;
      }
      for (int c : A.r[i])
        if (!moved[c]) ch[i].push_back(c);
      if (ch[i].size() != A.r[i].size()) touch.push_back(i);
    }
    for (int k = 0; k < m; k++) ch[sa[k]] = B.r[sb[k]], touch.push_back(sa[k]);
    pLoad(ch);
    for (int i = (int)out.size() - 1; i > 0; i--) std::swap(out[i], out[rng.below(i + 1)]);
    for (int c : out) pInsertMinPen(c, wC, wT, 1.0, 0.01), pPush(c);
    for (int r : pActiveR) pFix(r);
    for (int k = 0; k < pUndoLen; k++) pSaved[pUndo[k].r] = 0;
    pUndoLen = 0;
    for (int i : touch)
      for (int c : ch[i]) pPush(c);
    pLog = true;
    pSearchQueue(wT, wC);
  }
  // Several independent K-1 solutions first, then children of pairs until one has no lateness
  bool penalisedRecomb(double deadline, long long& it) {
    pLog = false;
    pLoadFromSolver();
    pVer.assign(n + 1, 0), pTested.assign(n + 1, -1), pClock = 0;
    pSaved.assign(n + 1, 0), pPos.assign(3 * n + 3, 0), pInQ.assign(n + 1, 0);
    pC.assign(3 * n + 3, 0.0), pPre.assign(3 * n + 3, 0.0);
    pQueue.clear(), pUndoLen = 0;
    const double avgE = (double)total / std::max(1, n + used), wC = 20.0 * avgE / std::max(1.0, avgQ);
    int drop = pActiveR[0];
    for (int r : pActiveR)
      if (PR[r].cnt < PR[drop].cnt) drop = r;
    vector<int> out;
    for (int v = (int)PD[S(drop)].nx; v != T(drop); v = (int)PD[v].nx) out.push_back(v);
    for (int v : out) PD[v].rt = -1;
    pLink(S(drop), T(drop));
    pRecomputeRoute(drop);
    pActiveR.erase(std::find(pActiveR.begin(), pActiveR.end(), drop));
    for (int c : out) pInsertMinPen(c, wC, PF_W0, PF_DW);
    for (int r : pActiveR) pFix(r);
    pLog = true;
    PSol s0, kid;
    pSnap(s0);
    vector<PSol> pool(PF_POOL);
    const double start = elapsed(), slot = PF_PAR * (deadline - start) / PF_POOL;
    bool ok = false;
    for (int i = 0; i < PF_POOL && !ok && !g_stop; i++) {
      pLoad(s0.r);
      ok = pAnneal(start + (i + 1) * slot, 1LL << 40, PF_T0 * avgE, PF_T1 * avgE, PF_W0, PF_W1, wC, pool[i], it);
      if (!ok && i == 0 && pool[0].tw > 0.5 * s0.tw && pool[0].tw > 5 * avgE) break;
    }
    const bool lost = !ok && pool[0].tw > 0.5 * s0.tw && pool[0].tw > 5 * avgE;
    if (!ok) {
      fprintf(stderr, "pais:");
      for (auto& q : pool) fprintf(stderr, " %d", q.tw);
      fprintf(stderr, " virtual=%.2f\n", elapsed());
    }
    long long kids = 0, better = 0;
    while (!ok && !lost && !g_stop && elapsed() < deadline) {
      const int a = rng.below(PF_POOL), b = (a + 1 + rng.below(PF_POOL - 1)) % PF_POOL;
      pLoad(pool[a].r);
      pCross(pool[a], pool[PF_SELF ? a : b], PF_W1, wC);
      ok = pAnneal(deadline, PF_EDU, PF_TE * avgE, PF_T1 * avgE, 5.0, PF_W1, wC, kid, it);
      kids++;
      if (!ok && (kid.tw < pool[a].tw || (kid.tw == pool[a].tw && kid.d < pool[a].d)))
        better += kid.tw < pool[a].tw, std::swap(pool[a], kid);
    }
    pLog = false;
    int m = 1 << 30;
    for (auto& q : pool) m = std::min(m, q.tw);
    fprintf(stderr, "recombinacao filhos=%lld melhores=%lld menor=%d\n", kids, better, m);
    if (!ok) {
      fprintf(stderr, "sem corte penal k=%d tw=%d menor=%d it=%lld virtual=%.2f real=%.2f\n", (int)pActiveR.size(), m, m, it,
              elapsed(), wall());
      return false;
    }
    maxRoutes = (int)pActiveR.size();
    if (!pVerifyAndImport({})) return false;
    syncBestFull();
    fprintf(stderr, "corte penal rotas=%d dist=%lld it=%lld virtual=%.2f\n", used, total, it, elapsed());
    return true;
  }

  // Insert unrouted customer c into PD at minimum-penalty position
  bool pInsertMinPen(int c, double aCap, double aTw, double aDist, double blink = 0) {
    const int qc = TW[c].q;
    double bestSc = 1e300;
    int bestA = -1;

    auto evalA = [&](int a, int ac) {
      int r = (int)PD[a].rt;
      if (r < 0 || (blink > 0 && rng.real() < blink)) return;
      int cb = 0;
      int dTw = pEvalInsertTW(a, c, ac, cb);
      int nCap = std::max(0, PR[r].load + qc - Q);
      int dCap = nCap - PR[r].capV;
      int dDist = ac + cb - (int)PD[a].dn;
      double sc = aCap * dCap + aTw * (blink > 0 ? pLam(pSumOf(r)) : 1.0) * dTw + aDist * dDist;
      if (sc < bestSc) {
        bestSc = sc;
        bestA = a;
      }
    };

    auto evalBeforeV = [&](int v, int cb) {
      int r = (int)PD[v].rt;
      if (r < 0) return;
      int a = (int)PD[v].pv;
      int ac = isCust(a) ? dist(a, c) : depotDist[c];
      int dTw = pEvalInsertTWKnownCB(a, c, ac, cb);
      int nCap = std::max(0, PR[r].load + qc - Q);
      int dCap = nCap - PR[r].capV;
      int dDist = ac + cb - (int)PD[a].dn;
      double sc = aCap * dCap + aTw * (blink > 0 ? pLam(pSumOf(r)) : 1.0) * dTw + aDist * dDist;
      if (sc < bestSc) {
        bestSc = sc;
        bestA = a;
      }
    };

    const int pc = predCnt[c];
    const Nbr* __restrict pn = predNbr.data() + (size_t)c * Kd;
    for (int k = 0; k < pc; k++) {
      int u = pn[k].id;
      if (PD[u].rt >= 0) evalA(u, pn[k].d);
    }
    const int sc = succCnt[c];
    const Nbr* __restrict sn = succNbr.data() + (size_t)c * Kd;
    for (int k = 0; k < sc; k++) {
      int v = sn[k].id;
      if (PD[v].rt >= 0) evalBeforeV(v, sn[k].d);
    }
    if (PF_HEAD && blink > 0 && predCnt[c] < PF_HEAD)
      for (int r : pActiveR) evalA(S(r), depotDist[c]);
    const int nl = blink > 0 && bestA >= 0 ? 0 : std::min(40, K);
    const Nbr* __restrict nb = nbr.data() + (size_t)c * K;
    for (int k = 1; k < nl; k++) {
      int u = nb[k].id;
      if (PD[u].rt < 0) continue;
      evalA(u, nb[k].d);
      evalBeforeV(u, nb[k].d);
    }

    if (bestA < 0) {
      for (int r : pActiveR) {
        if (!PR[r].cnt) continue;
        const int tr = T(r);
        for (int a = S(r); a != tr; a = (int)PD[a].nx) {
          evalA(a, isCust(a) ? dist(a, c) : depotDist[c]);
        }
      }
    }
    if (bestA < 0) return false;

    int b = (int)PD[bestA].nx, r = (int)PD[bestA].rt;
    if (pLog) pTouch(r);
    PD[bestA].nx = (uint16_t)c;
    PD[c].pv = (uint16_t)bestA;
    PD[c].nx = (uint16_t)b;
    PD[b].pv = (uint16_t)c;
    PD[c].rt = (int16_t)r;
    pRecomputeRoute(r);
    return true;
  }

  // Independent exact verifier + importer from SqueezeEngine back to Solver
  // (MUST be called outside any open begin()/commit() transaction!)
  bool pVerifyAndImport(const vector<int>& remainingAbs) {
    if (pTotCapV != 0 || pTotTwV != 0) return false;

    std::fill(pSeenCust.begin(), pSeenCust.end(), 0);
    for (int c : remainingAbs) {
      if (!isCust(c) || pSeenCust[c]) return false;
      pSeenCust[c] = 2;
    }

    int routeCount = 0;
    long long checkTotal = 0;
    for (int r : pActiveR) {
      if (PR[r].cnt == 0) continue;
      routeCount++;
      const int sr = S(r), tr = T(r);
      int t = e0, prev = sr, load = 0, cnt = 0;
      for (int v = (int)PD[sr].nx; v != tr; v = (int)PD[v].nx) {
        if (!isCust(v) || pSeenCust[v]) return false;
        pSeenCust[v] = 1;
        int d = isCust(prev) ? dist(prev, v) : depotDist[v];
        checkTotal += d;
        const StaticNode& TV = TW[v];
        int arr = t + TW[prev].s + d;
        t = arr > TV.e ? arr : TV.e;
        if (t > TV.l) return false;
        load += TV.q;
        if (load > Q) return false;
        cnt++;
        prev = v;
      }
      int dend = depotDist[prev];
      checkTotal += dend;
      if (t + TW[prev].s + dend > H) return false;
      if (cnt != PR[r].cnt || load != PR[r].load) return false;
    }
    if (routeCount > maxRoutes) return false;
    for (int i = 1; i <= n; i++) {
      if (pSeenCust[i] == 0) return false;
    }

    // Passed 100% independent verification! Import cleanly into SoA Solver.
    bumpAll();
    int maxRId = std::max(nextRouteId, bNextRouteId);
    for (int r : pActiveR)
      if (r + 1 > maxRId) maxRId = r + 1;
    nextRouteId = maxRId;

    for (int i = 1; i <= n; i++) {
      markDirtyNode(i);
      D[i] = Dyn{0, H, -1, 0, NONE, NONE};
    }
    for (int r = 0; r < nextRouteId; r++) {
      markDirtyNode(S(r));
      markDirtyNode(T(r));
      markDirtyRoute(r);
      D[S(r)] = Dyn{e0, H, (int16_t)r, 0, (uint16_t)T(r), NONE};
      D[T(r)] = Dyn{e0, H, (int16_t)r, 0, NONE, (uint16_t)S(r)};
      Rload[r] = 0;
      Rcnt[r] = 0;
      fpos[r] = -1;
      apos[r] = -1;
      pUsedR[r] = 0;
    }
    activeR.clear();
    freeR.clear();

    for (int r : pActiveR) {
      if (PR[r].cnt == 0) continue;
      pUsedR[r] = 1;
      apos[r] = (int)activeR.size();
      activeR.push_back(r);
      const int sr = S(r), tr = T(r);
      int cur = sr;
      while (true) {
        int nx = (int)PD[cur].nx;
        D[cur] = Dyn{PD[cur].DepF, PD[cur].Lb, (int16_t)r, PD[cur].dn, PD[cur].nx, PD[cur].pv};
        if (cur == tr) break;
        cur = nx;
      }
      Rload[r] = PR[r].load;
      Rcnt[r] = PR[r].cnt;
    }
    for (int r = 0; r < nextRouteId; r++) {
      if (!pUsedR[r]) {
        fpos[r] = (int)freeR.size();
        freeR.push_back(r);
      }
    }
    used = (int)activeR.size();
    if (used < maxRoutes) {
      maxRoutes = used;
      updateCapFlags();
    }
    total = checkTotal;
    absent = remainingAbs;
    return true;
  }

  // Adaptive-penalty tabu descent driving (pTotCapV, pTotTwV) -> (0, 0)
  bool pRunTabu(int maxSteps, double maxSec) {
    if (pTotCapV == 0 && pTotTwV == 0) return true;
    double tStart = elapsed();
    const double baseCap = 1.0 / std::max(1.0, avgQ);
    const double baseTw = 1.0 / std::max(1.0, (double)H * 0.04);
    double wCap = capTight ? 1.5 : 1.0;
    double wTw = 1.5;
    const double aDist = 0.0005 / std::max(1.0, (double)H * 0.02);

    std::fill(pTabu.begin(), pTabu.end(), 0);
    std::fill(pRouteTabu.begin(), pRouteTabu.end(), 0);
    double bestNorm = pTotCapV * baseCap + pTotTwV * baseTw;

    enum MoveType {
      MV_NONE = 0,
      MV_RELOC,
      MV_SWAP11,
      MV_SWAP21,
      MV_2OPTS,
      MV_INTRA_REL,
      MV_INTRA_2OPT
    };

    for (int step = 1; step <= maxSteps; step++) {
      tick(OP_TABU);
      if (pTotCapV == 0 && pTotTwV == 0) return true;
      if ((step & 15) == 0 && (g_stop || elapsed() - tStart > maxSec)) break;
      if (pInfeasR.empty()) break;

      if ((step & 7) == 0) {
        if (pTotCapV > 0 && pTotTwV == 0) {
          wCap = std::min(wCap * 1.22, 40.0);
          wTw = std::max(wTw * 0.88, 0.30);
        } else if (pTotTwV > 0 && pTotCapV == 0) {
          wTw = std::min(wTw * 1.22, 40.0);
          wCap = std::max(wCap * 0.88, 0.30);
        } else if (pTotCapV > 0 && pTotTwV > 0) {
          if (pTotCapV * baseCap > pTotTwV * baseTw)
            wCap = std::min(wCap * 1.12, 40.0);
          else
            wTw = std::min(wTw * 1.12, 40.0);
        }
      }
      const double aCap = wCap * baseCap;
      const double aTw = wTw * baseTw;

      // Pick infeasible route: 50% smallest violation (extinguish fast), 50% random (diffuse)
      int r = pInfeasR[0];
      if (pInfeasR.size() > 1) {
        if (step & 1) {
          r = pInfeasR[rng.below((int)pInfeasR.size())];
        } else {
          double bestV = 1e300;
          for (int candR : pInfeasR) {
            double v = PR[candR].capV * baseCap + PR[candR].twV * baseTw;
            if (v < bestV) bestV = v, r = candR;
          }
        }
      }

      MoveType bType = MV_NONE, fbType = MV_NONE;
      int bA = -1, bB = -1, fbA = -1, fbB = -1;
      double bSc = 1e300, fbSc = 1e300;

      auto offer = [&](MoveType tp, int arg1, int arg2, int dCap, int dTw, int dDist,
                       bool isTabu) {
        int nCap = pTotCapV + dCap;
        int nTw = pTotTwV + dTw;
        double sc = aCap * dCap + aTw * dTw + aDist * dDist + 1e-6 * rng.real();
        bool feasible = (nCap == 0 && nTw == 0);
        double norm = nCap * baseCap + nTw * baseTw;
        bool asp = feasible || (norm < bestNorm - 1e-9);
        if (!isTabu || asp) {
          if (feasible) sc -= 1e9;
          if (sc < bSc) {
            bSc = sc;
            bType = tp;
            bA = arg1;
            bB = arg2;
          }
        } else {
          if (sc < fbSc) {
            fbSc = sc;
            fbType = tp;
            fbA = arg1;
            fbB = arg2;
          }
        }
      };

      // True (consuming the draw offer() would make) if a move cannot become the best one of its
      // class even at the given lower bounds of its time warp and distance changes
      auto hopeless = [&](int dCap, int lbTw, int lbDist, bool maybeTabu) {
        const double lim = (maybeTabu && fbSc > bSc ? fbSc : bSc) + 1e-6;
        if (aCap * dCap + aTw * lbTw + aDist * lbDist <= lim) return false;
        if (pTotCapV + dCap == 0 && pTotTwV + lbTw <= 0) return false;  // may reach feasibility
        rng.next();
        return true;
      };

      const bool rCapOnly = (PR[r].capV > 0 && PR[r].twV == 0);
      const int rCapV = PR[r].capV, rLoad = PR[r].load;
      const int tr = T(r);

      // Scan every customer u on infeasible route r
      for (int u = (int)PD[S(r)].nx; u != tr; u = (int)PD[u].nx) {
        const StaticNode TU = TW[u];
        const int qu = TU.q;
        const int remCap1 = std::max(0, rLoad - qu - Q) - rCapV;
        const int remTw1 = pEvalRemoveTW(u);
        const int pu = (int)PD[u].pv, nu = (int)PD[u].nx;
        const int remDist1 = pDist(pu, nu) - (int)PD[pu].dn - (int)PD[u].dn;
        const bool uTabu = (pTabu[u] > step);
        const int lbTw1 = PD[pu].TWf + PD[nu].TWb - PR[r].twV;  // u replaced at no new time warp

        // 1. Inter-route Relocate OUT
        const int pc = std::min(18, predCnt[u]);
        const Nbr* __restrict pn = predNbr.data() + (size_t)u * Kd;
        for (int k = 0; k < pc; k++) {
          int w = pn[k].id, r2 = (int)PD[w].rt;
          if (r2 < 0 || r2 == r) continue;
          int dCap2 = std::max(0, PR[r2].load + qu - Q) - PR[r2].capV;
          if (rCapOnly && (remCap1 >= 0 || remCap1 + dCap2 > 25)) continue;
          int cb = 0;
          if (hopeless(remCap1 + dCap2, remTw1 + PD[w].TWf + PD[PD[w].nx].TWb - PR[r2].twV,
                       remDist1 + pn[k].d - (int)PD[w].dn, uTabu || pRouteTabu[r2] > step))
            continue;
          int dTw2 = pEvalInsertTW(w, u, pn[k].d, cb);
          int dDist = remDist1 + pn[k].d + cb - (int)PD[w].dn;
          bool rTabu = (dCap2 > 0 || dTw2 > 0) && (pRouteTabu[r2] > step);
          offer(MV_RELOC, u, w, remCap1 + dCap2, remTw1 + dTw2, dDist, uTabu || rTabu);
        }
        const int sc = std::min(18, succCnt[u]);
        const Nbr* __restrict sn = succNbr.data() + (size_t)u * Kd;
        for (int k = 0; k < sc; k++) {
          int v = sn[k].id, r2 = (int)PD[v].rt;
          if (r2 < 0 || r2 == r) continue;
          int dCap2 = std::max(0, PR[r2].load + qu - Q) - PR[r2].capV;
          if (rCapOnly && (remCap1 >= 0 || remCap1 + dCap2 > 25)) continue;
          int w = (int)PD[v].pv;
          if (hopeless(remCap1 + dCap2, remTw1 + PD[w].TWf + PD[v].TWb - PR[r2].twV,
                       remDist1 + sn[k].d - (int)PD[w].dn, uTabu || pRouteTabu[r2] > step))
            continue;
          int wu = isCust(w) ? dist(w, u) : depotDist[u];
          int cb = sn[k].d;
          int dTw2 = pEvalInsertTWKnownCB(w, u, wu, cb);
          int dDist = remDist1 + wu + cb - (int)PD[w].dn;
          bool rTabu = (dCap2 > 0 || dTw2 > 0) && (pRouteTabu[r2] > step);
          offer(MV_RELOC, u, w, remCap1 + dCap2, remTw1 + dTw2, dDist, uTabu || rTabu);
        }

        // 2. Inter-route 1-1 Swap
        const int nl = std::min(24, K);
        const Nbr* __restrict nb = nbr.data() + (size_t)u * K;
        for (int k = 1; k < nl; k++) {
          int v = nb[k].id, r2 = (int)PD[v].rt;
          if (r2 < 0 || r2 == r) continue;
          int qv = TW[v].q;
          if (rCapOnly && PR[r2].twV == 0 && qv >= qu) continue;
          int dCap1 = std::max(0, rLoad - qu + qv - Q) - rCapV;
          int dCap2 = std::max(0, PR[r2].load - qv + qu - Q) - PR[r2].capV;
          if (rCapOnly && (dCap1 >= 0 || dCap1 + dCap2 > 25)) continue;
          int d1, d2, d3, d4;
          int pv = (int)PD[v].pv;
          const int dnOld = (int)PD[pu].dn + (int)PD[u].dn + (int)PD[pv].dn + (int)PD[v].dn;
          const int lbTw2 = PD[pv].TWf + PD[PD[v].nx].TWb - PR[r2].twV;
          const bool mayTabu = uTabu || pTabu[v] > step || pRouteTabu[r2] > step;
          if (hopeless(dCap1 + dCap2, lbTw1 + lbTw2, -dnOld, mayTabu)) continue;
          int dTw1 = pEvalReplace1TW(u, v, d1, d2);
          if (hopeless(dCap1 + dCap2, dTw1 + lbTw2, d1 + d2 - dnOld, mayTabu)) continue;
          int dTw2 = pEvalReplace1TW(v, u, d3, d4);
          int dDist =
              d1 + d2 + d3 + d4 - (int)PD[pu].dn - (int)PD[u].dn - (int)PD[pv].dn - (int)PD[v].dn;
          bool rTabu = (dCap2 > 0 || dTw2 > 0) && (pRouteTabu[r2] > step);
          offer(MV_SWAP11, u, v, dCap1 + dCap2, dTw1 + dTw2, dDist,
                uTabu || (pTabu[v] > step) || rTabu);
        }

        // Extra capacity-reducing 1-1 swaps via directed TW-compatible neighbors
        if (rCapV > 0) {
          const int pc2 = std::min(12, predCnt[u]);
          for (int k = 0; k < pc2; k++) {
            int v = pn[k].id, r2 = (int)PD[v].rt;
            if (r2 < 0 || r2 == r || TW[v].q >= qu) continue;
            int qv = TW[v].q;
            int dCap1 = std::max(0, rLoad - qu + qv - Q) - rCapV;
            int dCap2 = std::max(0, PR[r2].load - qv + qu - Q) - PR[r2].capV;
            if (rCapOnly && (dCap1 >= 0 || dCap1 + dCap2 > 25)) continue;
            int d1, d2, d3, d4;
            int pv = (int)PD[v].pv;
            const int dnOld = (int)PD[pu].dn + (int)PD[u].dn + (int)PD[pv].dn + (int)PD[v].dn;
            const int lbTw2 = PD[pv].TWf + PD[PD[v].nx].TWb - PR[r2].twV;
            const bool mayTabu = uTabu || pTabu[v] > step || pRouteTabu[r2] > step;
            if (hopeless(dCap1 + dCap2, lbTw1 + lbTw2, -dnOld, mayTabu)) continue;
            int dTw1 = pEvalReplace1TW(u, v, d1, d2);
            if (hopeless(dCap1 + dCap2, dTw1 + lbTw2, d1 + d2 - dnOld, mayTabu)) continue;
            int dTw2 = pEvalReplace1TW(v, u, d3, d4);
            int dDist = d1 + d2 + d3 + d4 - (int)PD[pu].dn - (int)PD[u].dn - (int)PD[pv].dn -
                        (int)PD[v].dn;
            bool rTabu = (dCap2 > 0 || dTw2 > 0) && (pRouteTabu[r2] > step);
            offer(MV_SWAP11, u, v, dCap1 + dCap2, dTw1 + dTw2, dDist,
                  uTabu || (pTabu[v] > step) || rTabu);
          }
        }

        // 3. Inter-route 2-1 Swap when capacity-overloaded
        if (rCapV > 0 && isCust(nu)) {
          const int u2 = nu;
          const StaticNode TU2 = TW[u2];
          const int qu12 = qu + TU2.q;
          const int nu2 = (int)PD[u2].nx;
          const int nl2 = std::min(10, K);
          for (int k = 1; k < nl2; k++) {
            int v = nb[k].id, r2 = (int)PD[v].rt;
            if (r2 < 0 || r2 == r) continue;
            const StaticNode TV = TW[v];
            int shift = qu12 - TV.q;
            if (shift <= 0) continue;
            int dCap1 = std::max(0, rLoad - shift - Q) - rCapV;
            int dCap2 = std::max(0, PR[r2].load + shift - Q) - PR[r2].capV;
            if (rCapOnly && (dCap1 >= 0 || dCap1 + dCap2 > 25)) continue;
            // O(1) TW of r1: pu -> v -> nu2
            int d1 = isCust(pu) ? dist(pu, v) : depotDist[v];
            int d2 = isCust(nu2) ? dist(v, nu2) : depotDist[v];
            int arr = PD[pu].DepF + d1;
            int tw1a = arr > TV.l ? arr - TV.l : 0;
            int ev = arr < TV.e ? TV.e : (arr > TV.l ? TV.l : arr);
            int arr2 = ev + TV.s + d2;
            int tw1b = arr2 > PD[nu2].Lb ? arr2 - PD[nu2].Lb : 0;
            int dTw1 = (PD[pu].TWf + PD[nu2].TWb + tw1a + tw1b) - PR[r].twV;
            // O(1) TW of r2: pv -> u -> u2 -> nv
            int pv = (int)PD[v].pv, nv = (int)PD[v].nx;
            int d3 = isCust(pv) ? dist(pv, u) : depotDist[u];
            int d4 = (int)PD[u].dn;
            int d5 = isCust(nv) ? dist(u2, nv) : depotDist[u2];
            int a1 = PD[pv].DepF + d3;
            int t2a = a1 > TU.l ? a1 - TU.l : 0;
            int eu = a1 < TU.e ? TU.e : (a1 > TU.l ? TU.l : a1);
            int a2 = eu + TU.s + d4;
            int t2b = a2 > TU2.l ? a2 - TU2.l : 0;
            int eu2 = a2 < TU2.e ? TU2.e : (a2 > TU2.l ? TU2.l : a2);
            int a3 = eu2 + TU2.s + d5;
            int t2c = a3 > PD[nv].Lb ? a3 - PD[nv].Lb : 0;
            int dTw2 = (PD[pv].TWf + PD[nv].TWb + t2a + t2b + t2c) - PR[r2].twV;
            int dDist = (d1 + d2 + d3 + d4 + d5) -
                        ((int)PD[pu].dn + (int)PD[u].dn + (int)PD[u2].dn + (int)PD[pv].dn +
                         (int)PD[v].dn);
            offer(MV_SWAP21, u, v, dCap1 + dCap2, dTw1 + dTw2, dDist,
                  uTabu || (pTabu[u2] > step) || (pTabu[v] > step));
          }
        }

        // 4. Inter-route 2-opt* (both a=u -> d and a -> d=u)
        const int sc2 = std::min(12, succCnt[u]);
        for (int k = 0; k < sc2; k++) {
          int d = sn[k].id, r2 = (int)PD[d].rt;
          if (r2 < 0 || r2 == r) continue;
          int a = u, b = (int)PD[a].nx, c = (int)PD[d].pv;
          bool e1 = (b == tr);
          bool dropR2 = (e1 && c == S(r2));
          int p1 = PD[a].prefQ, s1 = rLoad - p1;
          int p2 = PD[c].prefQ, s2 = PR[r2].load - p2;
          int dCap1 = std::max(0, p1 + s2 - Q) - rCapV;
          int dCap2 = std::max(0, p2 + s1 - Q) - PR[r2].capV;
          if (rCapOnly && (dCap1 >= 0 || dCap1 + dCap2 > 25)) continue;
          int ad = sn[k].d;
          int tw1 = PD[a].TWf + PD[d].TWb + std::max(0, PD[a].DepF + ad - PD[d].Lb);
          if (hopeless(dCap1 + dCap2,
                       tw1 + (dropR2 ? 0 : PD[c].TWf + PD[b].TWb) - (PR[r].twV + PR[r2].twV),
                       ad - (int)PD[a].dn - (int)PD[c].dn, uTabu || pTabu[d] > step))
            continue;
          int cb = dropR2 ? 0 : pDist(c, b);
          int tw2 = dropR2 ? 0
                           : (PD[c].TWf + PD[b].TWb + std::max(0, PD[c].DepF + cb - PD[b].Lb));
          int dTw = (tw1 + tw2) - (PR[r].twV + PR[r2].twV);
          int dDist = ad + cb - (int)PD[a].dn - (int)PD[c].dn;
          offer(MV_2OPTS, a, d, dCap1 + dCap2, dTw, dDist, uTabu || (pTabu[d] > step));
        }
        const int pc3 = std::min(12, predCnt[u]);
        for (int k = 0; k < pc3; k++) {
          int a = pn[k].id, r1 = (int)PD[a].rt;
          if (r1 < 0 || r1 == r) continue;
          int d = u, b = (int)PD[a].nx, c = (int)PD[d].pv;
          bool e1 = (b == T(r1));
          bool dropR2 = (e1 && c == S(r));
          int p1 = PD[a].prefQ, s1 = PR[r1].load - p1;
          int p2 = PD[c].prefQ, s2 = rLoad - p2;
          int dCap1 = std::max(0, p1 + s2 - Q) - PR[r1].capV;
          int dCap2 = std::max(0, p2 + s1 - Q) - rCapV;
          if (rCapOnly && (dCap2 >= 0 || dCap1 + dCap2 > 25)) continue;
          int ad = pn[k].d;
          int tw1 = PD[a].TWf + PD[d].TWb + std::max(0, PD[a].DepF + ad - PD[d].Lb);
          if (hopeless(dCap1 + dCap2,
                       tw1 + (dropR2 ? 0 : PD[c].TWf + PD[b].TWb) - (PR[r].twV + PR[r1].twV),
                       ad - (int)PD[a].dn - (int)PD[c].dn, uTabu || pTabu[a] > step))
            continue;
          int cb = dropR2 ? 0 : pDist(c, b);
          int tw2 = dropR2 ? 0
                           : (PD[c].TWf + PD[b].TWb + std::max(0, PD[c].DepF + cb - PD[b].Lb));
          int dTw = (tw1 + tw2) - (PR[r1].twV + PR[r].twV);
          int dDist = ad + cb - (int)PD[a].dn - (int)PD[c].dn;
          offer(MV_2OPTS, a, d, dCap1 + dCap2, dTw, dDist, uTabu || (pTabu[a] > step));
        }
      }

      // 5. Intra-route 2-opt & Intra-route relocate when route r has TW violation
      if (PR[r].twV > 0 && PR[r].cnt >= 2) {
        pSeq.clear();
        for (int v = S(r);; v = (int)PD[v].nx) {
          pSeq.push_back(v);
          if (v == tr) break;
        }
        int m = (int)pSeq.size() - 2;
        int win = std::min(14, m);

        for (int i = 1; i <= m; i++) {
          int a = pSeq[i - 1], b = pSeq[i];
          int jMax = std::min(m, i + win);
          for (int j = i + 1; j <= jMax; j++) {
            int c = pSeq[j], d = pSeq[j + 1];
            int ac = pDist(a, c), bd = pDist(b, d);
            int dDist = ac + bd - (int)PD[a].dn - (int)PD[c].dn;
            int tw = PD[a].TWf;
            int arr = PD[a].DepF + ac;
            int t;
            const StaticNode& TC = TW[c];
            if (arr > TC.l) tw += arr - TC.l, t = TC.l;
            else t = arr < TC.e ? TC.e : arr;
            int dep = t + TC.s;
            for (int k = j; k > i; k--) {
              int u2 = pSeq[k - 1];
              const StaticNode& TU2 = TW[u2];
              arr = dep + (int)PD[u2].dn;
              if (arr > TU2.l) tw += arr - TU2.l, t = TU2.l;
              else t = arr < TU2.e ? TU2.e : arr;
              dep = t + TU2.s;
            }
            arr = dep + bd;
            if (arr > PD[d].Lb) tw += arr - PD[d].Lb;
            int dTw = (tw + PD[d].TWb) - PR[r].twV;
            if (dTw < 0 || (dTw == 0 && dDist < 0)) {
              offer(MV_INTRA_2OPT, b, c, 0, dTw, dDist,
                    (pTabu[b] > step) || (pTabu[c] > step));
            }
          }
        }

        for (int i = 1; i <= m; i++) {
          int u = pSeq[i];
          const StaticNode& TU = TW[u];
          int jMin = std::max(0, i - win);
          int jMax = std::min(m, i + win);
          for (int j = jMin; j <= jMax; j++) {
            if (j == i || j == i - 1) continue;
            int w = pSeq[j];
            int p = pSeq[i - 1], x = pSeq[i + 1], y = pSeq[j + 1];
            int wu = pDist(w, u), uy = pDist(u, y), px = pDist(p, x);
            int dDist = px + wu + uy - (int)PD[p].dn - (int)PD[u].dn - (int)PD[w].dn;
            int tw, dep, arr, t;
            if (j < i) {
              tw = PD[w].TWf;
              arr = PD[w].DepF + wu;
              if (arr > TU.l) tw += arr - TU.l, t = TU.l;
              else t = arr < TU.e ? TU.e : arr;
              dep = t + TU.s;
              int prev = u;
              for (int k = j + 1; k < i; k++) {
                int z = pSeq[k];
                const StaticNode& TZ = TW[z];
                int dz = (k == j + 1) ? uy : (int)PD[prev].dn;
                arr = dep + dz;
                if (arr > TZ.l) tw += arr - TZ.l, t = TZ.l;
                else t = arr < TZ.e ? TZ.e : arr;
                dep = t + TZ.s;
                prev = z;
              }
              arr = dep + px;
              if (arr > PD[x].Lb) tw += arr - PD[x].Lb;
              tw += PD[x].TWb;
            } else {
              tw = PD[p].TWf;
              dep = PD[p].DepF;
              int prev = p;
              for (int k = i + 1; k <= j; k++) {
                int z = pSeq[k];
                const StaticNode& TZ = TW[z];
                int dz = (k == i + 1) ? px : (int)PD[prev].dn;
                arr = dep + dz;
                if (arr > TZ.l) tw += arr - TZ.l, t = TZ.l;
                else t = arr < TZ.e ? TZ.e : arr;
                dep = t + TZ.s;
                prev = z;
              }
              arr = dep + wu;
              if (arr > TU.l) tw += arr - TU.l, t = TU.l;
              else t = arr < TU.e ? TU.e : arr;
              dep = t + TU.s;
              arr = dep + uy;
              if (arr > PD[y].Lb) tw += arr - PD[y].Lb;
              tw += PD[y].TWb;
            }
            int dTw = tw - PR[r].twV;
            if (dTw < 0 || (dTw == 0 && dDist < 0)) {
              offer(MV_INTRA_REL, u, w, 0, dTw, dDist, pTabu[u] > step);
            }
          }
        }
      }

      if (bType == MV_NONE) {
        bType = fbType;
        bA = fbA;
        bB = fbB;
      }
      if (bType == MV_NONE) break;

      int tenure = 5 + rng.below(7);
      int rTenure = 3 + rng.below(4);
      if (bType == MV_RELOC) {
        int u = bA, w = bB;
        int r1 = (int)PD[u].rt, r2 = (int)PD[w].rt;
        int oldV1 = PR[r1].capV + PR[r1].twV;
        int pu = (int)PD[u].pv, nu = (int)PD[u].nx;
        PD[pu].nx = (uint16_t)nu;
        PD[nu].pv = (uint16_t)pu;
        int nw = (int)PD[w].nx;
        PD[w].nx = (uint16_t)u;
        PD[u].pv = (uint16_t)w;
        PD[u].nx = (uint16_t)nw;
        PD[nw].pv = (uint16_t)u;
        PD[u].rt = (int16_t)r2;
        pRecomputeRoute(r1);
        pRecomputeRoute(r2);
        pTabu[u] = step + tenure;
        if (PR[r1].capV + PR[r1].twV < oldV1) pRouteTabu[r1] = step + rTenure;
      } else if (bType == MV_SWAP11) {
        int u = bA, v = bB;
        int r1 = (int)PD[u].rt, r2 = (int)PD[v].rt;
        int oldV1 = PR[r1].capV + PR[r1].twV;
        int oldV2 = PR[r2].capV + PR[r2].twV;
        int pu = (int)PD[u].pv, nu = (int)PD[u].nx;
        int pv = (int)PD[v].pv, nv = (int)PD[v].nx;
        PD[pu].nx = (uint16_t)v;
        PD[v].pv = (uint16_t)pu;
        PD[v].nx = (uint16_t)nu;
        PD[nu].pv = (uint16_t)v;
        PD[pv].nx = (uint16_t)u;
        PD[u].pv = (uint16_t)pv;
        PD[u].nx = (uint16_t)nv;
        PD[nv].pv = (uint16_t)u;
        pRecomputeRoute(r1);
        pRecomputeRoute(r2);
        pTabu[u] = step + tenure;
        pTabu[v] = step + tenure;
        if (PR[r1].capV + PR[r1].twV < oldV1) pRouteTabu[r1] = step + rTenure;
        if (PR[r2].capV + PR[r2].twV < oldV2) pRouteTabu[r2] = step + rTenure;
      } else if (bType == MV_SWAP21) {
        int u = bA, u2 = (int)PD[u].nx, v = bB;
        int r1 = (int)PD[u].rt, r2 = (int)PD[v].rt;
        int oldV1 = PR[r1].capV + PR[r1].twV;
        int pu = (int)PD[u].pv, nu2 = (int)PD[u2].nx;
        int pv = (int)PD[v].pv, nv = (int)PD[v].nx;
        PD[pu].nx = (uint16_t)v;
        PD[v].pv = (uint16_t)pu;
        PD[v].nx = (uint16_t)nu2;
        PD[nu2].pv = (uint16_t)v;
        PD[pv].nx = (uint16_t)u;
        PD[u].pv = (uint16_t)pv;
        PD[u2].nx = (uint16_t)nv;
        PD[nv].pv = (uint16_t)u2;
        pRecomputeRoute(r1);
        pRecomputeRoute(r2);
        pTabu[u] = step + tenure;
        pTabu[u2] = step + tenure;
        pTabu[v] = step + tenure;
        if (PR[r1].capV + PR[r1].twV < oldV1) pRouteTabu[r1] = step + rTenure;
      } else if (bType == MV_2OPTS) {
        int a = bA, d = bB;
        int r1 = (int)PD[a].rt, r2 = (int)PD[d].rt;
        int oldV1 = PR[r1].capV + PR[r1].twV;
        int oldV2 = PR[r2].capV + PR[r2].twV;
        int b = (int)PD[a].nx, c = (int)PD[d].pv;
        int t1 = T(r1), t2 = T(r2);
        int l1 = (int)PD[t1].pv, l2 = (int)PD[t2].pv;
        PD[a].nx = (uint16_t)d;
        PD[d].pv = (uint16_t)a;
        PD[l2].nx = (uint16_t)t1;
        PD[t1].pv = (uint16_t)l2;
        if (b != t1) {
          PD[c].nx = (uint16_t)b;
          PD[b].pv = (uint16_t)c;
          PD[l1].nx = (uint16_t)t2;
          PD[t2].pv = (uint16_t)l1;
        } else {
          PD[c].nx = (uint16_t)t2;
          PD[t2].pv = (uint16_t)c;
        }
        pRecomputeRoute(r1);
        pRecomputeRoute(r2);
        pTabu[a] = step + tenure;
        pTabu[d] = step + tenure;
        if (PR[r1].capV + PR[r1].twV < oldV1) pRouteTabu[r1] = step + rTenure;
        if (PR[r2].capV + PR[r2].twV < oldV2) pRouteTabu[r2] = step + rTenure;
      } else if (bType == MV_INTRA_REL) {
        int u = bA, w = bB, r1 = (int)PD[u].rt;
        int pu = (int)PD[u].pv, nu = (int)PD[u].nx;
        PD[pu].nx = (uint16_t)nu;
        PD[nu].pv = (uint16_t)pu;
        int nw = (int)PD[w].nx;
        PD[w].nx = (uint16_t)u;
        PD[u].pv = (uint16_t)w;
        PD[u].nx = (uint16_t)nw;
        PD[nw].pv = (uint16_t)u;
        pRecomputeRoute(r1);
        pTabu[u] = step + tenure;
      } else if (bType == MV_INTRA_2OPT) {
        int b = bA, c = bB, r1 = (int)PD[b].rt;
        int a = (int)PD[b].pv, d = (int)PD[c].nx;
        pSeq.clear();
        for (int v = b;; v = (int)PD[v].nx) {
          pSeq.push_back(v);
          if (v == c) break;
        }
        int len = (int)pSeq.size();
        PD[a].nx = (uint16_t)c;
        PD[c].pv = (uint16_t)a;
        for (int k = len - 1; k >= 1; k--) {
          PD[pSeq[k]].nx = (uint16_t)pSeq[k - 1];
          PD[pSeq[k - 1]].pv = (uint16_t)pSeq[k];
        }
        PD[b].nx = (uint16_t)d;
        PD[d].pv = (uint16_t)b;
        pRecomputeRoute(r1);
        pTabu[b] = step + tenure;
        pTabu[c] = step + tenure;
      }

      double curNorm = pTotCapV * baseCap + pTotTwV * baseTw;
      if (curNorm < bestNorm) bestNorm = curNorm;
    }

    return (pTotCapV == 0 && pTotTwV == 0);
  }

  // Try squeezing ALL customers in `targets` (subset of `absent`) via adaptive-penalty tabu.
  bool runPenaltySqueeze(const vector<int>& targets, int maxSteps, double maxSec) {
    if (targets.empty() || activeR.empty()) return false;
    pLoadFromSolver();
    const double baseCap = 1.0 / std::max(1.0, avgQ);
    const double baseTw = 1.0 / std::max(1.0, (double)H * 0.04);
    const double aCap = baseCap;
    const double aTw = (capTight ? 2.2 : 1.2) * baseTw;
    const double aDist = 0.0005 / std::max(1.0, (double)H * 0.02);

    for (int c : targets) {
      if (!pInsertMinPen(c, aCap, aTw, aDist)) return false;
    }
    if (!pRunTabu(maxSteps, maxSec)) return false;

    vector<int> remAbs;
    remAbs.reserve(absent.size());
    for (int a : absent) {
      bool absorbed = false;
      for (int c : targets) {
        if (a == c) {
          absorbed = true;
          break;
        }
      }
      if (!absorbed) remAbs.push_back(a);
    }
    return pVerifyAndImport(remAbs);
  }

  // Sequential 1-by-1 Squeeze Cascade (crushes ultra-tight cap-packing walls like n10001!)
  int runSequentialSqueezeCascade(double maxSec) {
    if (absent.empty()) return 0;
    double tStart = elapsed();
    int absorbed = 0;

    vector<int> todo = absent;
    if (capTight) {
      std::sort(todo.begin(), todo.end(),
                [&](int a, int b) { return TW[a].q > TW[b].q; });
    } else {
      std::sort(todo.begin(), todo.end(),
                [&](int a, int b) { return (TW[a].l - TW[a].e) < (TW[b].l - TW[b].e); });
    }

    int consecFail = 0;
    for (int c : todo) {
      if (g_stop || elapsed() - tStart > maxSec) break;
      if (D[c].rt >= 0) continue;

      if (findInsertionNoBlink(c, false)) {
        begin();
        insertAfterKnown(c, bestAfter, bestAc, bestCb);
        commit();
        absent.erase(std::remove(absent.begin(), absent.end(), c), absent.end());
        absorbed++;
        consecFail = 0;
        continue;
      }

      begin();
      bool okFeas = trySqueeze2(c) || (capTight && tryCapFreeSwap(c));
      if (okFeas) {
        commit();
        absent.erase(std::remove(absent.begin(), absent.end(), c), absent.end());
        absorbed++;
        consecFail = 0;
        continue;
      }
      rollback();

      int remItems = (int)absent.size();
      int steps = remItems <= 3 ? 900 : (remItems <= 8 ? 500 : 280);
      double itemSec = std::min(remItems <= 3 ? 0.25 : 0.10,
                                std::max(0.02, maxSec - (elapsed() - tStart)));
      vector<int> one = {c};
      if (runPenaltySqueeze(one, steps, itemSec)) {
        absorbed++;
        consecFail = 0;
      } else {
        consecFail++;
        if (consecFail >= 3) break;
      }
    }
    return absorbed;
  }

  // ---- SREX (Selective Route Exchange Crossover) + Targeted Repair ----

  bool targetedRepair(int maxIter, double maxSec, long long& itTotal) {
    if (absent.empty()) return true;
    double tStart = elapsed();
    vector<uint32_t> absCnt(n + 1, 1);
    double db = P.blink, dc = P.cbar, dl = P.lmax, da = P.aseed;
    setPhase(0.005, 9.0, 14.0);
    P.aseed = 0.90;
    fleetMode = true;
    updateCapFlags();
    absW = &absCnt;

    vector<int> oldAbs;
    int bestAbs = (int)absent.size();

    for (int it = 0; it < maxIter && !absent.empty() && !g_stop; it++) {
      if ((it & 31) == 0 && elapsed() - tStart >= maxSec) break;
      itTotal++;
      oldAbs = absent;
      begin();
      ruin(P.cbar, P.lmax, false);
      recreate();

      if (!absent.empty()) {
        if (absent.size() <= 8 && (it & 1) == 0) {
          still.clear();
          for (int c : absent)
            if (!tryFeasibleEjectionChain(c, 2, &absCnt)) still.push_back(c);
          absent.swap(still);
        }
        if (capTight && !absent.empty() && absent.size() <= 12 && (it & 3) == 0) {
          still.clear();
          for (int c : absent)
            if (!tryCapFreeSwap(c)) still.push_back(c);
          absent.swap(still);
        }
        if (!absent.empty()) {
          still.clear();
          outBuf.clear();
          for (int c : absent)
            if (!tryEjectDeep(c, absCnt, outBuf, absent.size() <= 8)) still.push_back(c);
          still.insert(still.end(), outBuf.begin(), outBuf.end());
          absent.swap(still);
        }
      }

      long long sn = 0, so = 0;
      for (int c : absent) sn += absCnt[c];
      for (int c : oldAbs) so += absCnt[c];

      int newSz = (int)absent.size(), oldSz = (int)oldAbs.size();
      int capAbs = std::max(bestAbs + 6, std::min(oldSz + 3, (int)(oldSz * 1.3 + 3)));
      bool accept = (newSz < oldSz) || (newSz == oldSz && sn <= so) ||
                    (newSz <= capAbs && sn < so);
      for (int c : absent) absCnt[c]++;
      if (accept) {
        commit();
        if (newSz < bestAbs) bestAbs = newSz;
      } else {
        rollback();
        absent = oldAbs;
      }
    }

    setPhase(db, dc, dl);
    P.aseed = da;
    fleetMode = false;
    capTight = capUltraTight = false;
    packW = 1;
    absW = nullptr;
    return absent.empty();
  }

  // Multi-trial SREX: runs 3 fast SREX subset trials (Bipartite Overlap-Closure
  // + Polar Sector + Nagata-Braysy 1-1 swap refinement + 3 duplicate-strip modes),
  // picks the best candidate, repairs any remaining absent customers, and outputs
  // the splice seam customers for focused education.
  bool srexCrossover(const Elite& pA, const Elite& pB, int routeCap,
                     vector<int>& seamOut, long long& itTotal) {
    const Elite* Ap = &pA;
    const Elite* Bp = &pB;
    if (Ap->used > Bp->used) std::swap(Ap, Bp);
    const Elite& A = *Ap;
    const Elite& B = *Bp;
    int KA = A.used, KB = B.used;
    if (KA < 2 || KB < 2) return false;

    // 1. Per-route arc disagreement between A and B
    vector<int> diffA(KA, 0), diffB(KB, 0);
    int totalDiff = 0;
    for (int c = 1; c <= n; c++) {
      if (A.nx[c] != B.nx[c] || A.pv[c] != B.pv[c]) {
        totalDiff++;
        if (A.rtOf[c] >= 0) diffA[A.rtOf[c]]++;
        if (B.rtOf[c] >= 0) diffB[B.rtOf[c]]++;
      }
    }
    if (totalDiff == 0) return false;

    maxRoutes = routeCap;
    double cpc = (double)A.cost / std::max(1, n);

    bool haveBest = false;
    int bestAbsCnt = INT32_MAX;
    long long bestCost = (1LL << 60);
    vector<vector<int>> bestRts;
    vector<int> bestSeam;

    vector<char> inA(KA), inB(KB);
    vector<int> ovA(KA), ovB(KB), listA, listB;
    vector<char> inBase(n + 1), inDonor(n + 1), seamMark(n + 1);

    for (int trial = 0; trial < 3; trial++) {
      std::fill(inA.begin(), inA.end(), 0);
      std::fill(inB.begin(), inB.end(), 0);
      std::fill(ovA.begin(), ovA.end(), 0);
      std::fill(ovB.begin(), ovB.end(), 0);
      listA.clear();
      listB.clear();

      int totA = 0, totB = 0, common = 0, diffCluster = 0;
      long long costSA = 0, costSB = 0;

      auto addA = [&](int rA) {
        inA[rA] = 1;
        listA.push_back(rA);
        costSA += A.rCost[rA];
        diffCluster += diffA[rA];
        totA += (int)A.routes[rA].size();
        for (int c : A.routes[rA]) {
          int rB = B.rtOf[c];
          ovB[rB]++;
          if (inB[rB]) common++;
        }
      };
      auto remA = [&](int rA) {
        inA[rA] = 0;
        costSA -= A.rCost[rA];
        diffCluster -= diffA[rA];
        totA -= (int)A.routes[rA].size();
        for (int c : A.routes[rA]) {
          int rB = B.rtOf[c];
          if (inB[rB]) common--;
          ovB[rB]--;
        }
      };
      auto addB = [&](int rB) {
        inB[rB] = 1;
        listB.push_back(rB);
        costSB += B.rCost[rB];
        totB += (int)B.routes[rB].size();
        for (int c : B.routes[rB]) {
          int rA = A.rtOf[c];
          ovA[rA]++;
          if (inA[rA]) common++;
        }
      };
      auto remB = [&](int rB) {
        inB[rB] = 0;
        costSB -= B.rCost[rB];
        totB -= (int)B.routes[rB].size();
        for (int c : B.routes[rB]) {
          int rA = A.rtOf[c];
          if (inA[rA]) common--;
          ovA[rA]--;
        }
      };

      bool useBipartite = (trial < 2);
      if (useBipartite) {
        // Trial 0: localized cluster; Trial 1: medium/macro cluster
        int mMax;
        if (trial == 0) {
          int hi = std::max(2, std::min(KA - 1, std::max(8, std::min(KA / 3, 28))));
          mMax = 2 + rng.below(std::max(1, hi - 1));
        } else {
          int lo = std::max(2, KA / 5);
          int hi = std::max(lo, std::min(KA - 1, KA / 2));
          mMax = lo + rng.below(std::max(1, hi - lo + 1));
        }
        mMax = std::clamp(mMax, 1, KA - 1);

        // Pick a differing seed route in A weighted by diffA[r]
        int rA0 = -1;
        long long wSum = 0;
        for (int r = 0; r < KA; r++) {
          if (diffA[r] > 0) {
            wSum += diffA[r];
            if (rng.real() * (double)wSum < (double)diffA[r]) rA0 = r;
          }
        }
        if (rA0 < 0) continue;

        addA(rA0);
        // Best overlapping route in B
        int rB0 = -1;
        double bestSc = -1e18;
        for (int r = 0; r < KB; r++) {
          if (ovB[r] == 0) continue;
          double sc = 2.0 * ovB[r] - (double)B.routes[r].size() + 0.5 * rng.real();
          if (sc > bestSc) bestSc = sc, rB0 = r;
        }
        if (rB0 < 0) rB0 = rng.below(KB);
        addB(rB0);

        int bestStep = 1;
        double bestCutScore = 1e18;
        int exactStep = -1;

        for (int step = 2; step <= mMax; step++) {
          // Pick next route in A minimizing delta symDiff = szA - 2*ovA
          int pickA = -1;
          double bestSA = -1e18;
          for (int r = 0; r < KA; r++) {
            if (inA[r] || ovA[r] == 0) continue;
            double sc = 2.0 * ovA[r] - (double)A.routes[r].size() + 0.4 * rng.real();
            if (sc > bestSA) bestSA = sc, pickA = r;
          }
          if (pickA < 0) {
            // Closed component reached: fallback to spatially closest differing route
            double bestD2 = 1e30;
            for (int r = 0; r < KA; r++) {
              if (inA[r]) continue;
              double dx = A.rx[r] - A.rx[rA0], dy = A.ry[r] - A.ry[rA0];
              double d2 = dx * dx + dy * dy + (diffA[r] > 0 ? 0.0 : 1e12);
              if (d2 < bestD2) bestD2 = d2, pickA = r;
            }
          }
          if (pickA < 0) break;
          addA(pickA);

          // Pick next route in B minimizing delta symDiff = szB - 2*ovB
          int pickB = -1;
          double bestSB = -1e18;
          for (int r = 0; r < KB; r++) {
            if (inB[r] || ovB[r] == 0) continue;
            double sc = 2.0 * ovB[r] - (double)B.routes[r].size() + 0.4 * rng.real();
            if (sc > bestSB) bestSB = sc, pickB = r;
          }
          if (pickB < 0) {
            double bestD2 = 1e30;
            for (int r = 0; r < KB; r++) {
              if (inB[r]) continue;
              double dx = B.rx[r] - A.rx[rA0], dy = B.ry[r] - A.ry[rA0];
              double d2 = dx * dx + dy * dy;
              if (d2 < bestD2) bestD2 = d2, pickB = r;
            }
          }
          if (pickB < 0) {
            remA(listA.back());
            listA.pop_back();
            break;
          }
          addB(pickB);

          int symDiff = (totA - common) + (totB - common);
          if (diffCluster > 0) {
            if (symDiff == 0 && (costSB != costSA)) {
              exactStep = step;
              break;
            }
            double cutSc = ((double)symDiff + 1.0) / std::sqrt((double)std::max(1, totA));
            cutSc *= (0.85 + 0.30 * rng.real());
            if (cutSc < bestCutScore) bestCutScore = cutSc, bestStep = step;
          }
        }

        int targetStep = exactStep > 0 ? exactStep : bestStep;
        while ((int)listA.size() > targetStep) {
          remA(listA.back());
          listA.pop_back();
        }
        while ((int)listB.size() > targetStep) {
          remB(listB.back());
          listB.pop_back();
        }
      } else {
        // Trial 2: Classic Polar-Angle Sector SREX (Nagata & Braysy 2010)
        int lo = std::max(1, KA / 6);
        int hi = std::max(lo, std::min(KA - 1, KA / 2));
        int m = lo + rng.below(std::max(1, hi - lo + 1));
        m = std::clamp(m, 1, KA - 1);
        float theta0 = (float)((rng.real() * 2.0 - 1.0) * 3.14159265);
        constexpr float TWO_PI = 6.2831853f;
        auto wrapAngle = [&](float a) {
          float d = a - theta0;
          while (d < 0.0f) d += TWO_PI;
          while (d >= TWO_PI) d -= TWO_PI;
          return d;
        };
        vector<int> ordA(KA), ordB(KB);
        for (int r = 0; r < KA; r++) ordA[r] = r;
        for (int r = 0; r < KB; r++) ordB[r] = r;
        std::sort(ordA.begin(), ordA.end(), [&](int i, int j) {
          return wrapAngle(A.angle[i]) < wrapAngle(A.angle[j]);
        });
        std::sort(ordB.begin(), ordB.end(), [&](int i, int j) {
          return wrapAngle(B.angle[i]) < wrapAngle(B.angle[j]);
        });
        for (int i = 0; i < m; i++) addA(ordA[i]);
        for (int i = 0; i < m; i++) addB(ordB[i]);
      }

      // 2. Nagata-Braysy 1-1 Route Swap Refinement to minimize symmetric difference
      for (int sw = 0; sw < 24; sw++) {
        int symDiff = (totA - common) + (totB - common);
        if (symDiff == 0) break;
        bool improved = false;

        // Best 1-1 swap in S_A
        int outA = -1, inAnew = -1;
        int bestOutA = INT32_MAX, bestInA = INT32_MAX;
        for (int r = 0; r < KA; r++) {
          int sz = (int)A.routes[r].size();
          if (inA[r]) {
            int d = 2 * ovA[r] - sz;
            if (d < bestOutA) bestOutA = d, outA = r;
          } else {
            int d = sz - 2 * ovA[r];
            if (d < bestInA) bestInA = d, inAnew = r;
          }
        }
        if (outA >= 0 && inAnew >= 0 && bestOutA + bestInA < 0 &&
            diffCluster - diffA[outA] + diffA[inAnew] > 0) {
          remA(outA);
          addA(inAnew);
          improved = true;
        }

        // Best 1-1 swap in S_B
        int outB = -1, inBnew = -1;
        int bestOutB = INT32_MAX, bestInB = INT32_MAX;
        for (int r = 0; r < KB; r++) {
          int sz = (int)B.routes[r].size();
          if (inB[r]) {
            int d = 2 * ovB[r] - sz;
            if (d < bestOutB) bestOutB = d, outB = r;
          } else {
            int d = sz - 2 * ovB[r];
            if (d < bestInB) bestInB = d, inBnew = r;
          }
        }
        if (outB >= 0 && inBnew >= 0 && bestOutB + bestInB < 0) {
          remB(outB);
          addB(inBnew);
          improved = true;
        }
        if (!improved) break;
      }

      if (diffCluster <= 0) continue;

      // 3. Choose Base/Donor direction using customer-normalized cost estimate
      int symDiff = (totA - common) + (totB - common);
      double estAB = (double)(A.cost - costSA + costSB) + cpc * (double)(totA - totB);
      double estBA = (double)(B.cost - costSB + costSA) + cpc * (double)(totB - totA);
      bool baseIsA = true;
      if (KA == KB) {
        baseIsA = (estAB <= estBA);
        if (symDiff > 0 && rng.real() < 0.12) baseIsA = !baseIsA;
      }

      const Elite& Base = baseIsA ? A : B;
      const Elite& Donor = baseIsA ? B : A;
      const vector<char>& inBaseSub = baseIsA ? inA : inB;
      const vector<char>& inDonorSub = baseIsA ? inB : inA;

      std::fill(inBase.begin(), inBase.end(), 0);
      std::fill(inDonor.begin(), inDonor.end(), 0);
      for (int r = 0; r < Base.used; r++) {
        if (inBaseSub[r]) continue;
        for (int c : Base.routes[r]) inBase[c] = 1;
      }
      for (int r = 0; r < Donor.used; r++) {
        if (!inDonorSub[r]) continue;
        for (int c : Donor.routes[r]) inDonor[c] = 1;
      }

      int nDup = 0;
      for (int c = 1; c <= n; c++)
        if (inBase[c] && inDonor[c]) nDup++;

      // Test duplicate-stripping modes: 0=strip Donor, 1=strip Base, 2=cost-aware
      int nModes = (nDup == 0) ? 1 : 3;
      vector<vector<int>> candRts;
      vector<int> candSeam;

      for (int mode = 0; mode < nModes; mode++) {
        candRts.clear();
        candRts.reserve(Base.used);
        std::fill(seamMark.begin(), seamMark.end(), 0);
        candSeam.clear();

        auto markSeam = [&](int c) {
          if (c >= 1 && c <= n && !seamMark[c]) {
            seamMark[c] = 1;
            candSeam.push_back(c);
          }
        };

        auto shouldStripFromBase = [&](int c) -> bool {
          if (!(inBase[c] && inDonor[c])) return false;
          if (mode == 0) return false;
          if (mode == 1) return true;
          int p1 = Base.pv[c], n1 = Base.nx[c];
          int s1 = dist(p1, c) + dist(c, n1) - dist(p1, n1);
          int p2 = Donor.pv[c], n2 = Donor.nx[c];
          int s2 = dist(p2, c) + dist(c, n2) - dist(p2, n2);
          return s1 > s2;
        };

        // Base routes outside S_Base
        for (int r = 0; r < Base.used; r++) {
          if (inBaseSub[r]) continue;
          candRts.emplace_back();
          auto& out = candRts.back();
          out.reserve(Base.routes[r].size());
          bool prevStripped = false;
          for (int c : Base.routes[r]) {
            if (shouldStripFromBase(c)) {
              if (!out.empty()) markSeam(out.back());
              prevStripped = true;
            } else {
              if (prevStripped) markSeam(c);
              out.push_back(c);
              prevStripped = false;
            }
          }
        }

        // Donor routes inside S_Donor
        for (int r = 0; r < Donor.used; r++) {
          if (!inDonorSub[r]) continue;
          candRts.emplace_back();
          auto& out = candRts.back();
          out.reserve(Donor.routes[r].size());
          bool prevStripped = false;
          for (int c : Donor.routes[r]) {
            bool isDup = (inBase[c] && inDonor[c]);
            bool stripHere = isDup && !shouldStripFromBase(c);
            if (stripHere) {
              if (!out.empty()) markSeam(out.back());
              prevStripped = true;
            } else {
              if (prevStripped) markSeam(c);
              out.push_back(c);
              prevStripped = false;
            }
          }
        }

        for (int c = 1; c <= n; c++)
          if (!inBase[c] && !inDonor[c]) markSeam(c);

        // Try tightest-TW-first greedy recreate; if uninserted remain, try largest-demand-first
        loadRoutes(candRts);
        begin();
        recreateGreedy(0);
        if (!absent.empty()) {
          int a0 = (int)absent.size();
          long long c0 = total;
          vector<vector<int>> r0 = extractRawRoutes();
          loadRoutes(candRts);
          begin();
          recreateGreedy(1);
          if ((int)absent.size() > a0 ||
              ((int)absent.size() == a0 && total > c0)) {
            loadRoutes(r0);
          }
        }

        int curAbs = (int)absent.size();
        bool better = !haveBest || curAbs < bestAbsCnt ||
                      (curAbs == bestAbsCnt && total < bestCost);
        if (better) {
          haveBest = true;
          bestAbsCnt = curAbs;
          bestCost = total;
          bestRts = extractRawRoutes();
          bestSeam = candSeam;
        }
      }

      // Early exit if we already found a zero-absent offspring beating both parents!
      if (haveBest && bestAbsCnt == 0 && bestCost < std::min(A.cost, B.cost)) break;
    }

    if (!haveBest) return false;

    loadRoutes(bestRts);
    if (!absent.empty()) {
      for (int c : absent) bestSeam.push_back(c);
      syncBestFull();
      if (!targetedRepair(250, 0.08, itTotal)) return false;
    }

    // Augment seam with neighbors of repaired customers
    seamOut.clear();
    std::fill(seamMark.begin(), seamMark.end(), 0);
    auto pushSeam = [&](int c) {
      if (isCust(c) && !seamMark[c]) {
        seamMark[c] = 1;
        seamOut.push_back(c);
      }
    };
    for (int c : bestSeam) {
      pushSeam(c);
      if (isCust(c) && D[c].rt >= 0) {
        pushSeam(D[c].pv);
        pushSeam(D[c].nx);
      }
    }

    syncBestFull();
    return true;
  }

  // ---- Calibrated Education / Intensification Burst (uses SoA SA-SISR engine) ----
  long long educateBurst(double duration, double t0, double tf,
                         const vector<int>* seamSeeds, double seamFrac,
                         bool doFinalVnd, double vndMaxSec,
                         Elite& gBest, bool& droppedRoute) {
    droppedRoute = false;
    if (duration <= 0.01 || g_stop) return 0;

    absent.clear();
    fleetMode = false;
    capTight = capUltraTight = false;
    packW = 1;
    absW = nullptr;
    maxRoutes = bUsed;

    double start = elapsed();
    double endT = start + duration;
    double span = std::max(1e-9, endT - start);
    double ratio = tf / std::max(1e-6, t0);
    double T = t0;
    long long it = 0, chk = 0;

    while (!g_stop) {
      if ((it & 127) == 0) {
        double t = elapsed();
        double frac = (t - start) / span;
        if (frac >= 1.0) break;
        T = t0 * std::pow(ratio, frac);
        if (seamSeeds && !seamSeeds->empty() && frac < seamFrac) {
          focusSeeds = seamSeeds;
          focusProb = 0.40;
        } else {
          focusSeeds = nullptr;
          focusProb = 0.0;
        }
      }
      it++;
      begin();
      if (focusSeeds && rng.real() < 0.35)
        ruin(12.0, 10.0, false);
      else if (rng.real() < 0.10)
        ruin(18.0, 7.0, rng.real() < 0.35);
      else
        ruin(P.cbar, P.lmax, rng.real() < 0.30);
      double thr = -T * std::log(rng.real() + 1e-300);
      recreate(false, 0, oTotal + (long long)(thr + std::max(25.0, 1.5 * T)) + 1);
      if (absent.empty() && (used < oUsed || total < oTotal + thr + std::max(25.0, 1.5 * T))) {
        if (T < 35.0 || (it & 1) == 0) leanLocalSearch(order, P.lsk);
      }
      bool ok = absent.empty() && (used < oUsed || total < oTotal + thr);
      if (!ok) {
        rollback();
        absent.clear();
        continue;
      }
      commit();
      if (used < bUsed || (used == bUsed && total < bTotal)) {
        if (used < bUsed) droppedRoute = true;
        saveBest();
        maxRoutes = used;
      }
      if (++chk >= std::max(25000LL, 10LL * n)) {
        chk = 0;
        if (total > bTotal * 1.035 || used > bUsed) restoreBest();
      }
    }

    focusSeeds = nullptr;
    focusProb = 0.0;
    restoreBest();
    absent.clear();
    if (doFinalVnd && !g_stop) {
      fullVND(16, vndMaxSec, nullptr, true);
      if (used < bUsed || (used == bUsed && total < bTotal)) {
        if (used < bUsed) droppedRoute = true;
        saveBest();
        maxRoutes = used;
      }
      restoreBest();
    }
    // O(n) elite extraction once per burst instead of once per improvement
    if (bUsed < gBest.used || (bUsed == gBest.used && bTotal < gBest.cost)) {
      gBest = extractElite();
    }
    return it;
  }

  // ---- Diversifier Burst: Anti-Elite Warm Kick + Fresh Basin Descent ----
  long long diversifyAndEducate(const Elite& startFrom, const Elite& avoidRef,
                                int profile, double duration, double avgEdge,
                                Elite& gBest, bool& droppedRoute) {
    droppedRoute = false;
    loadRoutes(startFrom.routes);
    syncBestFull();
    if (!absent.empty() || duration <= 0.02 || g_stop) return 0;

    double db = P.blink, dc = P.cbar, dl = P.lmax;
    double kickCbar = profile == 0 ? 16.0 : (profile == 1 ? 12.0 : 22.0);
    double kickLmax = profile == 0 ? 8.0 : (profile == 1 ? 18.0 : 6.0);
    double kickBlink = profile == 0 ? 0.020 : (profile == 1 ? 0.015 : 0.022);
    double tKick = std::clamp((profile == 0 ? 2.1 : (profile == 1 ? 1.9 : 2.3)) * avgEdge,
                              55.0, 115.0);

    // Phase A: Warm Anti-Elite Kick (35% of duration) -> move into distinct feasible basin
    double kickDur = duration * 0.35;
    double start = elapsed();
    double endKick = start + kickDur;
    setPhase(kickBlink, kickCbar, kickLmax);
    fleetMode = false;
    capTight = capUltraTight = false;
    packW = 1;
    absW = nullptr;
    maxRoutes = used;
    avoidNx = &avoidRef.nx;
    avoidProb = 0.50;

    long long it = 0;
    while (!g_stop) {
      if ((it & 63) == 0 && elapsed() >= endKick) break;
      it++;
      begin();
      ruin(kickCbar, kickLmax, true);
      double thr = -tKick * std::log(rng.real() + 1e-300);
      recreate(false, 0, oTotal + (long long)thr + 1);
      bool ok = absent.empty() && (used < oUsed || total < oTotal + thr);
      if (!ok) {
        rollback();
        absent.clear();
        continue;
      }
      commit();
      if (used < maxRoutes) {
        maxRoutes = used;
        droppedRoute = true;
      }
      if (used < gBest.used || (used == gBest.used && total < gBest.cost)) {
        gBest = extractElite();
      }
    }

    avoidNx = nullptr;
    avoidProb = 0.0;
    setPhase(db, dc, dl);

    // Re-anchor local best to the NEW basin before cooling descent!
    syncBestFull();
    double remDur = duration - (elapsed() - start);
    if (remDur > 0.03 && !g_stop) {
      double tMid = std::clamp(1.25 * avgEdge, 35.0, 70.0);
      bool dr2 = false;
      it += educateBurst(remDur, tMid, 1.4, nullptr, 0.0, true,
                         std::min(0.22, remDur * 0.25), gBest, dr2);
      if (dr2) droppedRoute = true;
    }
    return it;
  }

  // Short Distance Compression Burst inside Phase 1 when stalled on a route
  long long compressDistance(double duration, double t0, double tf) {
    restoreBest();
    absent.clear();
    fleetMode = false;
    capTight = false;
    capUltraTight = false;
    packW = 1;
    absW = nullptr;
    maxRoutes = used;

    fullVND(14, std::min(0.25, duration * 0.2));
    if (used < bUsed || (used == bUsed && total < bTotal)) {
      saveBest();
      maxRoutes = used;
    }

    double start = elapsed();
    double endT = start + duration;
    double span = std::max(1e-9, endT - start);
    double ratio = tf / std::max(1e-6, t0);
    double T = t0;
    long long it = 0, chk = 0;

    while (!g_stop) {
      if ((it & 127) == 0) {
        double t = elapsed();
        double frac = (t - start) / span;
        if (frac >= 1.0) break;
        T = t0 * std::pow(ratio, frac);
      }
      it++;
      begin();
      ruin(P.cbar, P.lmax, rng.real() < 0.25);
      double thr = -T * std::log(rng.real() + 1e-300);
      recreate(false, 0, oTotal + (long long)thr + 26);
      if (absent.empty() && (used < oUsed || total < oTotal + thr + 25.0)) {
        if ((it & 1) == 0) leanLocalSearch(order, P.lsk);
      }
      bool ok = absent.empty() && (used < oUsed || total < oTotal + thr);
      if (!ok) {
        rollback();
        absent.clear();
        continue;
      }
      commit();
      if (used < bUsed || (used == bUsed && total < bTotal)) {
        saveBest();
        maxRoutes = used;
      }
      if (++chk >= std::max(30000LL, 10LL * n)) {
        chk = 0;
        if (total > bTotal * 1.03 || used > bUsed) restoreBest();
      }
    }
    restoreBest();
    absent.clear();
    fullVND(16, 0.25);
    if (used < bUsed || (used == bUsed && total < bTotal)) {
      saveBest();
      maxRoutes = used;
    }
    restoreBest();
    return it;
  }

  // ---- Capacity packing under time windows ----
  // Near the capacity bound the free capacity is spread as crumbs over hundreds of routes, so no
  // absent customer fits anywhere although the total slack is enough. This walk keeps every route
  // feasible and exchanges segments of 0-2 customers between two routes, annealing
  //   E = sum_r sqrt(slack_r) + CP_MU * absentDemand + CP_LAM * distance,
  // whose concave slack term merges crumbs into gaps. Absent customers enter gaps, or replace a
  // lighter customer, so the absent demand is absorbed bit by bit.
  struct CpView {
    vector<int> id, dep, L, dn;  // route without the skipped segment, sentinels included
    int m = 0, base = 0;         // node count; distance of the reduced route minus the original
  };
  CpView cpV1, cpV2;
  struct CpSnap {
    vector<Dyn> D;
    vector<int32_t> load, cnt;
    vector<int> freeR, fpos, activeR, apos, absent;
    int next = 0, used = 0;
    long long total = 0;
  };
  vector<float> cpG;

  void cpBuild(CpView& V, int r, int f, int k) {
    if ((int)V.id.size() < Rcnt[r] + 4) {
      size_t z = (size_t)Rcnt[r] * 2 + 64;
      V.id.resize(z), V.dep.resize(z), V.L.resize(z), V.dn.resize(z);
    }
    int m = 0, cut = -1;
    V.base = 0;
    for (int v = S(r); v != NONE;) {
      if (v == f && k > 0) {
        cut = m;
        V.base -= (int)D[D[v].pv].dn;
        for (int i = 0; i < k; i++) V.base -= (int)D[v].dn, v = (int)D[v].nx;
        const int d = pDist(V.id[m - 1], v);
        V.base += d;
        V.dn[m - 1] = d;
        continue;
      }
      V.id[m] = v;
      V.dep[m] = D[v].Dep;
      V.L[m] = D[v].L;
      V.dn[m] = (int)D[v].dn;
      m++;
      v = (int)D[v].nx;
    }
    V.m = m;
    if (cut < 0) return;
    for (int i = cut; i < m; i++) {
      const StaticNode& N = TW[V.id[i]];
      const int d = std::max(V.dep[i - 1] + V.dn[i - 1], (int)N.e) + N.s;
      if (d == V.dep[i]) break;
      V.dep[i] = d;
    }
    for (int i = cut - 1; i >= 0; i--) {
      const StaticNode& N = TW[V.id[i]];
      const int l = std::min((int)N.l, V.L[i + 1] - V.dn[i] - N.s);
      if (l == V.L[i]) break;
      V.L[i] = l;
    }
  }

  // Cheapest feasible position for segment c1 (,c2) in V: distance increase, or INT_MAX.
  int cpInsert(const CpView& V, int c1, int c2, int& after) const {
    const StaticNode A = TW[c1];
    const int last = c2 ? c2 : c1, d12 = c2 ? dist(c1, c2) : 0;
    int best = INT_MAX, ac = depotDist[c1];
    for (int i = 0; i + 1 < V.m; i++) {
      if (V.dep[i] > A.l) break;
      const int b = V.id[i + 1];
      const int acNext = isCust(b) ? dist(b, c1) : 0;
      int t = V.dep[i] + ac;
      if (t <= A.l) {
        t = std::max(t, (int)A.e) + A.s;
        bool ok = true;
        if (c2) {
          t += d12;
          ok = t <= TW[c2].l;
          t = std::max(t, (int)TW[c2].e) + TW[c2].s;
        }
        if (ok && t <= V.L[i + 1]) {
          const int cb = !isCust(b) ? depotDist[last] : c2 ? dist(b, c2) : acNext;
          const int delta = ac + d12 + cb - V.dn[i];
          if (t + cb <= V.L[i + 1] && delta < best) best = delta, after = V.id[i];
        }
      }
      ac = acNext;
    }
    return best;
  }

  void cpPut(int c1, int c2, int after) {
    insertAfter(c1, after);
    if (c2) insertAfter(c2, c1);
  }

  // Stops after maxSec, or when the absent demand has not dropped by another 10% for a while.
  // Returns true if every absent customer was placed; otherwise the state is left as it was.
  bool capPack(double maxSec) {
    if (absent.empty()) return true;
    const CpSnap snap{D, Rload, Rcnt, freeR, fpos, activeR, apos, absent, nextRouteId, used, total};
    const double t0 = elapsed(), endT = t0 + maxSec;
    // Gaps beyond the cap earn nothing extra. The cap follows the largest absent customer, so
    // that at the end the slack stays in several small mobile gaps instead of one large one.
    const int capMax = std::max(4, (int)(CP_CAP * avgQ));
    int cap = 0;
    cpG.resize(Q + 1);
    auto setCap = [&]() {
      int qm = 0;
      for (int c : absent) qm = std::max(qm, (int)TW[c].q);
      const int want = std::clamp(CP_QM * qm, 4, capMax);
      if (want == cap) return;
      cap = want;
      for (int s = 0; s <= Q; s++)
        cpG[s] = std::sqrt((float)cap) * (float)(s / cap) + std::sqrt((float)(s % cap));
    };
    const double lam = CP_LAM * n / (double)std::max(1LL, bTotal);
    long long dem = 0, it = 0;
    for (int c : absent) dem += TW[c].q;
    long long demMin = dem;
    double tMin = t0;
    const int KN = std::min(CP_KN, K);
    double temp = CP_T;
    while (!absent.empty() && !g_stop) {
      if ((it & 255) == 0) {
        const double t = elapsed();
        if (dem < 0.9 * demMin) demMin = dem, tMin = t;
        if (t >= endT || t - tMin > std::max(CP_PAT, 0.4 * (t - t0))) break;
        setCap();
        temp = CP_T * (1.0 - 0.8 * std::fmod((t - t0) / CP_CYC, 1.0));
      }
      it++;
      tick(OP_PACK, 4 + n / std::max(1, used));  // each step walks whole routes
      const double thr = -temp * std::log(rng.real() + 1e-300);

      if ((it & 7) == 0) {  // absent customer: into a gap, or in place of a lighter customer
        const int ai = rng.below((int)absent.size()), c = absent[ai], qc = TW[c].q;
        const int v0 = nbr[(size_t)c * K + 1 + rng.below(K - 1)].id;
        const int r = (int)D[v0].rt;
        if (r < 0) continue;
        const int s = Q - Rload[r];
        int after = -1;
        if (s >= qc) {
          cpBuild(cpV1, r, 0, 0);
          if (cpInsert(cpV1, c, 0, after) != INT_MAX) {
            begin();
            cpPut(c, 0, after);
            commit();
            absent[ai] = absent.back();
            absent.pop_back();
            dem -= qc;
            continue;
          }
        }
        int bu = 0, bAfter = -1;
        double bE = thr;
        for (int u = (int)D[S(r)].nx; isCust(u); u = (int)D[u].nx) {
          const int d = qc - TW[u].q;
          if (d > s || s - d > Q) continue;
          const double e0_ = cpG[s - d] - cpG[s] - CP_MU * d;
          if (e0_ >= bE + 1.0) continue;
          cpBuild(cpV1, r, u, 1);
          const int dd = cpInsert(cpV1, c, 0, after);
          if (dd == INT_MAX) continue;
          const double e = e0_ + lam * (dd + cpV1.base);
          if (e < bE) bE = e, bu = u, bAfter = after;
        }
        if (bu) {
          begin();
          remove(bu);
          cpPut(c, 0, bAfter);
          commit();
          dem += TW[bu].q - qc;
          absent[ai] = bu;
        }
        continue;
      }

      // Exchange u-segment of r1 (r1 has slack) with v-segment of r2
      int r1 = activeR[rng.below((int)activeR.size())];
      for (int z = 0; z < 8 && Rload[r1] == Q; z++) r1 = activeR[rng.below((int)activeR.size())];
      const int s1 = Q - Rload[r1];
      if (!Rcnt[r1]) continue;
      int u = (int)D[S(r1)].nx;
      for (int z = rng.below(Rcnt[r1]); z > 0; z--) u = (int)D[u].nx;
      const int kind = rng.below(8);  // 0-3: 1-1, 4: 0-1, 5: 1-2, 6: 2-1, 7: 2-2
      const int k1 = kind == 4 ? 0 : kind >= 6 ? 2 : 1, k2 = kind == 5 || kind == 7 ? 2 : 1;
      const int u2 = k1 == 2 ? (int)D[u].nx : 0;
      if (Rcnt[r1] <= k1 || (k1 == 2 && !isCust(u2))) continue;
      const int qu = (k1 ? TW[u].q : 0) + (u2 ? TW[u2].q : 0);
      const double g1 = cpG[s1];
      bool built = false;
      const int off = rng.below(KN - 1);
      const Nbr* nb = nbr.data() + (size_t)u * K + 1;
      for (int j = 0; j < KN - 1; j++) {
        const int v = nb[(j + off) % (KN - 1)].id;
        const int r2 = (int)D[v].rt;
        if (r2 < 0 || r2 == r1 || Rcnt[r2] <= k2) continue;
        const int v2 = k2 == 2 ? (int)D[v].nx : 0;
        if (k2 == 2 && !isCust(v2)) continue;
        const int d = TW[v].q + (v2 ? TW[v2].q : 0) - qu;  // r1 load change
        const int s2 = Q - Rload[r2];
        if (d > s1 || -d > s2) continue;
        const double e = cpG[s1 - d] + cpG[s2 + d] - g1 - cpG[s2];
        if (e >= thr + 0.25) continue;
        if (!built) cpBuild(cpV1, r1, u, k1), built = true;
        int a1 = -1, a2 = -1;
        const int d1 = cpInsert(cpV1, v, v2, a1);
        if (d1 == INT_MAX) continue;
        cpBuild(cpV2, r2, v, k2);
        const int d2 = k1 ? cpInsert(cpV2, u, u2, a2) : 0;
        if (d2 == INT_MAX) continue;
        if (e + lam * ((double)d1 + d2 + cpV1.base + cpV2.base) >= thr) continue;
        begin();
        if (k1) remove(u);
        if (u2) remove(u2);
        remove(v);
        if (v2) remove(v2);
        cpPut(v, v2, a1);
        if (k1) cpPut(u, u2, a2);
        commit();
        break;
      }
    }
    if (absent.empty()) return true;
    D = snap.D;  // dirty flags stay set: a superset of what differs from the best solution
    Rload = snap.load, Rcnt = snap.cnt;
    bumpAll();
    freeR = snap.freeR, fpos = snap.fpos, activeR = snap.activeR, apos = snap.apos;
    absent = snap.absent;
    nextRouteId = snap.next, used = snap.used, total = snap.total;
    return false;
  }

#ifdef FLEET_DIAG
  FleetTel tel;
  // Ruin-and-recreate a temperatura constante, sem mexer nos clientes sem lugar nem em saveBest().
  void diagPerturb(double T, long long its) {
    vector<int> hold;
    hold.swap(absent);
    fleetMode = capTight = capUltraTight = false;
    packW = 1;
    absW = nullptr;
    maxRoutes = used;
    for (long long i = 0; i < its; i++) {
      if ((i & 127) == 0) elapsed();
      begin();
      ruin(P.cbar, P.lmax, rng.real() < 0.30);
      const double thr = -T * std::log(rng.real() + 1e-300);
      recreate(false, 1, oTotal + (long long)(thr + 1.5 * T) + 1);
      if (absent.empty() && total < oTotal + thr + 1.5 * T) leanLocalSearch(order, P.lsk);
      if (absent.empty() && (used < oUsed || total < oTotal + thr)) commit();
      else rollback(), absent.clear();
    }
    absent.swap(hold);
  }
#endif

  // Fleet Reduction Engine (Phase 1 & Opportunistic Phase-2 Probes)
  bool runFleetReduction(double deadline, double stallPolishSec, double stallGiveUpSec,
                         int lb, bool allowMidPolish, long long& itTotal,
                         double patienceSec = 0.0) {
    if (bUsed <= lb || elapsed() >= deadline) return false;
    vector<uint32_t> absCnt(n + 1, 1);
    vector<int> routeFailCnt(n, 0);
    absW = &absCnt;
    fleetMode = true;
    initFailCaches();

    double db = P.blink, dc = P.cbar, dl = P.lmax;
    setPhase(P.fblink, P.fcbar, P.flmax);

    int startUsed = bUsed;
    int polishesAtCurrentK = 0;
    int lastDroppedR = -1;
    DIAG(tel.init(*this);)
    DIAG(if (getenv("DIAG_DIR")) patienceSec = 1e18;)  // espera o travamento em vez de desistir antes

    // Smart dropRoute() with zero-sqrt absorbability/overlap/slack scoring +
    // route-failure diversification + immediate deterministic greedy drain
    auto dropRoute = [&](bool diversify) {
      tick(OP_DROP, n);
      int pick = -1;
      double bestVal = 1e300;
      double capTotalNext = (double)std::max(1, used - 1) * (double)Q;
      bool nextCapTight = ((double)sumQ > 0.88 * capTotalNext);

      for (int r : activeR) {
        const int m = Rcnt[r];
        if (!m) continue;
        double unfitW = 0.0;
        int unfitCnt = 0, twFitCnt = 0, overlapSum = 0;
        const int tr = T(r);

        for (int c = (int)D[S(r)].nx; c != tr; c = (int)D[c].nx) {
          const StaticNode TC = TW[c];
          const int qc = TC.q, ce = TC.e, cl = TC.l, cs = TC.s;
          const int cx = XY[c].x, cy = XY[c].y;
          bool canFit = false, twFit = false;
          int ov = 0;

          const int pc = std::min(8, predCnt[c]);
          const Nbr* __restrict pn = predNbr.data() + (size_t)c * Kd;
          for (int k = 0; k < pc; k++) {
            int u = pn[k].id, r2 = (int)D[u].rt;
            if (r2 < 0 || r2 == r) continue;
            ov++;
            if (!canFit) {
              int arr = D[u].Dep + pn[k].d;
              if (arr <= cl) {
                int depC = (arr > ce ? arr : ce) + cs;
                int b = (int)D[u].nx;
                int cbLim = D[b].L - depC;
                if (cbLim >= 0) {
                  int64_t dx = (int64_t)cx - XY[b].x, dy = (int64_t)cy - XY[b].y;
                  if (dx * dx + dy * dy <= (int64_t)cbLim * cbLim + cbLim) {
                    twFit = true;
                    if (Rload[r2] + qc <= Q) canFit = true;
                  }
                }
              }
            }
          }
          const int sc = std::min(8, succCnt[c]);
          const Nbr* __restrict sn = succNbr.data() + (size_t)c * Kd;
          for (int k = 0; k < sc; k++) {
            int v = sn[k].id, r2 = (int)D[v].rt;
            if (r2 < 0 || r2 == r) continue;
            ov++;
            if (!canFit) {
              int maxArrV = D[v].L - cs - sn[k].d;
              if (ce <= maxArrV) {
                int a = (int)D[v].pv;
                int maxStart = cl < maxArrV ? cl : maxArrV;
                int acLim = maxStart - D[a].Dep;
                if (acLim >= 0) {
                  int64_t dx = (int64_t)cx - XY[a].x, dy = (int64_t)cy - XY[a].y;
                  if (dx * dx + dy * dy <= (int64_t)acLim * acLim + acLim) {
                    twFit = true;
                    if (Rload[r2] + qc <= Q) canFit = true;
                  }
                }
              }
            }
          }

          overlapSum += std::min(ov, 10);
          if (twFit) twFitCnt++;
          if (canFit) {
            unfitW += 0.25 * (double)absCnt[c];
          } else {
            unfitW += (double)absCnt[c];
            unfitCnt++;
          }
        }

        double overlapFrac = (double)overlapSum / (10.0 * m);
        double twFitFrac = (double)twFitCnt / (double)m;
        double timeSlack = (double)((D[S(r)].L - e0) + (H - D[T(r)].Dep)) / std::max(1.0, (double)H);
        timeSlack = std::clamp(timeSlack, 0.0, 1.0);
        double capSlack = 1.0 - (double)Rload[r] / std::max(1.0, (double)Q);
        double slackBonus = nextCapTight ? capSlack : timeSlack;

        double val = (unfitW + 0.35 * unfitCnt + 0.12 * m) *
                     (1.0 - 0.32 * overlapFrac) *
                     (1.0 - 0.22 * twFitFrac) *
                     (1.0 - 0.22 * slackBonus);
        if (nextCapTight) {
          val *= (0.75 + 0.50 * ((double)Rload[r] / std::max(1.0, (double)Q)));
        }
        val *= (1.0 + 0.55 * routeFailCnt[r]);
        if (diversify)
          val *= (0.85 + 0.30 * rng.real());
        else
          val += 1e-6 * rng.real();

        if (val < bestVal) bestVal = val, pick = r;
      }

      if (pick < 0) return;
      lastDroppedR = pick;
      DIAG(vector<int> dropped;)
      begin();
      while (Rcnt[pick]) {
        int c = (int)D[S(pick)].nx;
        remove(c);
        absent.push_back(c);
        DIAG(dropped.push_back(c);)
      }
      commit();
      maxRoutes = used;
      updateCapFlags();

      // Immediate deterministic greedy drain of easily-absorbable customers
      if (!absent.empty()) {
        vector<int> initOrd = absent;
        if (capTight) {
          std::sort(initOrd.begin(), initOrd.end(),
                    [&](int a, int b) { return TW[a].q > TW[b].q; });
        } else {
          std::sort(initOrd.begin(), initOrd.end(),
                    [&](int a, int b) { return (TW[a].l - TW[a].e) < (TW[b].l - TW[b].e); });
        }
        absent.clear();
        begin();
        for (int c : initOrd) {
          if (findInsertionNoBlink(c, false))
            insertAfterKnown(c, bestAfter, bestAc, bestCb);
          else
            absent.push_back(c);
        }
        commit();
      }
      DIAG(tel.attempt(*this, pick, dropped, diversify);)
    };

    restoreBest();
    absent.clear();
    maxRoutes = used;
    dropRoute(false);

    int bestAbs = (int)absent.size();
    double lastDrop = elapsed();
    double lastProgress = lastDrop;
    double lastRouteCut = lastDrop;
    double lastSqueezeT = lastDrop - 1.0;
    double lastCascadeT = lastDrop - 1.0;
    double nextPackT = 0;
    double lastTargetCompT = lastDrop - 1.0;
    long long it = 0, itSinceDrop = 0;

    // Immediate quick squeeze if greedy drain already got absent down to <= 4
    if (!absent.empty() && absent.size() <= 4 && elapsed() < deadline) {
      if (runPenaltySqueeze(absent, 180, 0.04)) {
        bestAbs = 0;
      }
    }

    while (!g_stop) {
      if (absent.empty()) {
        saveBest();
        DIAG(tel.cut(*this);)
        lastDrop = elapsed();
        lastRouteCut = lastDrop;
        lastProgress = lastDrop;
        polishesAtCurrentK = 0;
        itSinceDrop = 0;
        std::fill(routeFailCnt.begin(), routeFailCnt.end(), 0);
        if (bUsed <= lb || lastDrop >= deadline) break;
        if ((startUsed - bUsed) % 10 == 0 && bUsed > lb) {
          fullVND(12, 0.15);
          if (used < bUsed || (used == bUsed && total < bTotal)) saveBest();
          if (bUsed <= lb) break;
        }
        dropRoute(false);
        bestAbs = (int)absent.size();
        if (!absent.empty() && absent.size() <= 4 && elapsed() < deadline) {
          runPenaltySqueeze(absent, 180, 0.04);
          if ((int)absent.size() < bestAbs) bestAbs = (int)absent.size();
        }
        continue;
      }

      if ((it & 63) == 0) {
        double t = elapsed();
        if (t >= deadline) break;
#ifdef FLEET_DIAG
        if (tel.fork4(*this)) {  // só no processo-ramo; o pai espera e termina
          const bool swapTarget = tel.branch & 1, perturb = tel.branch & 2;  // A 00, B 10, C 01, D 11
          rng = Rng(0xD1A6000ULL + tel.seedIdx);
          allowMidPolish = false;  // a troca automática de rota mudaria o tratamento
          patienceSec = 1e18;
          deadline = t + (getenv("DIAG_BUDGET") ? atof(getenv("DIAG_BUDGET")) : 30.0);
          if (swapTarget) {
            if (lastDroppedR >= 0 && lastDroppedR < n) routeFailCnt[lastDroppedR] += 1000;
            restoreBest();
            absent.clear();
          }
          if (perturb) {
            const double avgE = (double)bTotal / std::max(1, n + bUsed);
            setPhase(db, dc, dl);
            diagPerturb(0.25 * std::clamp(1.75 * avgE, 55.0, 95.0), 400LL * n);
            setPhase(P.fblink, P.fcbar, P.flmax);
            fleetMode = true;
            absW = &absCnt;
            updateCapFlags();
          }
          if (swapTarget && used < bUsed) continue;  // a perturbação já cortou
          if (swapTarget) {
            syncBestFull();
            for (int i = 1; i <= n; i++) absCnt[i] = std::max(1u, absCnt[i] >> 1);
            dropRoute(true);
            itSinceDrop = 0;
          }
          bestAbs = (int)absent.size();
          lastDrop = lastProgress = elapsed();
          tel.start(*this);
          continue;
        }
#endif
        double stalled = t - lastProgress;
        double sinceDrop = t - lastDrop;

        // Interleaved Distance Compression to break the conservation-of-time wall
        int maxPolishes = (n >= 3500 && !capTight) ? 3 : (capUltraTight ? 1 : 2);
        if (allowMidPolish && (int)absent.size() > P1_BURST_ABS && polishesAtCurrentK < maxPolishes &&
            (stalled > stallPolishSec || sinceDrop > stallPolishSec * 2.2) &&
            deadline - t > 3.0) {
          if (lastDroppedR >= 0 && lastDroppedR < n) routeFailCnt[lastDroppedR]++;
          long long distBefore = bTotal;
          int routesBefore = bUsed;
          double maxBurst = (n >= 4000) ? 3.2 : 2.4;
          double burstDur = std::min(maxBurst, (deadline - t) * 0.28);
          double avgE = (double)bTotal / std::max(1, n + bUsed);
          double bt0 = std::clamp(1.6 * avgE, 40.0, 90.0);
          setPhase(db, dc, dl);
          itTotal += compressDistance(burstDur, bt0, 0.8);
          setPhase(P.fblink, P.fcbar, P.flmax);
          fleetMode = true;
          absW = &absCnt;

          if (bUsed < routesBefore) {
            lastRouteCut = elapsed();
            polishesAtCurrentK = 0;
            std::fill(routeFailCnt.begin(), routeFailCnt.end(), 0);
          } else {
            polishesAtCurrentK++;
            if (bTotal > (long long)(distBefore * 0.9985) && polishesAtCurrentK >= 2)
              polishesAtCurrentK = maxPolishes;
          }
          if (bUsed <= lb) break;
          for (int i = 1; i <= n; i++) absCnt[i] = std::max(1u, absCnt[i] >> 1);
          dropRoute(true);
          bestAbs = (int)absent.size();
          lastDrop = elapsed();
          lastProgress = lastDrop;
          itSinceDrop = 0;
          continue;
        }
        if (stalled > stallGiveUpSec || sinceDrop > stallGiveUpSec * 2.2) {
          // Stalled: restart the polish/drop cycle until patienceSec passes without a route drop
          if (t - lastRouteCut >= patienceSec) break;
          polishesAtCurrentK = 0;
          lastProgress = lastDrop = t;
        }
      }

      // ---- Specialized Fleet-Elimination Rescue Triggers (outside open journal!) ----
      double nowT = elapsed();

      // Trigger P: capacity packing once a route resists and the slack left is a small
      // fraction of one average customer per route. Takes at most half of the stalled time.
      if (!absent.empty() && (double)maxRoutes * Q - (double)sumQ < CP_FR * avgQ * maxRoutes &&
          nowT - lastRouteCut > CP_WAIT && nowT > nextPackT && nowT < deadline - 0.1) {
        const bool packed = capPack(deadline - nowT);
        const double t = elapsed();
        nextPackT = t + CP_REST * (t - nowT);
        lastProgress += t - nowT, lastDrop += t - nowT;
        nowT = t;
        if (packed) continue;
      }

      // Trigger B: Sequential 1-by-1 Adaptive-Penalty Cascade for ultra-tight capacity
      if (capTight && !absent.empty() &&
          (itSinceDrop >= 40 || capUltraTight) &&
          (nowT - lastCascadeT > (capUltraTight ? 0.35 : 0.70)) &&
          nowT < deadline - 0.15) {
        lastCascadeT = nowT;
        double cascBudget = std::min(capUltraTight ? 1.8 : 0.8,
                                     std::max(0.08, (deadline - nowT) * 0.25));
        int gained = runSequentialSqueezeCascade(cascBudget);
        if (gained > 0 && (int)absent.size() < bestAbs) {
          bestAbs = (int)absent.size();
          lastProgress = elapsed();
        }
        if (absent.empty()) continue;
      }

      // Trigger C: Targeted Local Neighborhood Compression around absent customers
      if (P1_TIMED_REPAIR && !capTight && !absent.empty() && absent.size() <= 10 &&
          (nowT - lastTargetCompT > 0.45) && (nowT - lastProgress > 0.25) &&
          nowT < deadline - 0.10) {
        lastTargetCompT = nowT;
        targetedCompress(absent, 0.045);
        begin();
        still.clear();
        for (int c : absent) {
          if (findInsertionNoBlink(c, false)) {
            insertAfterKnown(c, bestAfter, bestAc, bestCb);
          } else if (!trySqueeze2(c)) {
            still.push_back(c);
          }
        }
        absent.swap(still);
        commit();
        if ((int)absent.size() < bestAbs) {
          bestAbs = (int)absent.size();
          lastProgress = elapsed();
        }
        if (absent.empty()) continue;
      }

      // Trigger A: Adaptive-Penalty Tabu Squeeze when absent is small (1..6)
      if ((P1_TIMED_REPAIR || capTight) && !absent.empty() && (int)absent.size() <= (capTight ? 6 : 5) &&
          (nowT - lastSqueezeT > (absent.size() == 1 ? 0.22 : 0.14)) &&
          nowT < deadline - 0.08) {
        lastSqueezeT = nowT;
        bool squeezed = false;
        if (absent.size() <= 3) {
          int steps = (absent.size() == 1) ? 700 : 320;
          double sec = (absent.size() == 1) ? 0.14 : 0.07;
          squeezed = runPenaltySqueeze(absent, steps, std::min(sec, deadline - nowT));
        }
        if (!squeezed && !absent.empty()) {
          int hard = absent[0];
          for (int c : absent) {
            if (capTight ? (TW[c].q > TW[hard].q) : (absCnt[c] > absCnt[hard])) hard = c;
          }
          vector<int> one = {hard};
          squeezed = runPenaltySqueeze(one, 360, std::min(0.07, deadline - nowT));
        }
        if (squeezed) {
          if ((int)absent.size() < bestAbs) {
            bestAbs = (int)absent.size();
            lastProgress = elapsed();
          }
          if (absent.empty()) continue;
        }
      }

      // ---- Core Guided Ejection Search + 1-Step / 2-Step Feasible Squeezing ----
      it++;
      itTotal++;
      itSinceDrop++;
      oldAbsBuf = absent;
      begin();
      bool focused = absent.size() <= 8 && rng.real() < P1_GES;
      int focusC = -1;
      if (focused) {
        // Focused Nagata-Braysy GES step: no random ruin, one customer at a time
        int idx = 0;
        if (rng.real() < 0.70) {
          for (int i = 1; i < (int)absent.size(); i++)
            if (absCnt[absent[i]] > absCnt[absent[idx]]) idx = i;
        } else {
          idx = rng.below((int)absent.size());
        }
        focusC = absent[idx];
        absent.erase(absent.begin() + idx);
        if (findInsertionNoBlink(focusC, false, -1, -1, true)) {
          insertAfterKnown(focusC, bestAfter, bestAc, bestCb);
        } else if (!TEL(TO_CHAIN, tryFeasibleEjectionChain(focusC, 3, &absCnt)) &&
                   !(capTight && TEL(TO_CAPSWAP, tryCapFreeSwap(focusC)))) {
          outBuf.clear();
          if (TELX(TO_DEEP, tryEjectDeep(focusC, absCnt, outBuf, true))) {
            absent.insert(absent.end(), outBuf.begin(), outBuf.end());
            perturbAround(focusC, 5);
          } else {
            absent.push_back(focusC);
          }
        }
      } else {
        bool didOv = rng.real() < P1_OV && ruinOverlapping(true);
        if (!didOv) ruin(P.cbar, P.lmax, false);
        recreate(didOv);
      }

      if (!focused && !absent.empty()) {
        if (absent.size() <= 8 && (it & 3) == 0) {
          still.clear();
          for (int c : absent) {
            if (!TEL(TO_SQ1, trySqueeze1(c))) still.push_back(c);
          }
          absent.swap(still);
        }
        if (!absent.empty() && absent.size() <= 6 && (it & 7) == 0) {
          still.clear();
          for (int c : absent) {
            if (!TEL(TO_SQ2, trySqueeze2(c))) still.push_back(c);
          }
          absent.swap(still);
        }
        if (capTight && !absent.empty() && absent.size() <= 14 && (it & 7) == 0) {
          still.clear();
          for (int c : absent) {
            if (!TEL(TO_CAPSWAP, tryCapFreeSwap(c))) still.push_back(c);
          }
          absent.swap(still);
        }
        if (!absent.empty()) {
          still.clear();
          outBuf.clear();
          for (int c : absent) {
            if (!TELX(TO_EJECT, tryEject(c, absCnt, outBuf))) still.push_back(c);
          }
          still.insert(still.end(), outBuf.begin(), outBuf.end());
          absent.swap(still);
        }
      }

      uint64_t sn = 0, so = 0;
      for (int c : absent) sn += absCnt[c];
      for (int c : oldAbsBuf) so += absCnt[c];

      int newSz = (int)absent.size(), oldSz = (int)oldAbsBuf.size();
      bool accept;
      if (!capTight && itSinceDrop > P1_EASY * n) {
        // Stuck with slack capacity: time slack is what is missing, so distance matters. With
        // absence counts alone the pool grew to hundreds of customers and distance degraded.
        const double avgE = (double)bTotal / (n + bUsed);
        const double gain = (oldSz - newSz) + ((double)so - (double)sn) / P1_CNT;
        accept = (double)(total - oTotal) <
                 avgE * (P1_PRICE * gain - P1_TEMP * std::log(rng.real() + 1e-300));
      } else {
        int capAbs = std::max(bestAbs + 8, std::min(oldSz + 4, (int)(oldSz * 1.35 + 4)));
        accept = (newSz < oldSz) || (newSz == oldSz && sn <= so) || (newSz <= capAbs && sn < so);
      }

      for (int c : absent) absCnt[c]++;
      if ((it & 4095) == 0) {
        uint32_t mx = 0;
        for (int i = 1; i <= n; i++)
          if (absCnt[i] > mx) mx = absCnt[i];
        if (mx > 100000u)
          for (int i = 1; i <= n; i++) absCnt[i] = std::max(1u, absCnt[i] >> 1);
      }

      DIAG(tel.step(*this, accept ? absent : oldAbsBuf, accept, !capTight && itSinceDrop > P1_EASY * n);)
      if (accept) {
        commit();
      } else {
        rollback();
        absent.swap(oldAbsBuf);
        if (focused) {  // refresh TW/cap slack around the stuck customer
          begin();
          perturbAround(focusC, 4);
          commit();
        }
      }

      DIAG(tel.window(*this);)
      if ((int)absent.size() < bestAbs) {
        bestAbs = (int)absent.size();
        if (bestAbs <= 18) lastProgress = elapsed();
      }
    }

    DIAG(if (tel.child) tel.finish(*this, false); tel.close(*this, "fim"); if (tel.f) fclose(tel.f), tel.f = nullptr;)
    setPhase(db, dc, dl);
    fleetMode = false;
    capTight = false;
    capUltraTight = false;
    packW = 1;
    absW = nullptr;
    noW = 0;
    restoreBest();
    absent.clear();
    return bUsed < startUsed;
  }


  // ---- Memetic stage: diverse elites -> SREX + seam-focused education (swarm_x6) ----
  // Leaves the global champion loaded as working and best state.
  long long memeticStage(double dur) {
    long long its = 0;
    const double start = elapsed(), endT = start + dur;
    Elite gBest = extractElite();
    ElitePool pool;
    const double cloneThr = std::clamp(30.0 / std::max(1, n), 0.008, 0.03);
    auto avgE = [&] { return (double)gBest.cost / std::max(1, n + gBest.used); };
    bool dr = false;

    // 2A: anchor (30%) + two diverse elites (15% each)
    const double tAnchor = T_SCALE ? std::max(45.0, 1.65 * avgE()) : std::clamp(1.65 * avgE(), 45.0, 90.0);
    const double tEnd = T_SCALE ? 0.08 * avgE() : 1.5;
    its += educateBurst(dur * 0.30, tAnchor, tEnd, nullptr, 0.0,
                        true, 0.2, gBest, dr);
    pool.add(gBest, n, cloneThr);
    for (int k = 0; k < 2 && !g_stop; k++) {
      const Elite base = pool.pool[pool.bestIdx()];
      its += diversifyAndEducate(base, gBest, k, dur * 0.15, avgE(), gBest, dr);
      pool.add(extractElite(), n, cloneThr);
      pool.add(gBest, n, cloneThr);
    }

    // 2B: SREX + seam-focused education
    const double edu = std::max(0.25, dur * 0.05);
    vector<int> seam;
    int stale = 0, prof = 2;
    while (!g_stop && endT - elapsed() > 0.6 * edu) {
      const double left = endT - elapsed();
      if (pool.size() < 2 || stale >= 4) {
        const Elite base = pool.pool[rng.below(pool.size())];
        its += diversifyAndEducate(base, gBest, prof++ % 3, std::min(left, 2 * edu), avgE(),
                                   gBest, dr);
        pool.add(extractElite(), n, cloneThr);
        pool.add(gBest, n, cloneThr);
        stale = 0;
        // identical basins again: crossover has nothing to exchange, hand time back
        if (pool.size() < 2) break;
        continue;
      }
      auto bf = pool.biasedFitness(n);
      int ia = pool.selectParent(bf, rng), ib = pool.selectParent(bf, rng, ia);
      if (ia == ib) ib = (ia + 1) % pool.size();
      const Elite pA = pool.pool[ia], pB = pool.pool[ib];
      const long long prevCost = gBest.cost;
      const int prevUsed = gBest.used;
      st.srexTried++;
      seam.clear();
      if (!srexCrossover(pA, pB, gBest.used, seam, its)) {
        stale++;
        continue;
      }
      st.srexOk++;
      fullVND(16, 0.12, seam.empty() ? nullptr : &seam);
      if (used < bUsed || (used == bUsed && total < bTotal)) saveBest();
      restoreBest();
      const double f = std::clamp((elapsed() - start) / dur, 0.0, 1.0);
      const double tEduHi = T_SCALE ? std::max(18.0, avgE() * (1.35 - 0.7 * f))
                                    : std::clamp(avgE() * (1.35 - 0.7 * f), 18.0, 75.0);
      const double tEduLo = T_SCALE ? std::max(1.0, avgE() * (0.06 - 0.03 * f)) : (1.25 - 0.75 * f);
      its += educateBurst(std::min(edu, std::max(0.0, endT - elapsed())),
                          tEduHi, tEduLo,
                          &seam, 0.35, true, std::min(0.15, edu * 0.25), gBest, dr);
      Elite off = extractElite();
      if (off.used < gBest.used || (off.used == gBest.used && off.cost < gBest.cost)) gBest = off;
      if (off.used == std::min(pA.used, pB.used) && off.cost < std::min(pA.cost, pB.cost))
        st.srexBeatPar++;
      pool.add(std::move(off), n, cloneThr);
      pool.add(gBest, n, cloneThr);
      if (gBest.used < prevUsed || gBest.cost < prevCost) st.srexNewBest++, stale = 0;
      else stale++;
    }
    loadRoutes(gBest.routes);
    syncBestFull();
    maxRoutes = bUsed;
    fprintf(stderr, "memetico: pool=%d div=%.3f srex=%lld/%lld novos=%lld rotas=%d dist=%lld t=%.2f\n",
            pool.size(), pool.avgDiversity(n), st.srexOk, st.srexTried, st.srexNewBest, bUsed,
            bTotal, elapsed());
    return its;
  }

  // Fast Hilbert-order initial construction + immediate Granular VND
  void buildInitial() {
    begin();
    double oldBlink = P.blink;
    setPhase(0.0, P.cbar, P.lmax);
    recreate();
    setPhase(oldBlink, P.cbar, P.lmax);
    commit();
    saveBest();
    fullVND(12, 0.25);
    if (used < bUsed || (used == bUsed && total < bTotal)) saveBest();
    restoreBest();
  }

  void print() const {
    int k = 1;
    for (int r : activeR) {
      if (!Rcnt[r]) continue;
      printf("Route #%d:", k++);
      const int tr = T(r);
      for (int v = (int)D[S(r)].nx; v != tr; v = (int)D[v].nx) printf(" %d", orig[v]);
      printf("\n");
    }
    printf("Cost %lld\n", total);
  }
};

#ifndef P2_ROUND
#define P2_ROUND 0.5
#endif
#ifndef P2_TF
#define P2_TF 4.0  // colder spends a third of the schedule where almost nothing is accepted
#endif
#ifndef FLEET_SEQ  // with FLEET_PEN: the usual fleet phase runs in full and the penalised search gets what is left
#define FLEET_SEQ 1
#endif
#ifndef P1_SHARE
#define P1_SHARE 0.52
#endif
#ifndef FLEET_PEN  // penalised search at K-1 routes once the ejection search stops cutting
#define FLEET_PEN 1
#endif
#ifndef P1_PAT
#define P1_PAT 0.25
#endif

using Routes = vector<vector<int>>;  // master customer ids

struct Sol {
  Routes r;
  long long cost = 0;
  bool betterThan(const Sol& o) const {
    return r.size() != o.r.size() ? r.size() < o.r.size() : cost < o.cost;
  }
};

// Runs job on a compact copy of the instance ordered by customer id, starting from `cur`.
template <class Job>
static Sol soloRound(const Solver& M, const Sol& cur, Rng& rng, long long& its, const Job& job) {
  vector<int> ids(M.n);
  for (int i = 0; i < M.n; i++) ids[i] = i + 1;
  Solver s(Params{}, rng.next());
  s.loadSub(M, ids);
  s.buildNeighbors(&M);
  s.init();
  s.loadRoutes(cur.r);
  s.syncBestFull();
  s.maxRoutes = s.used;
  its += job(s);
  Sol out;
  out.r = s.extractRawRoutes();
  out.cost = s.total;
  for (auto& q : out.r)
    for (int& c : q) c = s.orig[c];
  return out;
}

static void printSol(const Solver& M, const Sol& s) {
  int k = 1;
  for (auto& q : s.r) {
    printf("Route #%d:", k++);
    for (int c : q) printf(" %d", M.orig[c]);
    printf("\n");
  }
  printf("Cost: %lld\n", s.cost);
  fflush(stdout);
}

#ifndef PACE
#define PACE 0.48
#endif
#ifndef REHEAT_T  // start temperature of a reheat, as a share of the Phase-2 one
#define REHEAT_T 0.25
#endif
#ifndef REHEAT_LEN  // virtual length of a reheat, as a share of the limit
#define REHEAT_LEN 0.1
#endif

int main(int argc, char** argv) {
  T0 = std::chrono::steady_clock::now();
  if (argc != 4) {
    fprintf(stderr, "uso: %s instancia.vrp segundos semente\n", argv[0]);
    return 2;
  }
  const double limit = atof(argv[2]);
  const uint64_t seed = strtoull(argv[3], nullptr, 10);
  if (!(limit > 0)) return 2;
  g_wallEnd = limit - std::clamp(0.002 * limit, 0.35, 3.0);
  std::signal(SIGTERM, on_term);
  std::signal(SIGINT, on_term);

  Solver M(Params{}, seed);
  M.load(argv[1]);
  DIAG(g_fileId = &M.orig;)
  M.buildNeighbors();
  M.init();
  Rng rng(seed ^ 0xA5A5A5A5ULL);
  M.buildInitial();
  Sol best;
  best.r = M.extractRawRoutes();
  best.cost = M.total;
  const int lb = (int)((M.sumQ + M.Q - 1) / M.Q);
  const double plan = limit * PACE;
  long long it1 = 0, it2 = 0;
  auto report = [&](const char* tag) {
    fprintf(stderr, "%s rotas=%d dist=%lld it=%lld virtual=%.2f real=%.2f\n", tag,
            (int)best.r.size(), best.cost, it1 + it2, g_vns * 1e-9, wall());
  };
  report("inicio");

  // ---- Phase 1 ----
  Sol cur = soloRound(M, best, rng, it1, [&](Solver& s) {
    long long it = 0;
    s.runFleetReduction(plan * P1_SHARE, std::clamp(0.055 * plan, 1.2, 3.3),
                        std::clamp(0.16 * plan, 2.5, 9.6), lb, true, it,
                        (FLEET_PEN && !FLEET_SEQ ? 0.02 : P1_PAT) * plan);
    if (FLEET_PEN)
      {
#ifdef PF_SEC
        s.penalisedFleet(elapsed() + PF_SEC, it);  // timing runs only
#else
        while (s.used > lb && elapsed() < 0.42 * plan && !g_stop && (PF_SREX ? s.penalisedRecomb(0.42 * plan, it) : s.penalisedFleet(0.42 * plan, it))) {}
#endif
      }
    return it;
  });
  if (cur.betterThan(best)) best = cur;
  report("frota");
  if (!g_stop) printSol(M, best);
#ifdef FLEET_ONLY  // experiments on Phase 1
  if (g_stop) printSol(M, best);
  return 0;
#endif

  // Cools t0 -> tf over `span` virtual seconds, starting from the best solution.
  auto anneal = [&](double t0, double span, double tfTarget) {
    const double start = elapsed(), tf = std::min(tfTarget, t0);
    const int rounds = std::max(1, (int)(span / P2_ROUND));
    auto temp = [&](double f) { return t0 * std::pow(tf / t0, std::clamp(f, 0.0, 1.0)); };
    cur = best;
    for (int k = 0; k < rounds && !g_stop; k++) {
      const double endT = start + span * (k + 1) / rounds, f0 = (elapsed() - start) / span;
      if (f0 >= 1.0) break;
      const bool cold = (double)k / rounds > 0.6;
      cur = soloRound(M, cur, rng, it2, [&](Solver& s) {
        const long long it = s.annealSlice(endT - (cold ? 0.05 : 0.0), temp(f0),
                                           temp((endT - start) / span), cold);
        if (cold && !g_stop) {
          s.fullVND(16, 0.05, nullptr, true);
          if (s.used < s.bUsed || (s.used == s.bUsed && s.total < s.bTotal)) s.saveBest();
          s.restoreBest();
        }
        return it;
      });
      if (cur.betterThan(best)) best = cur;
    }
  };

  // ---- Phase 2 (Anytime Distance: complete cooling cycles with credit-based viable/bank/memetic policy) ----
  M.allowDepotEnds = true;
  double avgEdge = (double)best.cost / std::max(1, M.n + (int)best.r.size());
  double t0 = T_SCALE ? std::max(55.0, 1.75 * avgEdge) : std::clamp(1.75 * avgEdge, 55.0, 95.0);
  double tfTarget = T_SCALE ? 0.08 * avgEdge : (double)P2_TF;
  long long lastFleetTryCost = best.cost;
  bool fleetRetryDone = false, justBanked = false;
  int bankCooldown = 0, memCooldown = 0;
  bool lastViableStalled = false;
  for (int cycle = 0; !g_stop; cycle++) {
    if (!fleetRetryDone && justBanked && (int)best.r.size() > lb && best.cost <= (long long)(0.96 * lastFleetTryCost)) {
      fleetRetryDone = true;
      justBanked = false;
      const double fSpan = std::max(1.0, 0.05 * limit);
      cur = soloRound(M, best, rng, it1, [&](Solver& s) {
        s.allowDepotEnds = false;
        long long it = 0;
        s.runFleetReduction(elapsed() + fSpan, std::clamp(0.25 * fSpan, 0.5, 2.0),
                            std::clamp(0.6 * fSpan, 1.0, 4.0), lb, true, it, 0.8 * fSpan);
        return it;
      });
      if (cur.r.size() < best.r.size()) {
        best = cur;
        lastFleetTryCost = best.cost;
        avgEdge = (double)best.cost / std::max(1, M.n + (int)best.r.size());
        t0 = T_SCALE ? std::max(55.0, 1.75 * avgEdge) : std::clamp(1.75 * avgEdge, 55.0, 95.0);
        tfTarget = T_SCALE ? 0.08 * avgEdge : (double)P2_TF;
        bankCooldown = memCooldown = 0;
        lastViableStalled = false;
        report("frota2");
        if (!g_stop) printSol(M, best);
      }
      if (g_stop) break;
    }
    justBanked = false;
    const double span = (cycle == 0 && M.n >= 2000)
                            ? std::min(0.20 * limit, std::max(0.08 * limit, 0.39 * limit - elapsed()))
                            : std::max(0.5, (M.n >= 2000 ? 0.10 : std::min(0.16, 0.08 + 0.04 * cycle)) * limit);
    const Sol before = best;
    const bool runBank = DIST_BANK && cycle > 0 && lastViableStalled && bankCooldown == 0;
    const bool runMem = MEM_STACK && !runBank && cycle > 0 && lastViableStalled && bankCooldown > 0 && memCooldown == 0 && (int)best.r.size() >= 6;
    if (runBank) {
      cur = soloRound(M, best, rng, it2, [&](Solver& s) {
        return s.bankAnneal(elapsed() + span, 1.2 * avgEdge, 0.07 * avgEdge);
      });
      if (cur.betterThan(best)) {
        best = cur;
        bankCooldown = 0;
        lastViableStalled = false;
        justBanked = true;
      } else {
        bankCooldown = 3;
      }
      report("banco");
    } else if (runMem) {
      cur = soloRound(M, best, rng, it2, [&](Solver& s) {
        return s.memeticStage(span);
      });
      if (cur.betterThan(best)) {
        best = cur;
        memCooldown = 0;
        lastViableStalled = false;
      } else {
        memCooldown = 2;
      }
      report("memetico");
    } else {
      const double tHi = (cycle == 0) ? t0
                         : (lastViableStalled ? 0.50 * t0 : ((cycle == 1 && M.n >= 2000) ? 0.40 * t0 : REHEAT_T * t0));
      anneal(tHi, span, tfTarget);
      const double stallMul = (M.n >= 2000) ? 0.9995 : 0.998;
      const bool moved = best.r.size() < before.r.size() || best.cost <= (long long)(stallMul * before.cost);
      lastViableStalled = !moved;
      if (bankCooldown > 0) bankCooldown--;
      if (memCooldown > 0) memCooldown--;
      report(cycle == 0 ? "dist" : "reaquece");
    }
    if (!g_stop && (cycle == 0 || best.betterThan(before))) printSol(M, best);
  }
  printSol(M, best);
  report("fim");
  return 0;
}

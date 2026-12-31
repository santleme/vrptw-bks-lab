#include <cassert>
#include <numeric>

#define main champion_seq_main
#include "../../workspace/exp/champion_seq.cpp"
#undef main

int main() {
  constexpr int routeSize = 160;
  constexpr int ejected = routeSize + 1;
  Solver solver(Params{}, 1);
  solver.n = solver.Q = ejected;
  solver.H = 1000;
  solver.XY.assign(3 * solver.n + 1, XY16{0, 0});
  solver.TW.assign(3 * solver.n + 1, StaticNode{0, solver.H, 0, 1});
  solver.depotDist.assign(solver.n + 1, 0);
  solver.init();
  solver.K = 1;
  solver.nbr.assign(solver.n + 1, Nbr{routeSize, 0});
  solver.P.aseed = 0;
  solver.P.split = 0;

  vector<int> route(routeSize);
  std::iota(route.begin(), route.end(), 1);
  solver.loadRoutes({route});
  solver.outBuf.push_back(ejected);  // Scratch still contains the previously ejected customer.
  solver.rng = Rng(17);  // Forces a length of 137, starting near the tail.

  solver.begin();
  solver.ruin(20, routeSize);
  solver.commit();

  constexpr int removed = 137;
  assert(solver.absent.size() == 1 + removed);
  const auto routes = solver.extractRawRoutes();
  assert(routes.size() == 1 && routes.front().size() == routeSize - removed);
  vector<int> seen(solver.n + 1);
  for (int c : solver.absent) {
    assert(solver.D[c].rt == -1);
    seen[c]++;
  }
  for (int c : routes.front()) {
    assert(solver.D[c].rt >= 0);
    seen[c]++;
  }
  for (int c = 1; c <= solver.n; c++) assert(seen[c] == 1);
}

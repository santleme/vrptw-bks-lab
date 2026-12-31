# A Single-Thread Three-Phase Search for the CVRPLib VRPTW BKS Challenge

CVRPLib VRPTW BKS Challenge — Technical Report Document. **Draft.**

## 1 Team Information

**Team Name:** Spyglass

**Members:** Gustavo Moreira¹, Lucas Santleme¹

**Affiliations:** ¹Independent Researcher

## Abstract

We present `champion_seq`, a single-thread C++17 solver for the VRPTW, designed for the Challenge's 1,000 to 10,000 customers and tested here up to 1,280 customers. It follows a three-phase design: (i) fleet reduction with an ejection pool, ejection chains and penalty-based repair, plus a capacity-packing step near the capacity bound; (ii) distance minimisation with string-removal ruin and recreate and local search under simulated annealing; and (iii) reheats from the best solution until the time limit. A virtual clock of counted work makes the search trajectory reproducible for a given executable, time limit and seed.

## 2 Context

### 2.1 The Challenge

The CVRPLib VRPTW Best Known Solution Challenge runs for 30 days from 24 February 2027. Its XLTW instances have 1,000 to 10,000 customers; they keep the locations and demands of the XL CVRP instances, add time windows and service times, use a new capacity, and stay confidential until the start. A feasible solution is judged first by its number of routes and then by its total distance, with distances rounded to the nearest integer and travel time equal to distance. A team scores the days during which it holds a best known solution, plus a 5-day bonus for the final one. A separate pre-challenge evaluation runs a selection of submitted and publicly available algorithms on a single thread with 1.8 s per customer, 20 runs per instance.

### 2.2 Why Records Are Hard to Improve

Before the Challenge we studied open instances of the XTW set, using their public solutions.

- In 66 open instances, no public solution can be improved by a single relocate (segments of 1 to 3), swap between two routes (segments of 1 to 2), 2-opt* or 2-opt move.
- Across 829 steps between successive public records with the same fleet (61 instances, history up to 28 December 2026), an improving change involves a median of 8 routes and about 170 customers; only 9% fit in two routes.

This suggests that improving a record usually requires coupled changes in several routes; it is not a proof. Figure 1 shows the spread of change sizes.

<<FIGURE3>>

## 3 Methodology

### 3.1 Base Techniques

We build on published techniques:

- **Ruin and recreate by string removal** [1]: strings of consecutive customers are removed from neighbouring routes and reinserted greedily, skipping positions at random ("blinks").
- **Ejection pool** [2]: a route is removed and its customers are reinserted one by one, ejecting others when needed.
- **Penalty-based repair** [3, 5]: capacity and time-window violations are allowed temporarily and then removed.
- **Granular neighbourhoods** [4]: local search only considers moves that involve a short list of neighbours per customer, ranked by distance plus waiting time and lateness.

We do not claim a new metaheuristic.

### 3.2 Main Framework

**Motivation.** The number of routes takes priority over distance, so the fleet is reduced first and the distance is optimised with the fleet obtained. Figure 2 shows the three phases and their planned time budget.

<<FIGURE>>

- **Construction.** Greedy insertion, followed by a granular variable neighbourhood descent.
- **Phase 1, fleet reduction.** Routes are removed one at a time. The phase ends at the capacity lower bound, at its time share, or after a long stretch without removing a route.
- **Phase 2, distance.** One long simulated annealing run, executed in short slices. In its colder part each slice ends with a descent and keeps its best solution.
- **Phase 3, reheats.** Shorter annealing runs from the best solution until the time limit.

Each phase starts from the best solution found so far. A share of 0.6 of the time limit (on the virtual clock) is planned for Phases 1 and 2, and 0.52 of that share for Phase 1.

### 3.3 Fleet Reduction

One route is chosen and dissolved, taking into account how easily its customers fit elsewhere, the overlap with other routes, the route's time slack (its free capacity when capacity is tight) and previous failures. Its customers enter an ejection pool that the search tries to empty. Each customer keeps a counter of the search steps in which it was left out; the counters are halved after each distance burst.

- **Ruin and recreate**, seeded at a pool customer in about half of the iterations, including a ruin of several routes that overlap in space and time.
- **Insertion with ejection:** an absent customer is inserted and a short segment of others, whose counters add up to less than its own, is ejected. When capacity is tight and at most eight customers are absent, some steps may instead eject, from the same route, one customer away from the insertion point or two that are not consecutive, under the same counter rule. Each ejected customer is reinserted at once if a feasible position is found among its neighbours; the rest join the pool.
- **Ejection chains** of depth up to three, and one-step and two-step squeeze moves.
- **Capacity-freeing exchanges** when capacity is tight.
- **Penalty tabu search** with adaptive penalties for capacity and time-window violations (time-warp). It places absent customers by allowing temporary violations and then removing them, and is used when a route removal leaves few customers and when capacity is tight.
- **Distance bursts** when the search stalls with a large pool.

Acceptance favours fewer absent customers, weighted by their counters. When capacity is loose and more than n steps (n = number of customers) have passed since the current route was dissolved, distance is also priced into the acceptance rule.

### 3.4 Capacity Packing

**Motivation.** Near the capacity bound, the free capacity is spread in small pieces over many routes, so no absent customer fits although the total slack is sufficient.

A separate annealing walk exchanges segments of up to two customers between feasible routes and minimises a function of the route slacks that is a square root up to a cap c (twice the largest absent demand, but at least 4 and at most 1.5 times the average demand) and repeats at each multiple of c, so two gaps of size c count the same as one of size 2c, plus terms for the absent demand and the distance. It also places absent customers into the gaps, or swaps them for customers on the routes, preferably lighter ones. This term favours gathering small gaps into gaps of size up to c (Figure 3).

<<FIGURE2>>

### 3.5 Distance Optimisation

Each iteration applies ruin and recreate [1]. The insertion order is drawn among several criteria (random, demand, farthest or nearest to the depot, time-window start, end and width). A candidate is accepted by a simulated annealing threshold, with geometric cooling.

Promising candidates receive a local search restricted to nearby customers: relocate, swap, CROSS exchange, 2-opt* and intra-route 2-opt (the full descent adds intra-route relocate). The colder part of the schedule also applies a descent with distance-improving ejection chains. Iterations are abandoned early when the partial cost already exceeds the acceptance threshold plus a margin left for the local search, or when more than one customer cannot be inserted.

### 3.6 Reproducibility Under a Time Limit

Every time-based search decision reads a virtual clock that advances with counted work (a nominal cost per counted operation, fitted on a reference machine), never with real time. The real clock can only stop the run. Therefore, for a fixed instance, time limit and seed, a given executable with the same math library follows the same search trajectory until the real clock stops it; a slower machine stops earlier on that trajectory. The last solution printed depends on when that happens, so it may differ between runs. A different compiler, math library or floating-point options may produce a different trajectory. If the virtual clock advances at less than about 0.6 of real time, Phase 2 is interrupted before cooling completes.

### 3.7 Main Parameters

Table 1 lists the values used.

**Table 1:** Main parameters.

| Parameter | Value |
| Neighbour list size, including the customer itself | 80 |
| Predecessor / successor list size | 36 / 36 |
| Neighbours scanned by the inner local search | 8 (4 for swap and CROSS) |
| Blink probability (Phase 1 / Phase 2) | 0.005 / 0.01 |
| Ruin: average customers, maximum string (Phase 1) | 14, 28 |
| Ruin: average customers, maximum string (Phase 2) | 10, 10 (18, 7 in 10% of iterations) |
| Maximum ejection chain depth | 3 |
| Initial temperature of Phase 2 | 1.75 × average edge length, within [55, 95] |
| Final temperature of Phase 2 | 4 |
| Reheat start temperature | 0.25 × initial temperature |
| Planned virtual length of each reheat | 0.1 × time limit |

### 3.8 Implementation and Execution Interface

The solver is one C++17 source file that uses compact node records and per-route arrays, a journal that makes commit and rollback proportional to the number of modified elements, exact integer distances and AVX2 instructions (the build targets `x86-64-v3`).

- Build: `./build.sh`. Linux x86-64 with g++ and a CPU supporting x86-64-v3 (AVX2, FMA, BMI2).
- Run: `./solver instance.vrp seconds seed`.
- Solutions are written to standard output in CVRPLib format at the end of Phase 1 and of Phase 2, if reached, and when the run stops. Logs go to standard error.
- The solver stops before the limit and prints its best solution on `SIGTERM`.

Automated tests on one 251-customer subproblem taken from XTW-n957, with short time limits, check that the solutions printed before the final one are identical at half speed, that one thread is used, that the time limit is respected and that printed solutions are feasible.

## 4 Computational Experiments

The solver runs on a single thread of a general-purpose x86-64 CPU. No GPU is used.

**Setup.** Five XLTW-Test instances, one run each (seed 1), with 1.8 s per customer of time limit (31 to 37 minutes). Runs used an Intel Core i5-10400F, one process per physical core. All printed solutions were checked by an independent verifier. Table 2 reports the construction, the end of Phase 1 and the final solution; LB is the capacity lower bound on the number of routes. We also ran XLTW-Test-n1281 once with the same settings (154 routes, distance 137283; capacity lower bound 90). We had reserved that instance as an internal holdout, so it is not included in Table 2 or Figure 4.

**Table 2:** Preliminary results (routes / distance).

| Instance | LB | Construction | After Phase 1 | Final |
| XLTW-Test-n1048 | 1 | 28 / 68807 | 7 / 58567 | 7 / 57910 |
| XLTW-Test-n1094 | 92 | 110 / 90654 | 92 / 96709 | 92 / 77782 |
| XLTW-Test-n1141 | 33 | 77 / 76914 | 44 / 57084 | 44 / 56259 |
| XLTW-Test-n1188 | 32 | 64 / 93209 | 33 / 83114 | 33 / 78808 |
| XLTW-Test-n1234 | 1 | 66 / 122894 | 34 / 83421 | 34 / 82180 |

<<FIGURE4>>

**Observations.** The fleet reaches the capacity bound on n1094 and stays one route above it on n1188. On the other instances the capacity bound is far from the fleet found, so it does not measure the remaining gap. Figure 4 shows that the share of time spent in Phase 1 varies widely across instances. After Phase 1, distance falls between 1.1% and 19.6%. On this processor the virtual clock advanced at 0.40 to 0.47 of real time, below the 0.6 threshold of Section 3.6: Phase 2 was interrupted before cooling completed and Phase 3 did not start. On n1048 and n1141 the run stopped before the colder part of Phase 2 (Section 3.5) began. These figures therefore do not show the result of the full planned schedule. The capacity-packing step (Section 3.4) was not triggered in any of these five runs (checked by repeating them with a log line added to it; the repeated runs gave the same fleets and Phase 1 solutions, and final distances equal or up to 0.5% higher, after fewer iterations before the real clock stopped them), so these results do not measure its effect. With five instances and one seed, they are not a statistical evaluation.

## 5 Third-Party Components and Acknowledgments

- **Libraries:** only the C++ standard library and x86 intrinsics are used.
- **Algorithmic ideas:** the published techniques the solver builds on are described in [1]–[5].
- **PyVRP** (https://github.com/PyVRP/PyVRP): used only as an external baseline during analysis; it is not part of the solver.
- **Instances:** CVRPLib.
- **AI coding agents:** the solver was developed with large language model coding agents (Anthropic Claude and Google Antigravity) under human direction. No language model runs inside the solver. The team is responsible for the code and the results.

The capacity-packing step, the virtual clock and the scheduling of the phases were implemented in this project. We do not claim they are new: deterministic work-based limits, such as Gurobi's work units, are common in optimisation solvers.

## References

[1] J. Christiaens and G. Vanden Berghe. Slack induction by string removals for vehicle routing problems. Transportation Science, 54(2):417–433, 2020.

[2] Y. Nagata and O. Bräysy. A powerful route minimization heuristic for the vehicle routing problem with time windows. Operations Research Letters, 37(5):333–338, 2009.

[3] Y. Nagata, O. Bräysy, and W. Dullaert. A penalty-based edge assembly memetic algorithm for the vehicle routing problem with time windows. Computers & Operations Research, 37(4):724–737, 2010.

[4] P. Toth and D. Vigo. The granular tabu search and its application to the vehicle-routing problem. INFORMS Journal on Computing, 15(4):333–346, 2003.

[5] T. Vidal, T. G. Crainic, M. Gendreau, and C. Prins. A hybrid genetic algorithm with adaptive diversity management for a large class of vehicle routing problems with time-windows. Computers & Operations Research, 40(1):475–489, 2013.

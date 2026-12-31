import json
import tempfile
import unittest
from pathlib import Path

from research.competition import compare_pace, export_results, prepare_bks


def summary(**changes):
    row = {
        "instance": "XLTW-Test-n1048", "seed": 7, "n": 1047,
        "limit_s": 1884.6, "solution_s": 1880.0, "ok": True,
        "routes": 8, "distance": 57416, "instance_sha256": "a" * 64,
    }
    row.update(changes)
    return {
        "schema_version": 1, "mode": "official",
        "provenance": {"binary_sha256": "b" * 64}, "rows": [row],
    }


class CompetitionSpreadsheet(unittest.TestCase):
    def test_collects_eligible_runs_only(self):
        rows, excluded = export_results.collect_rows([summary(), summary(seed=8, ok=False)])
        self.assertEqual(rows, [("XLTW-Test-n1048", 7, 1884.6, 8, 57416)])
        self.assertEqual(excluded, 1)

    def test_rejects_duplicate_and_mixed_binary(self):
        with self.assertRaisesRegex(ValueError, "duplicado"):
            export_results.collect_rows([summary(), summary()])
        changed = summary(seed=8)
        changed["provenance"]["binary_sha256"] = "c" * 64
        with self.assertRaisesRegex(ValueError, "binário"):
            export_results.collect_rows([summary(), changed])

    def test_rejects_late_or_smoke_run(self):
        with self.assertRaisesRegex(ValueError, "orçamento"):
            export_results.collect_rows([summary(solution_s=1884.61)])
        smoke = summary()
        smoke["mode"] = "smoke"
        with self.assertRaisesRegex(ValueError, "protocolo"):
            export_results.collect_rows([smoke])

    def test_rejects_wrong_customer_count_and_lossy_xlsx_seed(self):
        with self.assertRaisesRegex(ValueError, "orçamento"):
            export_results.collect_rows([summary(n=1, limit_s=1.8, solution_s=1.0)])
        with self.assertRaisesRegex(ValueError, "semente"):
            export_results.collect_rows([summary(seed=2**64-1)])


class PacingComparison(unittest.TestCase):
    def test_promotion_requires_reheating_and_preserved_fleet(self):
        control = self.campaign("0.6", 8, 10000, [])
        candidate = self.campaign("0.48", 8, 9980, [{"phase": "inicio_reaquece", "real_s": 1000}])
        self.assertTrue(compare_pace.compare(control, candidate)["passa"])
        candidate["rows"][0]["phases"][0]["real_s"] = 20000
        self.assertFalse(compare_pace.compare(control, candidate)["passa"])
        candidate["rows"][0]["phases"][0]["real_s"] = 1000
        candidate["rows"][0]["routes"] = 9
        self.assertFalse(compare_pace.compare(control, candidate)["passa"])

    @staticmethod
    def campaign(pace, routes, distance, phases):
        result = summary(routes=routes, distance=distance, phases=phases, cpu=2)
        row = result["rows"][0]
        result["rows"] = [
            row | {"instance": f"XLTW-Test-n{n}", "seed": seed, "limit_s": round(1.8 * (n - 1), 1)}
            for n in compare_pace.INSTANCES for seed in compare_pace.SEEDS
        ]
        result["cpu"] = "CPU do teste"
        result["provenance"].update({
            "source_sha256": "c" * 64, "compiler": "g++", "verifier_sha256": "d" * 64,
            "flags": ["-O3", f"-DPACE={pace}"],
        })
        return result


INSTANCE = """NAME : XLTW-n3
DIMENSION : 3
EDGE_WEIGHT_TYPE : EUC_2D
CAPACITY : 2
NODE_COORD_SECTION
1 0 0
2 3 0
3 0 4
DEMAND_SECTION
1 0
2 1
3 1
SERVICE_TIME_SECTION
1 0
2 0
3 0
TIME_WINDOW_SECTION
1 0 100
2 0 100
3 0 100
DEPOT_SECTION
1
-1
EOF
"""


class CompetitionQueue(unittest.TestCase):
    def test_keeps_best_lexicographic_candidate_and_recalculates_cost(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            instance = "XLTW-n3"
            (root / f"{instance}.vrp").write_text(INSTANCE)
            (root / "one.sol").write_text("Route #1: 1 2\nCost: 0\n")
            (root / "two.sol").write_text("Route #1: 1\nRoute #2: 2\nCost: 14\n")
            (root / "invalid.sol").write_text("Route #1: 1 1\nCost: 0\n")
            attempts = [{"instance": instance, "solution": name} for name in ("one.sol", "two.sol", "invalid.sol")]
            selected, counts = prepare_bks.prepare(root, {instance: {"routes": 2, "distance": 15}}, root, attempts)
            self.assertEqual(selected[0]["objective"], (1, 12))
            self.assertEqual(counts[instance]["viaveis"], 2)
            self.assertEqual(counts[instance]["melhoras"], 2)
            output = root / "queue"
            prepare_bks.write_queue(output, selected, counts)
            self.assertEqual((output / f"{instance}.sol").read_text(), "Route #1: 1 2\nCost: 12\n")
            manifest = json.loads((output / "queue.json").read_text())
            self.assertEqual(manifest["ready"][0]["source"], "one.sol")
            with self.assertRaisesRegex(ValueError, "duplicada"):
                prepare_bks.prepare(root, {instance: {"routes": 2, "distance": 15}}, root, [
                    attempts[0], {"instance": instance, "solution": "./one.sol"},
                ])

    def test_rejects_development_instances(self):
        instance = "XLTW-Test-n1048"
        with self.assertRaisesRegex(ValueError, "fora da tabela"):
            prepare_bks.prepare(
                Path("."), {instance: {"routes": 8, "distance": 100}},
                Path("."), [{"instance": instance, "solution": "test.sol"}],
            )


if __name__ == "__main__":
    unittest.main()

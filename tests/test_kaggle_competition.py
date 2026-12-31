import signal
import unittest

from research.kaggle_seq.criterio import SEMENTES, avaliar, limite_oficial, validar_medicao


class KaggleCompetitionTests(unittest.TestCase):
    def setUp(self):
        self.exited = {
            "viavel": True, "protocol_errors": 0, "codigo": 0, "limite_s": 10.0,
            "solution_s": 9.5, "segundos": 9.8, "capture_s": 9.85, "termination": "exited",
            "timed_out": False, "killed": False,
        }

    def test_budget_uses_customer_count(self):
        self.assertEqual(limite_oficial({"n": 1047}), 1884.6)

    def test_ordinary_finish_and_expected_sigterm_accept_only_timely_candidate(self):
        validar_medicao(self.exited, 10.0)
        validar_medicao(dict(self.exited, segundos=9.4), 10.0)  # Timely stdout drained after process exit.
        deadline = dict(self.exited, termination="deadline_sigterm", codigo=-signal.SIGTERM,
                        segundos=10.2, capture_s=10.2, timed_out=True)
        validar_medicao(deadline, 10.0)
        killed = dict(deadline, termination="deadline_sigkill", codigo=-signal.SIGKILL,
                      segundos=15.01, capture_s=15.02, killed=True)
        validar_medicao(killed, 10.0)
        for changes in (
            {"solution_s": 10.001}, {"codigo": 1}, {"segundos": 15.1},
            {"termination": "deadline_sigkill"}, {"timed_out": False},
        ):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                validar_medicao(dict(deadline, **changes), 10.0)

    def test_crash_overrun_corrupt_output_and_wrong_budget_reject_even_feasible_solution(self):
        for changes in (
            {"codigo": 1}, {"codigo": -signal.SIGTERM}, {"segundos": 10.1},
            {"protocol_errors": 1}, {"viavel": False}, {"limite_s": 9.0},
        ):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                validar_medicao(dict(self.exited, **changes), 10.0)

    def test_distance_comparison_uses_effective_fleet_control(self):
        dados = {}
        locais = {}
        for s in SEMENTES:
            dados[701, "antigo", s] = (5, 1000)
            dados[701, "sequencia", s] = (4, 1100)
            locais[701, s] = (5, 1000)
            dados[957, "antigo", s] = (7, 1000)
            dados[957, "sequencia", s] = (7, 1004)
            locais[957, s] = (6, 950)
        score = avaliar(dados, locais)
        self.assertEqual(score["instancias"][1]["controle_frota"], "Kaggle")
        self.assertEqual(score["instancias"][1]["delta_rotas"], 0)
        self.assertAlmostEqual(score["media_empatadas_pct"], 0.4)
        self.assertFalse(score["passou"])
        for s in SEMENTES:
            dados[957, "sequencia", s] = (7, 1002)
        self.assertTrue(avaliar(dados, locais)["passou"])


if __name__ == "__main__":
    unittest.main()

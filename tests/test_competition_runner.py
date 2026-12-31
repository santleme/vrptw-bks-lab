import io
import signal
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from research.report_runs.protocol import assess_stdout, measure_solver, physical_cpu_groups
from research.report_runs.run import public_inputs


INSTANCE = {
    "n": 2,
    "Q": 2,
    "xy": [(0, 0), (1, 0), (2, 0)],
    "q": [0, 1, 1],
    "s": [0, 0, 0],
    "tw": [(0, 100)] * 3,
}
VALID = b"Route #1: 1 2\nCost: 700\n"
INFEASIBLE = b"Route #1: 1 1\nCost: 2\n"
LATE = b"Route #1: 1\nRoute #2: 2\nCost: 6\n"


class CompetitionProtocol(unittest.TestCase):
    def test_keeps_last_feasible_completion_before_deadline(self):
        # Split the last timely block across reads and finish a feasible block after the deadline.
        chunks = (VALID[:-3], VALID[-3:] + INFEASIBLE, LATE + b"late message\n", b"Route #1:")
        offsets = [sum(map(len, chunks[:i])) for i in range(1, len(chunks) + 1)]
        choice, errors, _ = assess_stdout(
            io.BytesIO(b"".join(chunks)), INSTANCE, offsets, [0.1, 0.2, 1.01, 1.02], 1.0
        )
        self.assertEqual(choice, ([[1, 2]], 1, 4, 0.2))
        self.assertEqual(errors, 0)

    def test_rejects_logs_and_out_of_sequence_route_labels(self):
        output = VALID + b"log generico\nRoute #9: 1 2\nCost: invalid\n"
        choice, errors, _ = assess_stdout(io.BytesIO(output), INSTANCE, [len(output)], [0.2], 1.0)
        self.assertIsNotNone(choice)
        self.assertEqual(errors, 3)

    def run_script(self, script, *, limit=0.4, grace=0.1):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            result = measure_solver(
                [sys.executable, "-c", script], INSTANCE, limit, out / "stdout", out / "stderr", grace_s=grace
            )
            self.assertTrue((out / "stdout").is_file())
            self.assertTrue((out / "stderr").is_file())
            return result

    def test_ignores_grace_period_solution(self):
        script = (
            "import signal, time\n"
            f"def finish(*args):\n print({LATE.decode()!r}, flush=True)\n raise SystemExit(0)\n"
            "signal.signal(signal.SIGTERM, finish)\n"
            f"print({VALID.decode()!r}, flush=True)\n"
            "time.sleep(10)\n"
        )
        result = self.run_script(script, grace=0.5)
        self.assertTrue(result["ok"])
        self.assertTrue(result["timed_out"])
        self.assertEqual(result["termination"], "deadline_sigterm")
        self.assertEqual(result["routes"], 1)

    def test_kills_process_that_ignores_sigterm_but_retains_timely_checkpoint(self):
        prefix = "import signal, time\nsignal.signal(signal.SIGTERM, signal.SIG_IGN)\n"
        result = self.run_script(prefix + f"print({VALID.decode()!r}, flush=True)\ntime.sleep(10)\n")
        self.assertTrue(result["ok"])
        self.assertTrue(result["killed"])
        self.assertEqual(result["termination"], "deadline_sigkill")
        self.assertEqual(result["returncode"], -signal.SIGKILL)
        self.assertFalse(self.run_script(prefix + "time.sleep(10)\n")["ok"])

    def test_unknown_topology_uses_one_cpu_group(self):
        with patch("os.sched_getaffinity", return_value={2, 3}), patch.object(Path, "read_text", side_effect=OSError):
            self.assertEqual(physical_cpu_groups(), [[2, 3]])


class PublicInputSelection(unittest.TestCase):
    def test_rejects_reserved_name_without_opening_input(self):
        with tempfile.TemporaryDirectory() as directory, self.assertRaisesRegex(ValueError, "indisponível"):
            list(public_inputs(Path(directory), ["XLTW-Test-n1281"]))

    def test_checks_ordinary_public_instance(self):
        with tempfile.TemporaryDirectory() as directory:
            data = Path(directory)
            path = data / "XLTW-Test-n1048.vrp"
            path.touch()
            self.assertEqual(list(public_inputs(data, ["XLTW-Test-n1048"])), [("XLTW-Test-n1048", 1048, path)])


if __name__ == "__main__":
    unittest.main()

"""Regras da CVRPLib que o solver sequencial precisa cumprir (offline, ~55 s)."""
import os
import re
import selectors
import shutil
import signal
import subprocess
import tempfile
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from harness import verify

ROOT = Path(__file__).resolve().parent.parent
INSTANCE = ROOT / "research/cases/XTW-n957-s0-0.vrp"  # a fase de frota itera e trava aqui


def blocks(text):
    """Soluções impressas, na ordem."""
    out, cur = [], []
    for line in text.splitlines():
        cur.append(line)
        if line.startswith("Cost: "):
            out.append(cur)
            cur = []
    return out, cur


@unittest.skipIf(shutil.which("g++") is None, "g++ indisponivel")
class ChampionSeq(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.binary = Path(cls.tmp.name) / "solver"
        subprocess.run(["bash", str(ROOT / "build.sh")], check=True, timeout=300,
                       env={**os.environ, "OUT": str(cls.binary)})

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def cmd(self, seconds, seed):
        return [str(self.binary), str(INSTANCE), str(seconds), str(seed)]

    def assertValid(self, block, instance=INSTANCE):
        inst = verify.read_instance(instance)
        ok, routes, dist, why = verify.check(inst, verify.parse_solutions("\n".join(block)))
        self.assertTrue(ok, why)
        self.assertEqual(block[-1], f"Cost: {dist}")
        return routes, dist

    def test_long_ruin_ignores_stale_ejection_buffer(self):
        exe = Path(self.tmp.name) / "long_ruin"
        source = ROOT / "tests/solver/champion_seq_long_ruin.cpp"
        subprocess.run(
            ["g++", "-O1", "-std=c++17", "-D_GLIBCXX_ASSERTIONS", str(source), "-o", str(exe)],
            check=True, timeout=120,
        )
        subprocess.run([str(exe)], check=True, timeout=5)

    def test_same_trajectory_at_half_speed(self):
        core = min(os.sched_getaffinity(0))

        def run(seed):
            return subprocess.run(["taskset", "-c", str(core), *self.cmd(8, seed)], check=True,
                                  capture_output=True, text=True, timeout=30).stdout

        with ThreadPoolExecutor(2) as pool:  # dois processos no mesmo núcleo
            slow = list(pool.map(run, [5, 5]))
        fast = run(5)
        full, rest = blocks(fast)
        self.assertEqual(rest, [])
        self.assertGreaterEqual(len(full), 2)
        for text in slow:
            part, rest = blocks(text)
            self.assertEqual(rest, [])
            self.assertGreaterEqual(len(part), 2)
            # a última depende de quando o relógio parou; as anteriores têm de ser idênticas
            self.assertEqual(part[:-1], full[:len(part) - 1])
        scores = [self.assertValid(block) for block in full]
        self.assertEqual(scores, sorted(set(scores), reverse=True))
        self.assertNotEqual(blocks(run(6))[0][0], full[0])

    def test_respects_limit_and_single_thread(self):
        t = time.monotonic()
        p = subprocess.Popen(self.cmd(4, 1), stdout=subprocess.PIPE, text=True)
        time.sleep(1.5)
        self.assertEqual(len(os.listdir(f"/proc/{p.pid}/task")), 1)
        out = p.communicate(timeout=20)[0]
        self.assertLess(time.monotonic() - t, 4)
        self.assertEqual(p.returncode, 0)
        self.assertValid(blocks(out)[0][-1])

    def test_sigterm_prints_solution(self):
        p = subprocess.Popen(self.cmd(600, 1), stdout=subprocess.PIPE, text=True)
        time.sleep(2)
        p.send_signal(signal.SIGTERM)
        out = p.communicate(timeout=5)[0]
        self.assertValid(blocks(out)[0][-1])

    def test_large_instance_prints_before_sigterm(self):
        path = Path(self.tmp.name) / "competition_scale.vrp"
        n = 10000
        # Every customer has the same zero-width window and positive service time.
        # Construction is feasible, but fleet search cannot combine their routes.
        lines = [
            "NAME: competition_scale", "TYPE: VRPTW", f"DIMENSION: {n + 1}",
            f"CAPACITY: {n}", "EDGE_WEIGHT_TYPE: EUC_2D", "NODE_COORD_SECTION",
            "1 0 0",
        ]
        lines.extend(f"{c} 1 0" for c in range(2, n + 2))
        for name, depot, customer in (
            ("DEMAND_SECTION", "0", "1"),
            ("SERVICE_TIME_SECTION", "0", "1"),
            ("TIME_WINDOW_SECTION", "0 100", "1 1"),
        ):
            lines.extend((name, f"1 {depot}"))
            lines.extend(f"{c} {customer}" for c in range(2, n + 2))
        lines.extend(("DEPOT_SECTION", "1", "-1", "EOF"))
        path.write_text("\n".join(lines) + "\n")

        with subprocess.Popen(
            [str(self.binary), str(path), "600", "7"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
        ) as proc, selectors.DefaultSelector() as sel:
            try:
                sel.register(proc.stdout, selectors.EVENT_READ)
                deadline = time.monotonic() + 30
                output = bytearray()
                while not re.search(rb"\nCost: [0-9]+\n", output):
                    self.assertTrue(sel.select(max(0, deadline - time.monotonic())),
                                    "solver must publish before fleet search finishes")
                    chunk = os.read(proc.stdout.fileno(), 65536)
                    self.assertTrue(chunk, "solver exited without a complete checkpoint")
                    output.extend(chunk)
                proc.send_signal(signal.SIGTERM)
                rest, _ = proc.communicate(timeout=5)
                self.assertEqual(proc.returncode, 0)
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=5)

        first, _ = blocks(output.decode())
        self.assertEqual(len(first[0]), n + 1)
        self.assertValid(first[0], path)
        checkpoints, partial = blocks((output + rest).decode())
        self.assertEqual(partial, [])
        self.assertValid(checkpoints[-1], path)

    def test_telemetry_does_not_change_search(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe, tel = Path(tmp) / "diag", Path(tmp) / "tel.jsonl"
            subprocess.run(["g++", "-O3", "-march=x86-64-v3", "-std=c++17", "-DFLEET_DIAG",
                            str(ROOT / "workspace/exp/champion_seq.cpp"), "-o", str(exe)], check=True, timeout=300)
            plain = subprocess.run(self.cmd(8, 5), capture_output=True, text=True, check=True, timeout=30).stdout
            diag = subprocess.run([str(exe), *self.cmd(8, 5)[1:]], capture_output=True, text=True, check=True,
                                  timeout=30, env={**os.environ, "TEL_OUT": str(tel)}).stdout
            self.assertGreaterEqual(len(blocks(plain)[0]), 2)
            self.assertEqual(blocks(plain)[0][:2], blocks(diag)[0][:2])
            self.assertIn('"tipo":"janela"', tel.read_text())

    def test_requires_exactly_three_arguments(self):
        self.assertEqual(subprocess.run([str(self.binary), str(INSTANCE), "1"],
                                        capture_output=True).returncode, 2)


if __name__ == "__main__":
    unittest.main()

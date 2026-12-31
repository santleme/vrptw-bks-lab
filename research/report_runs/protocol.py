"""Observe CVRPLib solver output within the externally enforced time limit."""

from bisect import bisect_left
import math
import os
from pathlib import Path
import re
from selectors import DefaultSelector, EVENT_READ
import signal
import subprocess
import time

try:
    from harness.verify import check
except ModuleNotFoundError as exc:
    # The standalone competition worker ships verify.py beside this file.
    if exc.name not in ("harness", "harness.verify"):
        raise
    from verify import check


ROUTE = re.compile(rb"Route[ \t]+#([1-9][0-9]*):[ \t]+([0-9]+(?:[ \t]+[0-9]+)*)")
COST = re.compile(rb"Cost:[ \t]+[0-9]+")
POLL_S = 0.05


def physical_cpu_groups():
    cpus = sorted(os.sched_getaffinity(0))
    groups = {}
    for cpu in cpus:
        path = Path(f"/sys/devices/system/cpu/cpu{cpu}/topology/thread_siblings_list")
        try:
            siblings = path.read_text().strip()
        except OSError:
            return [cpus]
        if not siblings:
            return [cpus]
        groups.setdefault(siblings, []).append(cpu)
    return list(groups.values())


def assess_stdout(stream, instance, offsets, observed_s, limit_s):
    """Use the last feasible block whose Cost line was observed before the deadline."""
    routes = []
    selected = None
    protocol_errors = 0
    reason = "nenhuma solução completa antes do limite"
    stream.seek(0)
    while line := stream.readline():
        if not line.endswith(b"\n"):
            break  # A killed process can leave behind half of a line.
        when = observed_s[bisect_left(offsets, stream.tell())]
        if when > limit_s:
            break
        line = line.strip()
        if not line:
            continue
        try:
            route = ROUTE.fullmatch(line)
            if route:
                index = int(route[1])
                if index == 1:
                    routes = []
                if index == len(routes) + 1:
                    routes.append(list(map(int, route[2].split())))
                    continue
            elif COST.fullmatch(line) and routes:
                ok, count, distance, reason = check(instance, routes)
                if ok:
                    selected = (routes, count, distance, when)
                routes = []
                continue
        except ValueError:  # Includes Python's length limit for integers.
            pass
        protocol_errors += 1
        routes = []
    return selected, protocol_errors, reason


def signal_group(process, signum):
    try:
        os.killpg(process.pid, signum)
    except ProcessLookupError:
        pass


def admissible_exit(termination, returncode, timed_out, killed):
    """Independent deadline enforcement preserves an earlier valid checkpoint."""
    if type(returncode) is not int or type(timed_out) is not bool or type(killed) is not bool:
        return False
    if termination == "exited":
        return returncode == 0 and not timed_out and not killed
    if termination == "deadline_sigterm":
        return returncode in (0, -signal.SIGTERM) and timed_out and not killed
    if termination == "deadline_sigkill":
        return returncode in (0, -signal.SIGTERM, -signal.SIGKILL) and timed_out and killed
    return False


def capture(process, stream, start, limit_s, grace_s):
    """Drain stdout without blocking, keeping receive time by captured byte offset."""
    offsets, observed_s = [], []
    sent_term = killed = False
    exited_at = None
    hard_limit = limit_s + grace_s
    with DefaultSelector() as selector:
        selector.register(process.stdout, EVENT_READ)
        while True:
            elapsed = time.monotonic() - start
            code = process.poll()
            if code is not None and exited_at is None:
                exited_at = elapsed
            if not selector.get_map() and code is not None:
                break
            if elapsed >= hard_limit:
                # Also clean up descendants, if any still own a pipe after the solver exits.
                signal_group(process, signal.SIGKILL)
                killed = True
                break
            if elapsed >= limit_s and not sent_term:
                signal_group(process, signal.SIGTERM)
                sent_term = True
            next_deadline = hard_limit if sent_term else limit_s
            for key, _ in selector.select(min(POLL_S, max(0.0, next_deadline - elapsed))):
                chunk = os.read(key.fd, 65536)
                when = time.monotonic() - start
                if not chunk:
                    selector.unregister(key.fileobj)
                    continue
                stream.write(chunk)
                offsets.append(stream.tell())
                observed_s.append(when)
    return offsets, observed_s, sent_term, killed, exited_at


def measure_solver(command, instance, limit_s, stdout_path, stderr_path, *, grace_s=5.0):
    """Capture a single process's output, send TERM at its deadline, and check results."""
    if not math.isfinite(limit_s) or limit_s <= 0 or not math.isfinite(grace_s) or grace_s <= 0:
        raise ValueError("limite e tolerância precisam ser positivos e finitos")
    # These are opened by the supervisor, so selection reads its own capture descriptor.
    with open(stdout_path, "x+b") as stdout, open(stderr_path, "xb") as stderr:
        start = time.monotonic()
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=stderr, start_new_session=True)
        try:
            offsets, observed, sent_term, killed, exited_at = capture(
                process, stdout, start, limit_s, grace_s
            )
            returncode = process.wait(timeout=1)
            capture_s = time.monotonic() - start
            real_s = exited_at if exited_at is not None else capture_s
        except BaseException:
            signal_group(process, signal.SIGKILL)
            process.wait(timeout=1)
            raise
        finally:
            process.stdout.close()
        selected, errors, reason = assess_stdout(stdout, instance, offsets, observed, limit_s)

    if killed:
        termination = "deadline_sigkill"
    elif sent_term and returncode in (0, -signal.SIGTERM):
        termination = "deadline_sigterm"
    elif returncode == 0:
        termination = "exited"
    else:
        termination = "failed"

    solution = None
    count = distance = solution_s = None
    if selected:
        routes, count, distance, solution_s = selected
        solution = "".join(
            f"Route #{i}: {' '.join(map(str, route))}\n" for i, route in enumerate(routes, 1)
        ) + f"Cost: {distance}\n"
        reason = "ok"
    if errors:
        reason = f"formato de saída inválido ({errors} linhas)"
    timed_out = sent_term or killed
    if not admissible_exit(termination, returncode, timed_out, killed):
        reason = termination
    return {
        "ok": reason == "ok",
        "routes": count,
        "distance": distance,
        "solution_s": solution_s,
        "solution": solution,
        "why": reason,
        "real_s": real_s,
        "capture_s": capture_s,
        "returncode": returncode,
        "protocol_errors": errors,
        "timed_out": timed_out,
        "killed": killed,
        "termination": termination,
    }

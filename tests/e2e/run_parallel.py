#!/usr/bin/env python3
"""Parallel e2e runner — splits test modules across worker processes.

The suite is wait-bound (PTY round-trips, fixed sleeps, startup polls), not
CPU-bound: a serial `unittest discover` run leaves the machine idle for
~3 minutes. Each session in harness.py is fully isolated (own TemporaryDirectory
work_dir, own HOME/XDG_CONFIG_HOME/XDG_STATE_HOME, own PTY, own --dump-state
path), so test MODULES run safely in parallel processes.

Usage (repo root):
    python3 tests/e2e/run_parallel.py [--jobs N]

Env override: E2E_JOBS. Default: min(cpu_count*5, 80) — the suite is
wait-bound, so oversubscription pays (see commit notes: 55w=14.5s vs
16w=23.3s on 16 cores, 3x green).
Exit code: 0 iff every module passed. Serial fallback: `make test-serial`.
"""

import argparse
import os
import re
import subprocess
import sys
import time

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
E2E_DIR = os.path.join(REPO_ROOT, "tests", "e2e")
WORKER_TIMEOUT = 900  # generous per-worker wall clock; serial suite is ~180 s total


def discover_modules():
    return sorted(
        f[:-3] for f in os.listdir(E2E_DIR)
        if f.startswith("test_") and f.endswith(".py")
    )


def summarize(worker_output):
    """Return (ran_count, ok: bool, failure_tail)."""
    ran = 0
    m = re.search(r"^Ran (\d+) tests?", worker_output, re.M)
    if m:
        ran = int(m.group(1))
    ok = re.search(r"^OK$", worker_output, re.M) is not None
    tail = worker_output[-4000:] if not ok else ""
    return ran, ok, tail


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--jobs", type=int, default=int(os.environ.get("E2E_JOBS", "0")))
    args = ap.parse_args()

    modules = discover_modules()
    # Wait-bound suite (~1-2 cores of CPU total): oversubscribe 5x cores,
    # capped at 80 (measured: 16w=23.3s, 32w=20.1s, 55w=14.5s on a 16-core
    # box, 3x green at the cap). Override down with E2E_JOBS if a machine
    # shows contention flakes.
    jobs = args.jobs or min((os.cpu_count() or 4) * 5, 80)
    jobs = max(1, min(jobs, len(modules)))

    # Round-robin split: each worker gets a spread of module names so one
    # slow module cannot pile up on a single worker.
    buckets = [[] for _ in range(jobs)]
    for i, mod in enumerate(modules):
        buckets[i % jobs].append(mod)

    print(f"e2e: {len(modules)} modules on {jobs} parallel workers "
          f"(serial baseline ~180 s; wait-bound suite)", flush=True)
    t0 = time.monotonic()

    env = dict(os.environ)
    env["PYTHONPATH"] = E2E_DIR + os.pathsep + env.get("PYTHONPATH", "")
    env["PYTHONDONTWRITEBYTECODE"] = "1"

    procs = []
    for bucket in buckets:
        if not bucket:
            continue
        procs.append((bucket, subprocess.Popen(
            [sys.executable, "-m", "unittest", "-v"] + bucket,
            cwd=REPO_ROOT, env=env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )))

    total_ran, failures = 0, []
    for bucket, proc in procs:
        try:
            out, _ = proc.communicate(timeout=WORKER_TIMEOUT)
        except subprocess.TimeoutExpired:
            proc.kill()
            out, _ = proc.communicate()
            failures.append((bucket, "WORKER TIMEOUT", out[-2000:]))
            continue
        ran, ok, tail = summarize(out)
        total_ran += ran
        if not ok:
            failures.append((bucket, f"exit={proc.returncode}", tail))
        status = "PASS" if ok else "FAIL"
        print(f"  [{status}] {ran:3d} tests — {', '.join(bucket)}", flush=True)

    elapsed = time.monotonic() - t0
    print(f"e2e: Ran {total_ran} tests in {elapsed:.1f}s "
          f"({jobs} workers)", flush=True)

    if failures:
        print(f"\n=== {len(failures)} WORKER(S) FAILED ===", flush=True)
        for bucket, why, tail in failures:
            print(f"\n--- {', '.join(bucket)} ({why}) ---\n{tail}", flush=True)
        return 1

    if total_ran == 0:
        print("e2e: no tests ran — harness broken?", flush=True)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

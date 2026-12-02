#!/usr/bin/env python3
"""Process-kill crash test.

Runs `fundledger run` repeatedly with FL_CRASH_AT=<random n>, which makes the
n-th fault point call _Exit(9) — inside an intake transaction or in the middle
of a daily cycle — until a run completes. Then requires:
  * the exported NAVs and orders to be byte-identical to an uninterrupted run;
  * the SQL reconciliation report to be clean.
"""
import argparse
import os
import random
import subprocess
import sys
import tempfile


def sh(args, env=None):
    return subprocess.run(args, env=env, capture_output=True, text=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", required=True)
    ap.add_argument("--kills", type=int, default=50)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--end", default="2025-12-31")
    ap.add_argument("--orders-per-day", default="6")
    ap.add_argument("--max-gap", type=int, default=60)
    a = ap.parse_args()
    exe = os.path.join(a.build, "fundledger")
    here = os.path.dirname(os.path.abspath(__file__))
    rng = random.Random(a.seed)
    with tempfile.TemporaryDirectory() as w:
        sc = os.path.join(w, "sc")
        sh([sys.executable, os.path.join(here, "gen_scenario.py"), "--out", sc, "--seed", str(a.seed), "--end", a.end,
            "--orders-per-day", a.orders_per_day])
        clean = os.path.join(w, "clean.db")
        sh([exe, "init", "--db", clean, "--scenario", sc])
        r = sh([exe, "run", "--db", clean, "--scenario", sc])
        assert r.returncode == 0, r.stderr
        sh([exe, "export", "--db", clean, "--out", os.path.join(w, "clean_out")])

        db = os.path.join(w, "crash.db")
        sh([exe, "init", "--db", db, "--scenario", sc])
        kills, runs, where = 0, 0, {}
        while True:
            runs += 1
            env = dict(os.environ)
            if kills < a.kills:
                env["FL_CRASH_AT"] = str(rng.randint(1, a.max_gap))
            r = sh([exe, "run", "--db", db, "--scenario", sc], env)
            if r.returncode == 0:
                break
            if r.returncode == 9 or r.returncode == -9 or "fault: crashing" in r.stderr:
                kills += 1
                point = r.stderr.split("(")[-1].split(")")[0] if "(" in r.stderr else "?"
                where[point] = where.get(point, 0) + 1
                continue
            print("unexpected failure:", r.returncode, r.stderr)
            sys.exit(1)
        sh([exe, "export", "--db", db, "--out", os.path.join(w, "crash_out")])
        same = all(open(os.path.join(w, "clean_out", f)).read() == open(os.path.join(w, "crash_out", f)).read()
                   for f in ("navs.csv", "orders.csv"))
        rec = sh([exe, "recon", "--db", db])
        print(f"{kills} kill -9 equivalents over {runs} runs; killed at: " +
              ", ".join(f"{k} x{v}" for k, v in sorted(where.items())))
        print(f"results identical to uninterrupted run: {same}; recon clean: {rec.returncode == 0}")
        sys.exit(0 if same and rec.returncode == 0 else 1)


if __name__ == "__main__":
    main()

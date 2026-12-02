#!/usr/bin/env python3
"""Plant one realistic fund-accounting bug at a time and check the test suite
catches it. Detectors: the unit/property/crash/concurrency tests (fl_tests)
and the reference-model diff (check_reference.sh).

usage: tools/mutants.py --sqlite-include DIR --sqlite-lib FILE [--only N]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile

MUTANTS = [
    ("cut-off is inclusive: an order at exactly 12:00:00 deals today",
     "src/fund/fund.hpp", "received.seconds_of_day() >= cutoff_secs", "received.seconds_of_day() > cutoff_secs"),
    ("fee accrues one day per NAV, ignoring weekends and holidays",
     "src/accounting/accounting.cpp", "const int days = d - prev_nav_date;", "const int days = 1;"),
    ("subscription units rounded half-up instead of down (fund over-issues)",
     "src/core/money.hpp", "return Units{div_round(i128(amount.cents) * 1'000'000, nav.raw, Round::Floor)};",
     "return Units{div_round(i128(amount.cents) * 1'000'000, nav.raw, Round::HalfUp)};"),
    ("redemption proceeds truncated instead of rounded",
     "src/core/money.hpp", "return Money{div_round(i128(u.raw) * nav.raw, 1'000'000, Round::HalfUp)};",
     "return Money{div_round(i128(u.raw) * nav.raw, 1'000'000, Round::Floor)};"),
    ("NAV per unit truncated instead of rounded",
     "src/core/money.hpp", "return Price{div_round(i128(net_assets.cents) * 1'000'000, outstanding.raw, Round::HalfUp)};",
     "return Price{div_round(i128(net_assets.cents) * 1'000'000, outstanding.raw, Round::Floor)};"),
    ("last class gets its rounded share, not the remainder (pennies leak)",
     "src/accounting/accounting.cpp", ": gain - given;", ": pro_rata(gain, w[i].second, wsum);"),
    ("gain/loss split equally between classes instead of by net assets",
     "src/accounting/accounting.cpp", "if (na.cents > 0) { w.push_back({c, na}); wsum += na; }",
     "if (na.cents > 0) { w.push_back({c, Money{1}}); wsum += Money{1}; }"),
    ("settlement at T+1 instead of T+settle_lag",
     "src/fund/fund.hpp", "return calendar.add_business(dealing, settle_lag);", "return calendar.add_business(dealing, 1);"),
    ("redemption check ignores units already promised to pending redemptions",
     "src/ta/domain.hpp", "- (p == pending_red.end() ? Units{} : p->second);", "- Units{};"),
    ("trade booked at qty x price instead of the change in position value",
     "src/accounting/accounting.cpp", "Money cost = market_value(before + qty, p) - market_value(before, p);",
     "Money cost = market_value(qty, p);"),
    ("management fees never paid out of cash",
     "src/accounting/accounting.cpp", "if (y1 == y2 && m1 == m2) return;", "return;"),
    ("intake drops the closed-date guard (late orders aimed at a struck NAV)",
     "src/app/fund_service.cpp", "if (opt_.closed_guard && closed_through_", "if (false && closed_through_"),
]


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sqlite-include", default="")
    ap.add_argument("--sqlite-lib", default="")
    ap.add_argument("--only", type=int, default=0)
    ap.add_argument("--seeds", default="25")
    a = ap.parse_args()
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    cm = ["-DCMAKE_BUILD_TYPE=Release"]
    if a.sqlite_include:
        cm += [f"-DSQLite3_INCLUDE_DIR={a.sqlite_include}", f"-DSQLite3_LIBRARY={a.sqlite_lib}"]
    caught = 0
    todo = [(i, m) for i, m in enumerate(MUTANTS, 1) if not a.only or a.only == i]
    for i, (desc, path, old, new) in todo:
        with tempfile.TemporaryDirectory() as w:
            src = os.path.join(w, "src")
            shutil.copytree(root, src, ignore=shutil.ignore_patterns(".git", "build*", "results"))
            f = os.path.join(src, path)
            text = open(f).read()
            assert text.count(old) == 1, f"mutant {i}: pattern not found exactly once in {path}"
            open(f, "w").write(text.replace(old, new))
            b = os.path.join(w, "build")
            r = run(["cmake", "-S", src, "-B", b] + cm)
            assert r.returncode == 0, r.stderr
            r = run(["cmake", "--build", b, "-j2", "--target", "fl_tests", "fundledger"])
            if r.returncode != 0:
                print(f"[BUILD FAIL] {desc}\n{r.stderr[-2000:]}")
                continue
            by = []
            r = run([os.path.join(b, "fl_tests"), a.seeds], timeout=1800)
            if r.returncode != 0:
                by.append("tests")
            r = run(["bash", os.path.join(src, "tools", "check_reference.sh"), b, "1"], timeout=1800)
            if r.returncode != 0:
                by.append("reference diff")
            ok = bool(by)
            caught += ok
            print(f"[{'CAUGHT' if ok else 'MISSED'}] {i:2d}. {desc}" + (f"  <- {', '.join(by)}" if by else ""), flush=True)
    print(f"mutants caught: {caught}/{len(todo)}")
    sys.exit(0 if caught == len(todo) else 1)


if __name__ == "__main__":
    main()

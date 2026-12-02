#!/usr/bin/env python3
"""Generate a deterministic fund scenario (CSV files) for fundledger and the
reference model.

Includes the cases that break naive implementations: orders at exactly the
cut-off and one second before it, weekend and holiday orders, redemptions that
exceed the holding, unknown share classes, zero quantities, and retried
(duplicate) client order ids.
"""
import argparse
import datetime as dt
import math
import os
import random
from decimal import Decimal, ROUND_HALF_UP

HOLIDAYS = ["2025-01-01", "2025-04-18", "2025-04-21", "2025-05-05", "2025-08-25", "2025-12-25", "2025-12-26"]
SECURITIES = {"EQ_GLOBAL": (Decimal("85.2500"), 0.0003, 0.011),
              "EQ_EUROPE": (Decimal("42.1000"), 0.0002, 0.013),
              "BOND_AGG": (Decimal("101.7300"), 0.0001, 0.003)}
CLASSES = [("A", "Retail Accumulation", 10000, "10.0000"),
           ("I", "Institutional", 5000, "100.0000")]


def business_days(start, end, holidays):
    d = start
    while d <= end:
        if d.weekday() < 5 and d.isoformat() not in holidays:
            yield d
        d += dt.timedelta(days=1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--start", default="2025-01-02")
    ap.add_argument("--end", default="2025-12-31")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--investors", type=int, default=300)
    ap.add_argument("--orders-per-day", type=float, default=40)
    args = ap.parse_args()
    rng = random.Random(args.seed)
    start = dt.date.fromisoformat(args.start)
    end = dt.date.fromisoformat(args.end)
    holidays = set(h for h in HOLIDAYS if start.isoformat() <= h <= end.isoformat())
    os.makedirs(args.out, exist_ok=True)

    with open(os.path.join(args.out, "fund.csv"), "w") as f:
        f.write("key,value\nname,Demo Balanced Fund\n")
        f.write(f"launch,{(start - dt.timedelta(days=1)).isoformat()}\n")
        f.write("cutoff,12:00:00\nsettle_lag,2\ncash_buffer_bps,200\n")
    with open(os.path.join(args.out, "classes.csv"), "w") as f:
        f.write("id,name,fee_ppm,launch_nav\n")
        for c in CLASSES:
            f.write(",".join(str(x) for x in c) + "\n")
    with open(os.path.join(args.out, "holidays.csv"), "w") as f:
        f.write("date\n" + "".join(h + "\n" for h in sorted(holidays)))

    bdays = list(business_days(start, end, holidays))
    with open(os.path.join(args.out, "prices.csv"), "w") as f:
        f.write("date,security,price\n")
        px = {s: p for s, (p, _, _) in SECURITIES.items()}
        for i, d in enumerate(bdays):
            for s, (_, mu, sigma) in SECURITIES.items():
                if i > 0:
                    r = math.exp(mu - sigma * sigma / 2 + sigma * rng.gauss(0, 1))
                    px[s] = (px[s] * Decimal(repr(r))).quantize(Decimal("0.0001"), ROUND_HALF_UP)
                f.write(f"{d.isoformat()},{s},{px[s]}\n")

    approx_nav = {c[0]: Decimal(c[3]) for c in CLASSES}
    est = {}  # (investor, class) -> rough units the generator believes are held
    rows = []
    n = 0

    def add(inv, cls, side, qty, ts):
        nonlocal n
        n += 1
        rows.append((f"C{n:06d}", inv, cls, side, qty, ts))
        if rng.random() < 0.01:  # a distributor retry of the same order, a bit later
            rows.append((f"C{n:06d}", inv, cls, side, qty, ts + dt.timedelta(minutes=rng.randint(1, 90))))

    day = start
    while day <= end:
        is_bd = day in bdays
        k = rng.randint(0, int(args.orders_per_day * 2)) if is_bd else rng.randint(0, 4)
        times = [dt.datetime.combine(day, dt.time(7)) + dt.timedelta(seconds=rng.randint(0, 11 * 3600)) for _ in range(k)]
        if is_bd:  # the boundary itself, every day
            times += [dt.datetime.combine(day, dt.time(11, 59, 59)), dt.datetime.combine(day, dt.time(12, 0, 0))]
        for ts in sorted(times):
            inv = f"INV{rng.randint(1, args.investors):04d}"
            cls = "A" if rng.random() < 0.7 else "I"
            roll = rng.random()
            if roll < 0.002:
                add(inv, "X", "SUB", "1000.00", ts)  # unknown class
            elif roll < 0.004:
                add(inv, cls, "SUB", "0.00", ts)  # zero amount
            elif roll < 0.65 or est.get((inv, cls), Decimal(0)) <= 0:
                amt = Decimal(rng.randint(10000, 5000000)) / 100 * (10 if cls == "I" else 1)
                add(inv, cls, "SUB", f"{amt:.2f}", ts)
                est[(inv, cls)] = est.get((inv, cls), Decimal(0)) + amt / approx_nav[cls]
            else:
                have = est[(inv, cls)]
                frac = Decimal(rng.choice(["0.25", "0.5", "0.9", "1.0", "1.2"]))  # 1.2 should be rejected
                units = (have * frac).quantize(Decimal("0.0001"))
                if units <= 0:
                    continue
                add(inv, cls, "RED", f"{units}", ts)
                est[(inv, cls)] = max(Decimal(0), have - units)
        day += dt.timedelta(days=1)

    with open(os.path.join(args.out, "orders.csv"), "w") as f:
        f.write("client_id,investor,class,side,quantity,received\n")
        for cid, inv, cls, side, qty, ts in rows:
            f.write(f"{cid},{inv},{cls},{side},{qty},{ts.strftime('%Y-%m-%dT%H:%M:%S')}\n")
    print(f"{args.out}: {len(bdays)} business days, {len(rows)} order rows, {len(SECURITIES)} securities")


if __name__ == "__main__":
    main()

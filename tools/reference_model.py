#!/usr/bin/env python3
"""Independent reference model ("the spreadsheet").

Re-implements the fund's daily cycle from the written rules in docs/RULES.md
with Python's Decimal type: no ledger, no SQL, no shared code with the C++
engine. It writes navs.csv and orders.csv in the same format as
`fundledger export`, so the two can be compared to the cent with diff.

It also writes navs_sheet.csv: one row per class per day with every
intermediate column (opening net assets, gain allocated, fee days, fee,
units, NAV, flows), i.e. the spreadsheet a fund accountant would build.
"""
import argparse
import csv
import datetime as dt
import os
from decimal import Decimal, getcontext, ROUND_HALF_UP, ROUND_FLOOR, ROUND_CEILING

getcontext().prec = 60
C = Decimal("0.01")    # cents
T = Decimal("0.0001")  # unit / price tick


def q2(x, rounding=ROUND_HALF_UP):
    return x.quantize(C, rounding)


def q4(x, rounding=ROUND_HALF_UP):
    return x.quantize(T, rounding)


def fmt(x, dp):
    s = format(x.quantize(Decimal(1).scaleb(-dp)), "f")
    return s[1:] if s.startswith("-") and Decimal(s) == 0 else s


def read(path):
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


class Model:
    def __init__(self, d):
        kv = {r["key"]: r["value"] for r in read(os.path.join(d, "fund.csv"))}
        self.launch = dt.date.fromisoformat(kv["launch"])
        h, m, s = (int(x) for x in kv["cutoff"].split(":"))
        self.cutoff = dt.time(h, m, s)
        self.lag = int(kv["settle_lag"])
        self.buffer_bps = Decimal(kv["cash_buffer_bps"])
        hp = os.path.join(d, "holidays.csv")
        self.holidays = {dt.date.fromisoformat(r["date"]) for r in read(hp)} if os.path.exists(hp) else set()
        self.classes = {r["id"]: (Decimal(r["fee_ppm"]), Decimal(r["launch_nav"])) for r in read(os.path.join(d, "classes.csv"))}
        self.prices = {}
        for r in read(os.path.join(d, "prices.csv")):
            self.prices.setdefault(dt.date.fromisoformat(r["date"]), {})[r["security"]] = Decimal(r["price"])
        self.orders = []
        for i, r in enumerate(read(os.path.join(d, "orders.csv"))):
            self.orders.append((dt.datetime.fromisoformat(r["received"]), i, r))
        self.orders.sort(key=lambda x: (x[0], x[1]))

        # Per-class "spreadsheet" state.
        self.na = {c: Decimal(0) for c in self.classes}      # class net assets
        self.units = {c: Decimal(0) for c in self.classes}   # units in issue
        self.last_nav = {}
        # Fund-level state.
        self.cash = Decimal(0)
        self.subs_recv = Decimal(0)
        self.reds_pay = Decimal(0)
        self.fees_pay = Decimal(0)
        self.pos = {}
        self.px = {}
        self.inv_book = Decimal(0)  # investments at last valuation
        self.prev = self.launch
        # Registry.
        self.hold = {}
        self.pending = {}
        self.seen = {}
        self.out_orders = {}
        self.nav_rows = []
        self.sheet = []

    def is_bd(self, d):
        return d.weekday() < 5 and d not in self.holidays

    def next_bd(self, d):
        d += dt.timedelta(days=1)
        while not self.is_bd(d):
            d += dt.timedelta(days=1)
        return d

    def dealing_date(self, ts):
        d = ts.date()
        if not self.is_bd(d):
            return self.next_bd(d)  # weekend/holiday: the next business day
        return self.next_bd(d) if ts.time() >= self.cutoff else d

    def submit(self, ts, r):
        cid = r["client_id"]
        if cid in self.seen:
            return
        inv, cls, side = r["investor"], r["class"], r["side"]
        qty = Decimal(r["quantity"])
        dd = self.dealing_date(ts)
        reason = None
        if cls not in self.classes:
            reason = "unknown share class"
        elif qty <= 0:
            reason = "quantity must be positive"
        elif side == "RED" and qty > self.hold.get((inv, cls), Decimal(0)) - self.pending.get((inv, cls), Decimal(0)):
            reason = "insufficient units"
        o = dict(cid=cid, inv=inv, cls=cls, side=side, qty=qty, dealing=dd,
                 status="REJECTED" if reason else "ACCEPTED", seq=len(self.seen))
        self.seen[cid] = o
        self.out_orders[cid] = o
        if not reason and side == "RED":
            self.pending[(inv, cls)] = self.pending.get((inv, cls), Decimal(0)) + qty

    def mv(self):
        return sum((q2(q * self.px[s]) for s, q in self.pos.items()), Decimal(0))

    def run_day(self, d):
        # 2. management fees paid on the first valuation day of a new month
        if (d.year, d.month) != (self.prev.year, self.prev.month) and self.fees_pay > 0:
            self.cash -= self.fees_pay
            self.fees_pay = Decimal(0)
        # 3. revalue and allocate the gain pro rata to class net assets
        self.px.update(self.prices[d])
        mv = self.mv()
        gain = mv - self.inv_book
        self.inv_book = mv
        opening = dict(self.na)
        alloc = {c: Decimal(0) for c in self.classes}
        if gain != 0:
            w = [(c, self.na[c]) for c in sorted(self.classes) if self.na[c] > 0]
            wsum = sum(x for _, x in w)
            given = Decimal(0)
            for i, (c, x) in enumerate(w):
                share = q2(gain * x / wsum) if i + 1 < len(w) else gain - given
                given += share
                alloc[c] = share
                self.na[c] += share
        # 4. fee for each calendar day since the previous NAV, ACT/365
        days = (d - self.prev).days
        fee = {}
        for c, (ppm, _) in self.classes.items():
            base = self.na[c]
            fee[c] = q2(base * ppm * days / (Decimal(1000000) * 365)) if base > 0 and days > 0 else Decimal(0)
            self.na[c] -= fee[c]
            self.fees_pay += fee[c]
        # 5. strike NAV per unit before today's dealing
        nav, strike = {}, {}
        for c in sorted(self.classes):
            if self.units[c] > 0:
                nav[c] = q4(self.na[c] / self.units[c])
            else:
                nav[c] = self.last_nav.get(c, self.classes[c][1])
            self.last_nav[c] = nav[c]
            strike[c] = (self.na[c], self.units[c])
            self.nav_rows.append((d, c, nav[c], self.na[c], self.units[c], fee[c]))
        # 6. deal today's orders at today's NAV
        flows = {c: [Decimal(0), Decimal(0)] for c in self.classes}
        for o in sorted(self.out_orders.values(), key=lambda o: o["seq"]):
            if o["status"] != "ACCEPTED" or o["dealing"] != d:
                continue
            c, n = o["cls"], nav[o["cls"]]
            key = (o["inv"], c)
            if o["side"] == "SUB":
                o["amount"] = o["qty"]
                o["units"] = q4(o["qty"] / n, ROUND_FLOOR)
                self.hold[key] = self.hold.get(key, Decimal(0)) + o["units"]
                self.units[c] += o["units"]
                self.na[c] += o["amount"]
                self.subs_recv += o["amount"]
                flows[c][0] += o["amount"]
            else:
                o["units"] = o["qty"]
                o["amount"] = q2(o["qty"] * n)
                self.hold[key] -= o["units"]
                assert self.hold[key] >= 0
                self.pending[key] -= o["units"]
                self.units[c] -= o["units"]
                self.na[c] -= o["amount"]
                self.reds_pay += o["amount"]
                flows[c][1] += o["amount"]
            o["nav"] = n
            o["settle"] = d
            for _ in range(self.lag):
                o["settle"] = self.next_bd(o["settle"])
            o["status"] = "PRICED"
        for c in sorted(self.classes):
            self.sheet.append([d.isoformat(), c, fmt(opening[c], 2), fmt(alloc[c], 2), days, fmt(fee[c], 2),
                               fmt(strike[c][0], 2), fmt(strike[c][1], 4), fmt(nav[c], 4),
                               fmt(flows[c][0], 2), fmt(flows[c][1], 2), fmt(self.na[c], 2), fmt(self.units[c], 4)])
        # 6b. settlement, T+lag business days after dealing (after dealing so T+0 works)
        for o in sorted(self.out_orders.values(), key=lambda o: o["seq"]):
            if o["status"] == "PRICED" and o["settle"] == d:
                o["status"] = "SETTLED"
                if o["side"] == "SUB":
                    self.cash += o["amount"]; self.subs_recv -= o["amount"]
                else:
                    self.cash -= o["amount"]; self.reds_pay -= o["amount"]
        # 7. keep a cash buffer; invest the excess equally, or sell the largest holding first
        total_na = sum(self.na.values(), Decimal(0))
        buffer = q2(max(total_na, Decimal(0)) * self.buffer_bps / 10000)
        available = self.cash - self.reds_pay - self.fees_pay

        def trade(s, qty):
            before = self.pos.get(s, 0)
            cost = q2((before + qty) * self.px[s]) - q2(before * self.px[s])
            self.pos[s] = before + qty
            self.cash -= cost
            self.inv_book += cost

        if available > buffer:
            excess_cents = int((available - buffer) * 100)
            per = Decimal(excess_cents // len(self.px)) / 100
            for s in sorted(self.px):
                qty = int((per / self.px[s]).to_integral_value(ROUND_FLOOR))
                if qty > 0:
                    trade(s, qty)
        elif available < 0:
            need = buffer - available
            held = sorted(((q2(q * self.px[s]), s) for s, q in self.pos.items() if q > 0), key=lambda x: (-x[0], x[1]))
            for _, s in held:
                if need <= 0:
                    break
                qty = min(self.pos[s], int((need / self.px[s]).to_integral_value(ROUND_CEILING)))
                before = self.cash
                trade(s, -qty)
                need -= self.cash - before
        self.prev = d

    def run(self):
        last = max(self.prices)
        d = self.next_bd(self.launch)
        i = 0
        while d <= last:
            batch_at = dt.datetime.combine(d, self.cutoff)
            while i < len(self.orders) and self.orders[i][0] < batch_at:
                self.submit(self.orders[i][0], self.orders[i][2])
                i += 1
            self.run_day(d)
            d = self.next_bd(d)

    def write(self, out):
        os.makedirs(out, exist_ok=True)
        with open(os.path.join(out, "navs.csv"), "w") as f:
            f.write("date,class,nav,net_assets,units,fee\n")
            for d, c, n, na, u, fee in self.nav_rows:
                f.write(f"{d.isoformat()},{c},{fmt(n, 4)},{fmt(na, 2)},{fmt(u, 4)},{fmt(fee, 2)}\n")
        with open(os.path.join(out, "orders.csv"), "w") as f:
            f.write("client_id,status,dealing_date,nav,units,amount,settle_date\n")
            for cid in sorted(self.out_orders):
                o = self.out_orders[cid]
                f.write(f"{cid},{o['status']},{o['dealing'].isoformat()},")
                if o["status"] in ("PRICED", "SETTLED"):
                    f.write(f"{fmt(o['nav'], 4)},{fmt(o['units'], 4)},{fmt(o['amount'], 2)},{o['settle'].isoformat()}\n")
                else:
                    f.write(",,,\n")
        with open(os.path.join(out, "navs_sheet.csv"), "w") as f:
            f.write("date,class,opening_net_assets,gain_allocated,fee_days,fee,net_assets_at_strike,units_at_strike,"
                    "nav,subscriptions,redemptions,closing_net_assets,closing_units\n")
            for row in self.sheet:
                f.write(",".join(str(x) for x in row) + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--scenario", required=True)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    m = Model(a.scenario)
    m.run()
    m.write(a.out)
    print(f"reference: {len(m.nav_rows)} NAV rows, {len(m.out_orders)} orders -> {a.out}")


if __name__ == "__main__":
    main()

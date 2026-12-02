# fund-ledger

A small fund-administration engine in **C++20 + SQLite**. It covers:

- **Order intake:** subscription and redemption orders with a daily 12:00 cut-off.
- **Forward pricing:** each order deals at the next NAV.
- **Daily NAV per share class:** assets − liabilities, management fees accrued every calendar day, gains split between classes.
- **Unit allotment, T+2 settlement and a reconciliation report written in SQL.**
- **Domain-driven design:** two bounded contexts (transfer agency and fund accounting) that only talk through domain events.

All money is integer fixed-point; there is no floating point anywhere in the money path. Each business day runs as **one SQLite transaction**.

```
                 OrderPriced / OrderSettled
  Transfer agency ──────────────────────────▶ Accounting
  (Order, InvestorHolding,  ◀───────────────  (Ledger, valuation, fee accrual,
   ShareClass, Registry)       NavStruck       gain allocation, NAV strike)
         ▲                                              │
     submit()  ◀── cut-off guard, idempotent client ids │
         └────────── FundService (application layer) ───┘
                     one SQLite transaction per day
```

## Results

All results are from an i5-9300H laptop running WSL2 (4 vCPUs) with SQLite 3.45.

### The engine matches an independent reference model to the cent

`tools/reference_model.py` is a separate implementation in Python `Decimal` of the [written rules](docs/RULES.md). It shares no code with the engine and has no ledger and no SQL. It also writes `navs_sheet.csv`, a spreadsheet-style table with one row per class per day and every intermediate column.

Comparison method: the same generated scenario runs through both, and `diff` must find nothing.

The scenario is a full year of 2025: 254 valuation days, 7 holidays, 2 classes with different fees and launch NAVs, and 3 securities. Its orders include:

- edge cases at exactly 11:59:59 and 12:00:00;
- weekend orders;
- over-redemptions;
- unknown classes and zero amounts;
- distributor retries that reuse a client id.

| Run | Result |
|---|---|
| 10 seeds × ~11k orders | **all match**: 5,080 class NAVs, 109,907 orders |
| 1 seed × 51,031 orders (200/day) | **match** |

Every run's reconciliation report is clean (15/15 checks).

### Property tests: invariants checked after every simulated day

60 random funds, 900 fund-days, 9,011 order rows; 263,439 checks.

The random parameters are cut-off time, T+0…T+3 settlement, 2–3 classes, fees, buffer and holidays. The checks:

- No accepted order falls outside its NAV window: dealing date = rule(received time).
- Every order is priced at its own dealing day's NAV.
- A subscription is worth what was paid: amount = units × NAV + residual, with 0 ≤ residual ≤ NAV/100 + 1 cents (about one 0.0001 unit). Units are always rounded down.
- Redemption proceeds = units × NAV.
- **Units × NAV = class net assets**, within NAV rounding.
- **Dealing is non-dilutive:** dealing at NAV moves the gap between net assets and units × NAV by no more than per-order rounding.
- Σ investor holdings = units in issue; the trial balance is 0.
- The SQL reconciliation report is clean.

### Crash safety

| Test | Result |
|---|---|
| In-process: throw at fault points inside the day's transaction, reopen, resume | 30 crashes, results byte-identical |
| Real process: `FL_CRASH_AT=n` → `_Exit(9)` inside an intake or daily-cycle transaction, rerun until done | **141 kills** at all 9 fault points; NAVs and orders **byte-identical** to an uninterrupted run; recon clean |

### Concurrent order intake

The benchmark runs 4,000 orders with 5 % retries, 3 repetitions each (`results/intake_bench.txt`). With `synchronous=FULL` every acknowledged order is on disk.

| Commit mode | 1 thread | 8 threads |
|---|---|---|
| direct (one transaction per order) | 1.09–1.15k orders/s | 0.85–1.00k orders/s |
| group commit (writer thread batches) | 0.51–0.94k orders/s | **1.8–3.9k orders/s** |

- Direct commit is bound by one fsync per order. Adding threads doesn't help.
- Group commit amortises the fsync over a batch, so it gains with concurrency. At one thread it is slower, because every order pays the handoff to the writer thread.
- In every run, no order was lost or duplicated and every retry was deduplicated.
- WSL2 fsync timing is noisy, so these are ranges, not points.

### The cut-off race (`bench/cutoff_race`)

Setup: 8 threads submit orders stamped with a simulated clock that reaches the server up to 200 µs later, while the driver closes and runs 30 days.

A *stranded* order was accepted for a day whose NAV has already been struck, so it can never be priced. Results over 3 runs:

| Configuration | Stranded orders |
|---|---|
| safe (closed-date guard + flush queue on close) | **0, 0, 0** |
| no flush on close | 47, 35, 76 |
| no closed-date guard | 16, 9, 13 |

### Planted bugs

`tools/mutants.py` plants one realistic bug at a time. Examples:

- an inclusive cut-off;
- fees charged per NAV instead of per calendar day;
- units rounded half-up;
- the last class not getting the rounding remainder;
- T+1 settlement;
- redemption checks that ignore pending redemptions.

Result: the first run caught **11/12** (`results/mutants_run1.txt`). The miss was "management fees never paid". It changes no NAV at all, because available cash already nets off fees payable, so neither the reference diff nor the recon noticed. A reconciliation check (fees payable = fees accrued this month) plus two stronger property checks (exact `units × NAV ≤ amount`, and fee recomputed over calendar days) brought it to **12/12** (`results/mutants.txt`).

### Real bugs the tests found while building

1. **Settlement ran before dealing.** With T+0 settlement, orders dealt that day were never settled. A property test (random settlement lag) caught it through the reconciliation report ("unsettled past settlement date"). Settlement now runs after dealing.
2. **Orders could deal before launch.** The intake accepted orders whose dealing date was before the fund launched, and they could never be priced. `cutoff_race` found it: the safe configuration showed stranded orders dated before launch. The closed window now starts at the launch date.

## Build and run

```bash
sudo apt-get install libsqlite3-dev
cmake -S . -B build && cmake --build build -j
./build/fl_tests                                   # unit + property + crash + concurrency
python3 tools/gen_scenario.py --out sc --seed 1
./build/fundledger init --db f.db --scenario sc
./build/fundledger run  --db f.db --scenario sc     # resumable: rerun after a crash
./build/fundledger recon --db f.db                  # SQL reconciliation report
./build/fundledger summary --db f.db
tools/check_reference.sh build 1                    # engine vs reference model
python3 tools/crash_test.py --build build --kills 100
python3 tools/mutants.py
```

## Layout

| Path | What |
|---|---|
| `src/core/` | shared kernel: `Money`, `Units`, `Price` (fixed-point), calendar, domain events and bus, fault injection |
| `src/fund/` | Fund aggregate: share-class terms, cut-off, settlement lag, dealing-date rule |
| `src/ta/` | transfer agency: Order, InvestorHolding and ShareClass aggregates, Registry |
| `src/accounting/` | double-entry ledger; valuation, allocation, fees, NAV strike, cash rebalancing |
| `src/store/` | SQLite RAII wrapper and repositories (amounts stored as INTEGER) |
| `src/app/` | FundService (intake, cut-off barrier, daily cycle), SQL reconciliation, scenario replay |
| `tools/` | CLI, scenario generator, reference model, crash test, mutants |
| `docs/RULES.md` | the fund rules both implementations follow |
| `docs/NOTES.md` | design notes and likely interview questions |

## Limits

- **SQLite only.** No Postgres; the schema and transactions would port, but that hasn't been tested.
- **One fund and one currency.** Not implemented: FX, distributions or income, equalisation, performance fees, swing pricing or dilution levies, in-specie transfers, amount-based redemptions.
- **Toy portfolio.** Prices come from a generated random walk. Trades settle the same day at the closing price. The trade amount is the change in position value, which can differ by up to 1 cent from a broker's qty × price.
- **No real calendar or timezone.** Times are "fund-local", with no daylight-saving handling. Holidays are a fixed list.
- **The reference model checks implementation, not the rules.** It was written from the same rules page, so if a rule itself were wrong (for example, fees on post-allocation net assets), both would agree.
- **WSL2 laptop numbers only.**
- **No front end.**

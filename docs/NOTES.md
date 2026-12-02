# fund-ledger study sheet

Read in this order: `core/money.hpp` → `fund/fund.hpp` → `ta/domain.hpp` →
`accounting/accounting.cpp` → `app/fund_service.cpp` → `store/store.cpp` →
`app/recon.cpp` → `tools/reference_model.py`. Engine ≈ 2.0k lines of C++.

## 1. Domain-driven design: what is where

* **Shared kernel** (`core/`): Money, Units, Price, Date, Calendar and the domain events. Both contexts depend on it.
* **Fund setup** (`fund/`): the **Fund** aggregate.
  * It holds the dealing rules everyone agrees on: cut-off, T+2, calendar.
  * It holds the `ShareClassTerms` value objects: fee rate and launch NAV.
* **Transfer agency** (`ta/`): the investor side.
  * **Order** aggregate: a state machine Accepted → Priced → Settled, with Rejected as a terminal state.
  * **InvestorHolding** aggregate: units can't go negative.
  * **ShareClass** aggregate: units in issue and the last NAV.
  * Registry: holdings plus units already promised to pending redemptions.
* **Accounting** (`accounting/`): the fund side.
  * A double-entry Ledger, valuation, gain allocation, fee accrual and the NAV strike.
  * It **never sees investor ids**. It sees class-level cash flows only.
* **How the contexts talk:** through domain events, the "published language":
  * TA → Accounting: `OrderPriced`, `OrderSettled`.
  * Accounting → TA: `NavStruck`.
  * Plus one input: TA hands Accounting the units in issue per class, like a TA "units file" to the fund accountant.
* **Aggregates guard their invariants.** `Order::price()` refuses a NAV from the wrong class or date: the forward-pricing guard. `InvestorHolding::debit()` refuses to go negative. The application layer can't bypass them.
* **Outbox:** every event is written to the `events` table in the same SQLite transaction as the state change. The last recon check verifies one intake event per order.
* *Why two contexts?* TA and fund accounting are different departments in real fund administration, often different vendors. They reconcile to each other daily. That is exactly what `recon.cpp` does.

## 2. Money without doubles

* Everything is an integer:
  * money in cents;
  * units and prices in 1/10000.
* Multiplications use `__int128`, so units × price can't overflow, and every division names its rounding mode (`div_round`).
* Units are rounded **down**: issuing too many units would dilute existing holders. The leftover stays in the fund (≤ 1 cent at NAV 100).
* Parsing **rejects** extra decimals ("1.234" as money is an error) instead of silently rounding.
* *Why not double?* 0.1 + 0.2 ≠ 0.3. Worse, two machines can round differently, and a NAV must be reproducible to the cent.
* *Why not a decimal library?* Fixed scales are enough here and make SQL exact (INTEGER columns).

## 3. Forward pricing and the cut-off

* Before 12:00 → today's NAV. At or after 12:00, or on a weekend or holiday → the next business day's NAV.
* The NAV is unknown when the order is placed. The alternative, *backward pricing* at a known NAV, enables late trading (the 2003 US mutual-fund scandal).
* **The race:** a thread reads the clock at 11:59:59 but reaches the intake after the day closed. Two safeguards:
  1. `closed_through_` guard: if the target day is already closed, treat the order as received at the cut-off, so it deals the next day.
  2. `close_dealing()` **flushes the group-commit queue** before the batch reads orders from the DB. Otherwise an order accepted for today but still in the queue is invisible to the batch and stranded.
* `bench/cutoff_race` removes each safeguard in turn and counts stranded orders.

## 4. Daily cycle (`FundService::run_day`), one SQLite transaction

The steps run in this order:

1. Pay fees on a new month.
2. Revalue.
3. Allocate the gain to classes.
4. Accrue fees.
5. Strike NAV.
6. Deal.
7. Settle.
8. Rebalance.
9. Save.

Notes:

* **Fees accrue on calendar days:** Monday accrues Saturday and Sunday. A mutant with "1 day per NAV" is caught.
* **Gain allocation:** pro rata to class net assets; the last class takes the remainder, so the parts sum to the whole. A mutant that drops this leaks pennies into `UnallocatedGainLoss`, and recon catches it.
* **Ordering bug found by the property tests:** settlement originally ran *before* dealing. With T+0 settlement, an order dealt today was then never settled. Settlement now runs after dealing.
* **Bug found by `cutoff_race`:** the intake accepted orders for a dealing day before the fund launched, and they could never be priced. The fix: the closed window starts at the launch date.
* **Crash safety:**
  * Any crash mid-cycle rolls back the whole day, and the rerun skips completed days.
  * Re-submitted orders are deduplicated by client id.
  * Tested by throwing at fault points in-process and by `_Exit(9)` in a real process.

## 5. Concurrency

* One domain mutex (`mu_`) covers intake decisions and the daily cycle. Intake waits while the day runs (the dealing window is closed anyway).
* **Direct mode:** one transaction per order, under the lock. With `synchronous=FULL` every order costs an fsync, so ~1k orders/s whatever the thread count.
* **Group commit:**
  * The intake decides under `mu_` and enqueues.
  * A writer thread with its own SQLite connection commits everything queued in one transaction.
  * `submit()` returns only after its batch is durable.
  * More threads → bigger batches → fewer fsyncs per order.
  * Lock order: `mu_` → `qmu_`. The writer holds only `qmu_`.
* **Idempotency:** the client-id map is in memory and backed by a UNIQUE constraint. A retry returns the first decision and, in group mode, waits for that order's commit.

## 6. Reconciliation (`recon.cpp`), SQL only

There are 15 checks for a two-class fund (the register and capital checks run once per class). They come in four groups.

**Register**
* Σ holdings = units in issue, per class.

**Ledger**
* Every entry balances.
* Trial balance = 0.
* Unallocated gain = 0.
* Fees payable = fees accrued this month. This check was added after the "fees never paid" mutant slipped through: available cash already nets off fees payable, so not paying the manager changes no NAV and nothing else noticed.

**TA against accounting**
* Subscriptions receivable = Σ priced-but-unsettled subscriptions.
* Redemptions payable = the same for redemptions.
* Capital account per class = Σ cash dealt by TA.

**Custody and lifecycle**
* Investments = Σ positions × last price.
* No order left unpriced after its dealing day.
* No order left unsettled after its settlement date.
* Every order priced at its own day's NAV.
* The outbox has one intake event per order.

## 7. Verification layers

| Layer | Catches |
|---|---|
| Unit tests | rounding, calendar, order state machine, unbalanced journal |
| Property tests (random funds, checked every day) | window rule, value conservation (units × NAV), non-dilution, register = units in issue, recon clean |
| Reference model (Python Decimal, separate code) | any arithmetic or ordering difference, to the cent |
| Crash tests (in-process throw + real `_Exit(9)`) | partial writes, non-idempotent resume |
| Concurrency tests + cutoff_race | lost or duplicated orders, wrong window |
| Mutants | whether the above actually catch realistic bugs |

## Likely questions

* *What is NAV?* (Assets − liabilities) ÷ units in issue, per class.
  * Assets: positions at market, cash, subscriptions receivable.
  * Liabilities: redemptions payable, fees payable.
* *Why do share classes have different NAVs?* Different fees and launch prices. Each class has its own net assets; market gains are shared pro rata, fees are not.
* *What is dilution?* Issuing units at the wrong price moves value between old and new investors. Rounding units down and forward pricing both prevent it.
* *What is swing pricing / anti-dilution levy?* Adjusting NAV for trading costs caused by large flows. **Not implemented.**
* *Equalisation, performance fees, distributions, FX, multiple currencies?* Not implemented.
* *Why SQLite, not Postgres?* Single process, embedded, and enough to show transactions. With Postgres the same code would use `SERIALIZABLE` or `SELECT ... FOR UPDATE`, and the outbox would feed a message broker.
* *How would you scale intake?* Partition by share class or distributor, keep group commit, and move the window guard into the database (a `closed_through` row checked in the same transaction).

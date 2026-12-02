# Fund rules (the spec both implementations follow)

The C++ engine and `tools/reference_model.py` were written separately from
this page. If they agree to the cent, any remaining error is in these rules,
not in either implementation.

## Numbers

| Quantity | Precision | Stored as |
|---|---|---|
| Money | 0.01 | integer cents |
| Units | 0.0001 | integer 1/10000 units |
| NAV per unit, security prices | 0.0001 | integer 1/10000 |
| Fee rate | parts per million per year | integer |

Rounding: *half-up* means half away from zero.

| Operation | Rule |
|---|---|
| Units for a subscription | amount ÷ NAV, rounded **down** to 0.0001. The leftover, under one 0.0001 unit, stays in the fund. |
| Redemption proceeds | units × NAV, half-up to the cent |
| NAV per unit | class net assets ÷ units in issue, half-up to 0.0001 |
| Position value | shares × price, half-up to the cent |
| Fee | net assets × rate × days ÷ 365, half-up to the cent |
| Gain allocation | each class gets gain × weight ÷ total weight, half-up. The last class gets the remainder. |

## Dealing (forward pricing)

* **Cut-off:** 12:00:00 fund-local time.
  * An order received on a business day **before** the cut-off deals that day.
  * An order received **at or after** the cut-off deals on the next business day.
  * An order received on a weekend or holiday deals on the next business day.
* Orders deal at the NAV struck at that day's valuation point. Nobody can know that NAV when they place the order.
* An order processed after its dealing day was closed is treated as received after the cut-off.
* Nothing deals on or before the launch date.
* **Subscriptions** give a cash amount.
* **Redemptions** give units, and are rejected if they exceed:
  * the units the investor holds,
  * minus units already in redemptions that are accepted but not yet priced.
* **Settlement:** cash settles `settle_lag` business days after the dealing date (T+2).
* **Idempotency:** a repeated `client_id` returns the original decision and creates nothing new.

## Daily cycle (each business day, at the cut-off)

1. **Fees.** On the first valuation day of a new month, pay the fee payable out of cash.
2. **Valuation.** Value every position at today's price. The change in value is the fund's gain or loss for the day.
3. **Allocation.** Split the gain between classes in proportion to each class's net assets.
   * Net assets here include yesterday's dealing.
   * Classes with net assets ≤ 0 get no share.
4. **Fee accrual.** Accrue each class's management fee on its post-allocation net assets, for every calendar day since the previous valuation. Friday to Monday is 3 days.
5. **NAV.**
   * NAV per unit = class net assets ÷ units in issue.
   * With no units in issue: the last NAV, or the launch NAV if there is none.
6. **Dealing.** Price every order whose dealing date is today at today's NAV.
   * Subscriptions add their amount to class net assets.
   * Redemptions subtract their proceeds.
7. **Settlement.** Settle orders whose settlement date is today. Cash moves against receivables and payables; NAV does not change.
8. **Cash management.** Work out available cash = cash − redemptions payable − fees payable, and a buffer = `cash_buffer_bps` of fund net assets.
   * **Excess above the buffer:** split it equally across securities and buy whole shares (rounded down).
   * **Available cash below 0:** sell from the largest position first, rounding share counts up, until the buffer is restored.
   * **Trade amount:** the change in that position's market value.

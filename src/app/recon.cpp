#include "app/recon.hpp"

#include <map>

#include "core/money.hpp"

namespace fl {

namespace {

int64_t scalar(Db& db, const char* sql, const std::string& arg = {}) {
  Stmt q(db, sql);
  if (!arg.empty()) q.bind(1, arg);
  return q.step() ? q.i64(0) : 0;
}

int64_t balance(Db& db, const std::string& account) {
  return scalar(db, "SELECT COALESCE(SUM(amount), 0) FROM journal_lines WHERE account = ?", account);
}

}  // namespace

std::vector<ReconCheck> reconcile(Db& db) {
  std::vector<ReconCheck> out;
  auto add = [&](std::string name, bool ok, std::string detail) {
    out.push_back({std::move(name), ok, std::move(detail)});
  };

  // 1. Register: units held by investors == units in issue, per class.
  {
    Stmt q(db, R"(SELECT c.id, c.units_outstanding, COALESCE(SUM(h.units), 0)
                  FROM share_classes c LEFT JOIN holdings h ON h.class_id = c.id GROUP BY c.id ORDER BY c.id)");
    while (q.step()) {
      int64_t issued = q.i64(1), held = q.i64(2);
      add("register units, class " + q.text(0), issued == held,
          "in issue " + Units{issued}.str() + ", held by investors " + Units{held}.str());
    }
  }

  // 2. Ledger integrity: every journal entry balances; trial balance is zero.
  {
    int64_t bad = scalar(db, "SELECT COUNT(*) FROM (SELECT entry_id FROM journal_lines GROUP BY entry_id HAVING SUM(amount) <> 0)");
    int64_t tb = scalar(db, "SELECT COALESCE(SUM(amount), 0) FROM journal_lines");
    add("journal entries balance", bad == 0, std::to_string(bad) + " unbalanced entries");
    add("trial balance", tb == 0, "sum of all lines " + Money{tb}.str());
    int64_t un = balance(db, "UnallocatedGainLoss");
    add("gain/loss fully allocated to classes", un == 0, "unallocated " + Money{un}.str());
    // Fees are paid on the first valuation day of each month, so what is
    // still owed must equal the fees accrued in the current month.
    int64_t owed = -balance(db, "FeesPayable");
    int64_t accrued = scalar(db, R"(SELECT COALESCE(SUM(fee), 0) FROM navs
                                    WHERE substr(date, 1, 7) = (SELECT substr(MAX(date), 1, 7) FROM day_runs))");
    add("fees payable = fees accrued this month", owed == accrued,
        "ledger " + Money{owed}.str() + ", accrued " + Money{accrued}.str());
  }

  // 3. Cross-context: accounting receivables/payables vs TA open orders.
  {
    int64_t ta = scalar(db, "SELECT COALESCE(SUM(amount), 0) FROM orders WHERE side = 'SUB' AND status = 'PRICED'");
    int64_t gl = balance(db, "SubscriptionsReceivable");
    add("subscriptions receivable = unsettled subscriptions", ta == gl,
        "ledger " + Money{gl}.str() + ", orders " + Money{ta}.str());
    ta = scalar(db, "SELECT COALESCE(SUM(amount), 0) FROM orders WHERE side = 'RED' AND status = 'PRICED'");
    gl = -balance(db, "RedemptionsPayable");
    add("redemptions payable = unsettled redemptions", ta == gl,
        "ledger " + Money{gl}.str() + ", orders " + Money{ta}.str());
  }

  // 4. Cross-context: each class's capital account == net cash dealt by TA.
  {
    Stmt q(db, R"(SELECT c.id,
                    COALESCE((SELECT SUM(CASE side WHEN 'SUB' THEN amount ELSE -amount END) FROM orders o
                              WHERE o.class_id = c.id AND o.status IN ('PRICED', 'SETTLED')), 0),
                    -COALESCE((SELECT SUM(amount) FROM journal_lines WHERE account = 'Capital:' || c.id), 0)
                  FROM share_classes c ORDER BY c.id)");
    while (q.step())
      add("capital account, class " + q.text(0), q.i64(1) == q.i64(2),
          "ledger " + Money{q.i64(2)}.str() + ", orders " + Money{q.i64(1)}.str());
  }

  // 5. Custody: Investments account == sum(position x last price).
  {
    Stmt q(db, R"(SELECT p.qty, (SELECT price FROM prices x WHERE x.security = p.security ORDER BY date DESC LIMIT 1)
                  FROM positions p)");
    int64_t mv = 0;
    while (q.step()) mv += market_value(q.i64(0), Price{q.i64(1)}).cents;
    int64_t gl = balance(db, "Investments");
    add("investments = positions at last price", mv == gl, "ledger " + Money{gl}.str() + ", positions " + Money{mv}.str());
  }

  // 6. Order lifecycle: nothing stranded behind the last completed day.
  {
    int64_t stale = scalar(db, "SELECT COUNT(*) FROM orders WHERE status = 'ACCEPTED' AND dealing_date <= (SELECT MAX(date) FROM day_runs)");
    add("no unpriced order past its dealing date", stale == 0, std::to_string(stale) + " stranded orders");
    int64_t late = scalar(db, "SELECT COUNT(*) FROM orders WHERE status = 'PRICED' AND settle_date <= (SELECT MAX(date) FROM day_runs)");
    add("no unsettled order past its settlement date", late == 0, std::to_string(late) + " overdue");
    int64_t wrong = scalar(db, R"(SELECT COUNT(*) FROM orders o WHERE o.status IN ('PRICED', 'SETTLED')
                                  AND o.nav <> (SELECT nav FROM navs n WHERE n.date = o.dealing_date AND n.class_id = o.class_id))");
    add("every order priced at its dealing date's NAV", wrong == 0, std::to_string(wrong) + " mismatches");
  }

  // 7. Outbox: every order has exactly one accepted/rejected event.
  {
    int64_t orders = scalar(db, "SELECT COUNT(*) FROM orders");
    int64_t evs = scalar(db, "SELECT COUNT(*) FROM events WHERE type IN ('OrderAccepted', 'OrderRejected')");
    add("outbox has one intake event per order", orders == evs,
        std::to_string(orders) + " orders, " + std::to_string(evs) + " events");
  }
  return out;
}

std::string format_recon(const std::vector<ReconCheck>& checks) {
  std::string s;
  int breaks = 0;
  for (auto& c : checks) {
    s += (c.ok ? "  OK     " : "  BREAK  ") + c.name + "  (" + c.detail + ")\n";
    breaks += !c.ok;
  }
  s += breaks ? std::to_string(breaks) + " break(s)\n" : "all " + std::to_string(checks.size()) + " checks reconcile\n";
  return s;
}

}  // namespace fl

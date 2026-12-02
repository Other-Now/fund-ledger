// Accounting bounded context: valuation, P&L allocation across share classes,
// daily fee accrual, NAV strike, and the (deliberately naive) cash
// rebalancing that keeps the fund invested.
//
// Class net assets live in the ledger as three equity accounts per class:
//   NA(c) = -(Capital:c + GainLoss:c + FeeExpense:c)        (credits are negative)
// so the sum over classes equals assets - liabilities whenever the trial
// balance is zero.
#pragma once
#include <map>
#include <set>
#include <string>
#include <vector>

#include "accounting/ledger.hpp"
#include "core/events.hpp"
#include "fund/fund.hpp"

namespace fl {

struct Trade {
  Date date;
  std::string security;
  int64_t qty;  // + buy, - sell
  Price price;
  Money amount;  // + cash paid, - cash received
};

class Accounting {
 public:
  explicit Accounting(const Fund& f) : fund_(f) { prev_nav_date = f.launch; }

  Ledger ledger;
  std::map<std::string, int64_t> positions;  // security -> shares held
  std::map<std::string, Price> prices;       // last known price per security
  std::map<ClassId, Price> last_nav;
  Date prev_nav_date;
  std::vector<Trade> unsaved_trades;

  Money class_net_assets(const ClassId& c) const {
    return -(ledger.balance(acct::capital(c)) + ledger.balance(acct::gain_loss(c)) +
             ledger.balance(acct::fee_expense(c)));
  }
  Money fund_net_assets() const {
    Money s{0};
    for (auto& [c, t] : fund_.classes) s += class_net_assets(c);
    return s;
  }
  Money investments_at_market() const;

  // Event handlers (published by the TA context).
  void on_priced(const OrderPriced& e);
  void on_settled(const OrderSettled& e);

  // Daily steps, called by the daily cycle in this order.
  void pay_fees_if_new_month(Date d);
  std::vector<NavStruck> strike(Date d, const std::map<std::string, Price>& todays_prices,
                                const std::map<ClassId, Units>& units_in_issue);
  void rebalance(Date d);

 private:
  const Fund& fund_;
};

}  // namespace fl

#include "accounting/accounting.hpp"

#include <algorithm>

#include "core/fault.hpp"

namespace fl {

Money Accounting::investments_at_market() const {
  Money mv{0};
  for (auto& [sec, qty] : positions) mv += market_value(qty, prices.at(sec));
  return mv;
}

void Accounting::on_priced(const OrderPriced& e) {
  const std::string memo = std::string(e.side == Side::Sub ? "subscription" : "redemption") + " #" + std::to_string(e.id);
  if (e.side == Side::Sub)
    ledger.post(e.dealing, memo, {{acct::kSubsReceivable, e.amount}, {acct::capital(e.cls), -e.amount}});
  else
    ledger.post(e.dealing, memo, {{acct::capital(e.cls), e.amount}, {acct::kRedsPayable, -e.amount}});
}

void Accounting::on_settled(const OrderSettled& e) {
  const std::string memo = "settle #" + std::to_string(e.id);
  if (e.side == Side::Sub)
    ledger.post(e.date, memo, {{acct::kCash, e.amount}, {acct::kSubsReceivable, -e.amount}});
  else
    ledger.post(e.date, memo, {{acct::kRedsPayable, e.amount}, {acct::kCash, -e.amount}});
}

// Fees accrue daily into FeesPayable and are paid to the manager on the first
// valuation day of each new month (the payable as it stood before today's
// accrual).
void Accounting::pay_fees_if_new_month(Date d) {
  int y1, y2; unsigned m1, m2, dd;
  prev_nav_date.ymd(y1, m1, dd);
  d.ymd(y2, m2, dd);
  if (y1 == y2 && m1 == m2) return;
  Money owed = -ledger.balance(acct::kFeesPayable);
  if (owed.cents > 0) ledger.post(d, "management fee payment", {{acct::kFeesPayable, owed}, {acct::kCash, -owed}});
}

std::vector<NavStruck> Accounting::strike(Date d, const std::map<std::string, Price>& todays_prices,
                                          const std::map<ClassId, Units>& units_in_issue) {
  if (d <= prev_nav_date) throw std::logic_error("NAV for " + d.str() + " already struck");
  for (auto& [sec, p] : todays_prices) prices[sec] = p;

  // 1. Mark to market: the whole move in value goes to UnallocatedGainLoss.
  Money reval = investments_at_market() - ledger.balance(acct::kInvestments);
  ledger.post(d, "revaluation", {{acct::kInvestments, reval}, {acct::kUnallocatedGL, -reval}});
  fault_point("strike.after_reval");

  // 2. Allocate the fund-level gain/loss to classes pro rata to each class's
  //    net assets (which already include yesterday's dealing). The last class
  //    with a weight takes the remainder so nothing is lost to rounding.
  Money gain = -ledger.balance(acct::kUnallocatedGL);
  if (gain.cents != 0) {
    std::vector<std::pair<ClassId, Money>> w;
    Money wsum{0};
    for (auto& [c, t] : fund_.classes) {
      Money na = class_net_assets(c);
      if (na.cents > 0) { w.push_back({c, na}); wsum += na; }
    }
    if (w.empty()) throw std::logic_error("gain/loss with no class to allocate it to");
    std::vector<JournalLine> lines{{acct::kUnallocatedGL, gain}};
    Money given{0};
    for (size_t i = 0; i < w.size(); ++i) {
      Money share = i + 1 < w.size() ? pro_rata(gain, w[i].second, wsum) : gain - given;
      given += share;
      lines.push_back({acct::gain_loss(w[i].first), -share});
    }
    ledger.post(d, "allocate gain/loss", std::move(lines));
  }

  // 3. Accrue the management fee for every calendar day since the last NAV
  //    (Friday -> Monday accrues three days), on post-allocation net assets.
  const int days = d - prev_nav_date;
  std::map<ClassId, Money> fees;
  for (auto& [c, t] : fund_.classes) {
    Money fee = accrued_fee(class_net_assets(c), t.fee_ppm, days);
    fees[c] = fee;
    ledger.post(d, "management fee accrual " + c, {{acct::fee_expense(c), fee}, {acct::kFeesPayable, -fee}});
  }
  fault_point("strike.after_fees");

  // 4. Strike NAV per unit, before today's dealing (forward pricing).
  std::vector<NavStruck> out;
  for (auto& [c, t] : fund_.classes) {
    Money na = class_net_assets(c);
    auto u = units_in_issue.count(c) ? units_in_issue.at(c) : Units{};
    Price nav;
    if (u.raw > 0)
      nav = nav_per_unit(na, u);
    else
      nav = last_nav.count(c) ? last_nav[c] : t.launch_nav;
    last_nav[c] = nav;
    out.push_back(NavStruck{c, d, nav, na, u, fees[c]});
  }
  prev_nav_date = d;
  return out;
}

// Keep `cash_buffer_bps` of net assets in cash after known outflows; invest
// any excess equally across securities in whole shares, or sell (largest
// position first) to cover a shortfall. A trade's cash amount is the change in
// that position's market value, so Investments stays exactly equal to
// sum(qty x price) and the reconciliation can check it to the cent.
void Accounting::rebalance(Date d) {
  Money na = fund_net_assets();
  Money buffer{div_round(i128(std::max<int64_t>(na.cents, 0)) * fund_.cash_buffer_bps, 10'000, Round::HalfUp)};
  Money available = ledger.balance(acct::kCash) + ledger.balance(acct::kRedsPayable) +
                    ledger.balance(acct::kFeesPayable);  // payables are negative
  auto trade = [&](const std::string& sec, int64_t qty) {
    const Price p = prices.at(sec);
    int64_t before = positions[sec];
    Money cost = market_value(before + qty, p) - market_value(before, p);
    positions[sec] = before + qty;
    ledger.post(d, (qty > 0 ? "buy " : "sell ") + sec, {{acct::kInvestments, cost}, {acct::kCash, -cost}});
    unsaved_trades.push_back(Trade{d, sec, qty, p, cost});
  };
  if (prices.empty()) return;
  if (available > buffer) {
    Money excess = available - buffer;
    Money per{excess.cents / static_cast<int64_t>(prices.size())};
    for (auto& [sec, p] : prices) {
      int64_t qty = div_round(i128(per.cents) * 100, p.raw, Round::Floor);
      if (qty > 0) trade(sec, qty);
    }
  } else if (available.cents < 0) {
    Money need = buffer - available;
    std::vector<std::pair<Money, std::string>> by_value;
    for (auto& [sec, qty] : positions)
      if (qty > 0) by_value.push_back({market_value(qty, prices.at(sec)), sec});
    std::sort(by_value.begin(), by_value.end(), [](auto& a, auto& b) {
      return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    for (auto& [mv, sec] : by_value) {
      if (need.cents <= 0) break;
      int64_t qty = std::min(positions[sec], div_round(i128(need.cents) * 100, prices.at(sec).raw, Round::Ceil));
      Money before = ledger.balance(acct::kCash);
      trade(sec, -qty);
      need -= ledger.balance(acct::kCash) - before;
    }
  }
}

}  // namespace fl

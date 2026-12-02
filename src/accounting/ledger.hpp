// Accounting bounded context: double-entry general ledger.
// Sign convention: debit = positive, credit = negative. Every entry must sum to
// zero, so the trial balance is zero by construction (the recon re-checks it
// from the database independently).
#pragma once
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/calendar.hpp"
#include "core/money.hpp"

namespace fl {

namespace acct {
inline const std::string kInvestments = "Investments";
inline const std::string kCash = "Cash";
inline const std::string kSubsReceivable = "SubscriptionsReceivable";
inline const std::string kRedsPayable = "RedemptionsPayable";
inline const std::string kFeesPayable = "FeesPayable";
inline const std::string kUnallocatedGL = "UnallocatedGainLoss";
inline std::string capital(const std::string& cls) { return "Capital:" + cls; }
inline std::string gain_loss(const std::string& cls) { return "GainLoss:" + cls; }
inline std::string fee_expense(const std::string& cls) { return "FeeExpense:" + cls; }
}  // namespace acct

struct JournalLine {
  std::string account;
  Money amount;  // + debit, - credit
};

struct JournalEntry {
  int64_t id = 0;
  Date date;
  std::string memo;
  std::vector<JournalLine> lines;
};

class Ledger {
 public:
  void post(Date d, std::string memo, std::vector<JournalLine> lines) {
    Money sum{0};
    for (auto& l : lines) sum += l.amount;
    if (sum.cents != 0) throw std::logic_error("unbalanced journal entry '" + memo + "': off by " + sum.str());
    std::erase_if(lines, [](const JournalLine& l) { return l.amount.cents == 0; });
    if (lines.empty()) return;
    for (auto& l : lines) balances_[l.account] += l.amount;
    unsaved_.push_back(JournalEntry{next_id_++, d, std::move(memo), std::move(lines)});
  }
  Money balance(const std::string& a) const {
    auto it = balances_.find(a);
    return it == balances_.end() ? Money{0} : it->second;
  }
  // Loading from storage.
  void restore(std::map<std::string, Money> balances, int64_t next_id) {
    balances_ = std::move(balances);
    next_id_ = next_id;
  }
  const std::map<std::string, Money>& balances() const { return balances_; }
  std::vector<JournalEntry>& unsaved() { return unsaved_; }

 private:
  std::map<std::string, Money> balances_;
  std::vector<JournalEntry> unsaved_;
  int64_t next_id_ = 1;
};

}  // namespace fl

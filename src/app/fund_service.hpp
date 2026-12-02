// Application layer: wires the two bounded contexts together and owns the
// units of work.
//
//  * submit()     — order intake. Thread-safe. Idempotent on client_id.
//                   Decides the dealing date (cut-off) and validates
//                   redemptions against units not already promised.
//  * close_dealing(D) — the cut-off barrier: after it returns, no new order
//                   can get dealing date <= D, and every order that already
//                   did is durably in the database.
//  * run_day(D)   — the daily cycle, one SQLite transaction:
//                   settle T+2 -> pay fees -> value + strike NAV -> deal at that
//                   NAV -> rebalance -> save.
#pragma once
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "accounting/accounting.hpp"
#include "store/store.hpp"
#include "ta/domain.hpp"

namespace fl {

struct OrderRequest {
  std::string client_id;
  InvestorId investor;
  ClassId cls;
  Side side = Side::Sub;
  int64_t qty = 0;  // SUB: cents, RED: units raw
};

struct SubmitResult {
  OrderId id = 0;
  OrderStatus status = OrderStatus::Rejected;
  Date dealing;
  std::string reason;
  bool duplicate = false;
};

enum class CommitMode {
  Direct,  // each order commits in its own transaction under the intake lock
  Group    // a writer thread commits queued orders in batches; submit() waits for its batch
};

struct ServiceOptions {
  Sync sync = Sync::Full;
  CommitMode mode = CommitMode::Direct;
  // Controls for the cut-off race experiment (both true in production):
  bool flush_on_close = true;   // close_dealing waits for queued orders to commit
  bool closed_guard = true;     // orders arriving after close never get a closed date
};

class FundService {
 public:
  static void create(const std::string& path, const Fund& fund);
  FundService(const std::string& path, ServiceOptions opt = {});
  ~FundService();
  FundService(const FundService&) = delete;
  FundService& operator=(const FundService&) = delete;

  SubmitResult submit(const OrderRequest& req, Timestamp now);
  void close_dealing(Date d);
  void run_day(Date d, const std::map<std::string, Price>& prices);

  std::optional<Date> last_run() const { return last_run_; }
  const Fund& fund() const { return fund_; }
  Store& store() { return store_; }
  Registry& registry() { return reg_; }
  Accounting& accounting() { return acc_; }
  std::mutex& mutex() { return mu_; }

 private:
  struct Pending {
    Order order;
    DomainEvent event;
    uint64_t seq;
  };
  void writer_loop();
  void wait_committed(uint64_t seq);

  ServiceOptions opt_;
  Store store_;
  Fund fund_;
  Registry reg_;
  Accounting acc_;

  std::mutex mu_;  // guards the domain state (registry, accounting, client index)
  std::unordered_map<std::string, std::pair<ClientOrderRef, uint64_t>> clients_;
  OrderId next_id_ = 1;
  std::optional<Date> last_run_;
  std::optional<Date> closed_through_;
  bool poisoned_ = false;  // a failed unit of work leaves memory ahead of the DB

  // Group commit.
  std::unique_ptr<Store> writer_store_;
  std::thread writer_;
  std::mutex qmu_;  // lock order: mu_ -> qmu_
  std::condition_variable q_cv_, done_cv_;
  std::deque<Pending> queue_;
  uint64_t enqueued_seq_ = 0, committed_seq_ = 0;
  bool stop_ = false;
  std::string writer_error_;
};

}  // namespace fl

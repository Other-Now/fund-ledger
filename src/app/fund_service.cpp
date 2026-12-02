#include "app/fund_service.hpp"

#include "core/fault.hpp"

namespace fl {

void FundService::create(const std::string& path, const Fund& fund) {
  Store s(path, Sync::Full);
  Tx tx(s.db);
  s.create_schema();
  s.save_fund(fund);
  tx.commit();
}

FundService::FundService(const std::string& path, ServiceOptions opt)
    : opt_(opt), store_(path, opt.sync), fund_(store_.load_fund()), acc_(fund_) {
  auto st = store_.load_state(fund_, reg_, acc_);
  for (auto& [cid, ref] : st.clients) clients_[cid] = {ref, 0};
  next_id_ = st.next_order_id;
  last_run_ = st.last_run;
  // Nothing can deal on or before launch day, or on a day already run.
  closed_through_ = st.last_run ? *st.last_run : fund_.launch;
  if (opt_.mode == CommitMode::Group) {
    writer_store_ = std::make_unique<Store>(path, opt.sync);
    writer_ = std::thread([this] { writer_loop(); });
  }
}

FundService::~FundService() {
  if (writer_.joinable()) {
    {
      std::lock_guard lk(qmu_);
      stop_ = true;
    }
    q_cv_.notify_all();
    writer_.join();
  }
}

SubmitResult FundService::submit(const OrderRequest& req, Timestamp now) {
  uint64_t seq = 0;
  SubmitResult res;
  {
    std::lock_guard lk(mu_);
    if (poisoned_) throw std::runtime_error("service state is behind the database; reopen it");
    if (auto it = clients_.find(req.client_id); it != clients_.end()) {
      // Idempotent retry: same answer as the first time, no new order.
      auto& [ref, s] = it->second;
      res = SubmitResult{ref.id, ref.status, ref.dealing, ref.reason, true};
      seq = s;
    } else {
      Timestamp received = now;
      Date dealing = fund_.dealing_date_for(received);
      if (opt_.closed_guard && closed_through_ && dealing <= *closed_through_) {
        // The window this order was aimed at has already closed: it was
        // received (by us) after that cut-off, so record it that way.
        received = std::max(received, Timestamp::at(*closed_through_, 0, 0, fund_.cutoff_secs));
        dealing = fund_.dealing_date_for(received);
      }
      std::string reason;
      if (!fund_.classes.count(req.cls))
        reason = "unknown share class";
      else if (req.qty <= 0)
        reason = "quantity must be positive";
      else if (req.side == Side::Red && Units{req.qty} > reg_.available(req.investor, req.cls))
        reason = "insufficient units";

      Order o;
      if (reason.empty()) {
        o = Order::accept(next_id_++, req.client_id, req.investor, req.cls, req.side, req.qty, received, dealing);
        if (o.side == Side::Red) reg_.pending_red[{o.investor, o.cls}] += Units{o.qty};
      } else {
        o.id = next_id_++; o.client_id = req.client_id; o.investor = req.investor; o.cls = req.cls;
        o.side = req.side; o.qty = req.qty; o.received = received; o.dealing = dealing;
        o.status = OrderStatus::Rejected; o.reject_reason = reason;
      }
      DomainEvent ev = o.status == OrderStatus::Rejected
                           ? DomainEvent{OrderRejected{o.client_id, reason}}
                           : DomainEvent{OrderAccepted{o.id, o.client_id, o.investor, o.cls, o.side, o.qty,
                                                       o.received, o.dealing}};
      res = SubmitResult{o.id, o.status, o.dealing, reason, false};
      if (opt_.mode == CommitMode::Direct) {
        try {
          Tx tx(store_.db);
          store_.insert_order(o);
          fault_point("intake.after_insert");
          store_.insert_events({ev});
          tx.commit();
        } catch (...) {
          poisoned_ = true;
          throw;
        }
      } else {
        std::lock_guard ql(qmu_);
        seq = ++enqueued_seq_;
        queue_.push_back(Pending{std::move(o), std::move(ev), seq});
        q_cv_.notify_one();
      }
      clients_[req.client_id] = {ClientOrderRef{res.id, res.status, res.dealing, reason}, seq};
    }
  }
  if (seq) wait_committed(seq);  // acknowledge only once durable
  return res;
}

void FundService::writer_loop() {
  for (;;) {
    std::deque<Pending> batch;
    {
      std::unique_lock lk(qmu_);
      q_cv_.wait(lk, [&] { return stop_ || !queue_.empty(); });
      if (queue_.empty()) return;
      batch.swap(queue_);
    }
    try {
      Tx tx(writer_store_->db);
      std::vector<DomainEvent> evs;
      for (auto& p : batch) {
        writer_store_->insert_order(p.order);
        evs.push_back(p.event);
      }
      fault_point("intake.group_before_commit");
      writer_store_->insert_events(evs);
      tx.commit();
    } catch (const std::exception& e) {
      std::lock_guard lk(qmu_);
      writer_error_ = e.what();
      done_cv_.notify_all();
      return;
    }
    {
      std::lock_guard lk(qmu_);
      committed_seq_ = batch.back().seq;
    }
    done_cv_.notify_all();
  }
}

void FundService::wait_committed(uint64_t seq) {
  std::unique_lock lk(qmu_);
  done_cv_.wait(lk, [&] { return committed_seq_ >= seq || !writer_error_.empty(); });
  if (committed_seq_ < seq) throw std::runtime_error("order not committed: " + writer_error_);
}

void FundService::close_dealing(Date d) {
  uint64_t seq = 0;
  {
    std::lock_guard lk(mu_);
    if (!closed_through_ || d > *closed_through_) closed_through_ = d;
    std::lock_guard ql(qmu_);
    seq = enqueued_seq_;
  }
  if (opt_.flush_on_close && seq) wait_committed(seq);
}

void FundService::run_day(Date d, const std::map<std::string, Price>& prices) {
  close_dealing(d);
  std::lock_guard lk(mu_);
  if (poisoned_) throw std::runtime_error("service state is behind the database; reopen it");
  if (last_run_ && d <= *last_run_) return;  // already done (resume after a crash)
  if (!fund_.calendar.is_business(d)) throw std::invalid_argument(d.str() + " is not a business day");
  try {
    Tx tx(store_.db);
    EventBus bus;
    bus.subscribe<OrderPriced>([&](const OrderPriced& e) { acc_.on_priced(e); });
    bus.subscribe<OrderSettled>([&](const OrderSettled& e) { acc_.on_settled(e); });

    // 1. Valuation point: pay last month's fees, value, accrue, strike NAV.
    acc_.pay_fees_if_new_month(d);
    auto navs = acc_.strike(d, prices, reg_.units_by_class());
    std::map<ClassId, NavStruck> nav_of;
    for (auto& n : navs) {
      auto& c = reg_.classes.at(n.cls);
      c.last_nav = n.nav;
      c.last_nav_date = d;
      nav_of.emplace(n.cls, n);
      bus.publish(n);
    }
    fault_point("day.after_strike");

    // 2. Dealing: every order whose window is today, at today's NAV.
    for (auto& o : store_.orders_dealing_on(d)) {
      auto ev = o.price(nav_of.at(o.cls), fund_);
      reg_.apply(o);
      store_.update_order(o);
      bus.publish(ev);
    }
    fault_point("day.after_dealing");

    // 3. Settlement of orders dealt settle_lag business days ago (after
    //    dealing, so a T+0 order settles the day it deals). Cash moves
    //    against receivables/payables: no effect on NAV.
    for (auto& o : store_.orders_settling_on(d)) {
      auto ev = o.settle_on(d);
      store_.update_order(o);
      bus.publish(ev);
    }
    fault_point("day.after_settle");

    // 4. Invest / raise cash, then persist everything in the same transaction.
    acc_.rebalance(d);
    store_.save_day(d, reg_, acc_, navs, prices);
    store_.insert_events(bus.outbox());
    fault_point("day.before_commit");
    tx.commit();
    last_run_ = d;
  } catch (...) {
    poisoned_ = true;
    throw;
  }
}

}  // namespace fl

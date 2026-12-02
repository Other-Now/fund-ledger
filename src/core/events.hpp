// Domain events: the published language between the two bounded contexts.
//
//   Transfer agency (TA) ──OrderPriced / OrderSettled──▶ Accounting
//   Accounting           ──NavStruck─────────────────────▶ TA
//
// Accounting never sees investor ids; TA never sees the ledger. Every event is
// also written to the `events` outbox table in the same transaction as the
// state change that produced it.
#pragma once
#include <functional>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <variant>
#include <vector>

#include "core/calendar.hpp"
#include "core/money.hpp"

namespace fl {

using OrderId = int64_t;
using ClassId = std::string;
using InvestorId = std::string;

enum class Side { Sub, Red };
inline const char* side_str(Side s) { return s == Side::Sub ? "SUB" : "RED"; }

struct OrderAccepted {
  OrderId id; std::string client_id; InvestorId investor; ClassId cls; Side side;
  int64_t qty;  // Money cents for SUB, Units raw for RED
  Timestamp received; Date dealing;
};
struct OrderRejected { std::string client_id; std::string reason; };
struct NavStruck {
  ClassId cls; Date date; Price nav; Money net_assets; Units units; Money fee;
};
struct OrderPriced {
  OrderId id; ClassId cls; Side side; Date dealing; Price nav;
  Units units; Money amount; Money residual; Date settle;
};
struct OrderSettled { OrderId id; ClassId cls; Side side; Money amount; Date date; };

using DomainEvent = std::variant<OrderAccepted, OrderRejected, NavStruck, OrderPriced, OrderSettled>;

std::string event_type(const DomainEvent& e);
std::string event_payload(const DomainEvent& e);  // key=value text for the outbox

// Synchronous in-process bus. Handlers run in publish order on the caller's
// thread, inside the caller's transaction. Published events are also kept in
// `outbox()` until the unit of work saves them.
class EventBus {
 public:
  template <class E>
  void subscribe(std::function<void(const E&)> fn) {
    handlers_[std::type_index(typeid(E))].push_back(
        [fn = std::move(fn)](const DomainEvent& e) { fn(std::get<E>(e)); });
  }
  void publish(DomainEvent e) {
    outbox_.push_back(e);
    auto it = handlers_.find(std::visit([](auto& x) { return std::type_index(typeid(x)); }, e));
    if (it != handlers_.end())
      for (auto& h : it->second) h(e);
  }
  std::vector<DomainEvent>& outbox() { return outbox_; }

 private:
  std::unordered_map<std::type_index, std::vector<std::function<void(const DomainEvent&)>>> handlers_;
  std::vector<DomainEvent> outbox_;
};

}  // namespace fl

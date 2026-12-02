// Transfer-agency bounded context: orders, investor holdings, share-class
// register. Each class is an aggregate root that guards its own invariants;
// the application layer only calls these methods, never pokes fields.
#pragma once
#include <map>
#include <stdexcept>
#include <string>
#include <utility>

#include "core/events.hpp"
#include "fund/fund.hpp"

namespace fl {

struct DomainError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

enum class OrderStatus { Accepted, Rejected, Priced, Settled };
const char* status_str(OrderStatus s);
OrderStatus status_from(const std::string& s);

// Order aggregate. Lifecycle: Accepted -> Priced (at its dealing date's NAV)
// -> Settled (T+settle_lag). Rejected is terminal.
class Order {
 public:
  OrderId id = 0;
  std::string client_id;  // idempotency key supplied by the distributor
  InvestorId investor;
  ClassId cls;
  Side side = Side::Sub;
  int64_t qty = 0;  // SUB: Money cents to invest. RED: Units raw to sell.
  Timestamp received;
  Date dealing;
  OrderStatus status = OrderStatus::Accepted;
  std::string reject_reason;
  // Filled when priced:
  Price nav;
  Units units;
  Money amount;  // cash: received for SUB, paid out for RED
  Date settle;

  static Order accept(OrderId id, std::string client_id, InvestorId inv, ClassId cls, Side side, int64_t qty,
                      Timestamp received, Date dealing) {
    if (qty <= 0) throw DomainError("order quantity must be positive");
    Order o;
    o.id = id; o.client_id = std::move(client_id); o.investor = std::move(inv); o.cls = std::move(cls);
    o.side = side; o.qty = qty; o.received = received; o.dealing = dealing;
    return o;
  }

  // Forward-pricing guard: an order may only be priced with the NAV struck
  // for its own class on its own dealing date. Anything else is a bug.
  OrderPriced price(const NavStruck& nav, const Fund& fund) {
    if (status != OrderStatus::Accepted) throw DomainError("order " + std::to_string(id) + " is not awaiting pricing");
    if (nav.cls != cls) throw DomainError("NAV for class " + nav.cls + " applied to class " + cls);
    if (nav.date != dealing)
      throw DomainError("order " + std::to_string(id) + " deals on " + dealing.str() + ", NAV is for " + nav.date.str());
    this->nav = nav.nav;
    Money residual{0};
    if (side == Side::Sub) {
      amount = Money{qty};
      units = units_for(amount, nav.nav);
      residual = amount - value_of(units, nav.nav);
    } else {
      units = Units{qty};
      amount = value_of(units, nav.nav);
    }
    settle = fund.settle_date_for(dealing);
    status = OrderStatus::Priced;
    return OrderPriced{id, cls, side, dealing, nav.nav, units, amount, residual, settle};
  }

  OrderSettled settle_on(Date d) {
    if (status != OrderStatus::Priced) throw DomainError("order " + std::to_string(id) + " is not priced");
    if (d != settle) throw DomainError("order " + std::to_string(id) + " settles on " + settle.str());
    status = OrderStatus::Settled;
    return OrderSettled{id, cls, side, amount, d};
  }
};

// InvestorHolding aggregate: one investor's units in one class.
class InvestorHolding {
 public:
  InvestorId investor;
  ClassId cls;
  Units units;
  bool dirty = false;

  void credit(Units u) { units += u; dirty = true; }
  void debit(Units u) {
    if (u > units) throw DomainError("holding " + investor + "/" + cls + " has " + units.str() + ", cannot remove " + u.str());
    units -= u;
    dirty = true;
  }
};

// ShareClass aggregate (TA view): units in issue and the last NAV struck.
class ShareClass {
 public:
  ClassId id;
  Units outstanding;
  Price last_nav;
  Date last_nav_date;

  void issue(Units u) { outstanding += u; }
  void cancel(Units u) {
    if (u > outstanding) throw DomainError("class " + id + ": cancelling more units than in issue");
    outstanding -= u;
  }
};

// The register: all holdings and classes plus units already promised to
// accepted-but-unpriced redemptions (so two redemptions can't both spend the
// same units).
class Registry {
 public:
  std::map<ClassId, ShareClass> classes;
  std::map<std::pair<InvestorId, ClassId>, InvestorHolding> holdings;
  std::map<std::pair<InvestorId, ClassId>, Units> pending_red;

  InvestorHolding& holding(const InvestorId& inv, const ClassId& cls) {
    auto [it, fresh] = holdings.try_emplace({inv, cls});
    if (fresh) { it->second.investor = inv; it->second.cls = cls; }
    return it->second;
  }
  Units available(const InvestorId& inv, const ClassId& cls) const {
    auto h = holdings.find({inv, cls});
    auto p = pending_red.find({inv, cls});
    return (h == holdings.end() ? Units{} : h->second.units) - (p == pending_red.end() ? Units{} : p->second);
  }
  std::map<ClassId, Units> units_by_class() const {
    std::map<ClassId, Units> m;
    for (auto& [id, c] : classes) m[id] = c.outstanding;
    return m;
  }

  // Apply a priced order to holdings and the class register.
  void apply(const Order& o) {
    auto& h = holding(o.investor, o.cls);
    auto& c = classes.at(o.cls);
    if (o.side == Side::Sub) {
      h.credit(o.units);
      c.issue(o.units);
    } else {
      h.debit(o.units);
      c.cancel(o.units);
      pending_red[{o.investor, o.cls}] -= o.units;
    }
  }
};

}  // namespace fl

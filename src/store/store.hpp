// Repositories over SQLite. Money, units and prices are stored as INTEGER
// (cents / 1e-4) so SQL reconciliation is exact. Dates are ISO text.
// None of these methods opens a transaction: the caller owns the unit of work.
#pragma once
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "accounting/accounting.hpp"
#include "core/events.hpp"
#include "store/sqlite.hpp"
#include "ta/domain.hpp"

namespace fl {

struct ClientOrderRef {
  OrderId id;
  OrderStatus status;
  Date dealing;
  std::string reason;
};

class Store {
 public:
  Store(const std::string& path, Sync sync) : db(path, sync) {}
  Db db;

  void create_schema();
  void save_fund(const Fund& f);
  Fund load_fund();

  struct State {
    std::unordered_map<std::string, ClientOrderRef> clients;
    OrderId next_order_id = 1;
    std::optional<Date> last_run;
  };
  State load_state(const Fund& f, Registry& reg, Accounting& acc);

  void insert_order(const Order& o);
  void update_order(const Order& o);
  std::vector<Order> orders_dealing_on(Date d);  // ACCEPTED, dealing_date = d
  std::vector<Order> orders_settling_on(Date d);  // PRICED, settle_date = d
  std::vector<Order> all_orders();
  void insert_events(const std::vector<DomainEvent>& evs);

  // Everything the daily cycle changed, then marks the day done.
  void save_day(Date d, Registry& reg, Accounting& acc, const std::vector<NavStruck>& navs,
                const std::map<std::string, Price>& prices);
  std::optional<Date> last_run();
};

}  // namespace fl

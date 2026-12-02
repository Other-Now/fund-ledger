#include "app/scenario.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace fl {

namespace {

std::vector<std::vector<std::string>> read_csv(const std::string& path, bool required = true) {
  std::ifstream in(path);
  if (!in) {
    if (required) throw std::runtime_error("cannot open " + path);
    return {};
  }
  std::vector<std::vector<std::string>> rows;
  std::string line;
  bool header = true;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    if (header) { header = false; continue; }
    std::vector<std::string> f;
    std::stringstream ss(line);
    std::string cell;
    while (std::getline(ss, cell, ',')) f.push_back(cell);
    rows.push_back(std::move(f));
  }
  return rows;
}

int parse_hms(const std::string& s) {
  Timestamp t = Timestamp::parse("1970-01-01T" + s);
  return t.seconds_of_day();
}

}  // namespace

Scenario load_scenario(const std::string& dir) {
  Scenario sc;
  std::map<std::string, std::string> kv;
  for (auto& r : read_csv(dir + "/fund.csv")) kv[r.at(0)] = r.at(1);
  sc.fund.name = kv.at("name");
  sc.fund.launch = Date::parse(kv.at("launch"));
  sc.fund.cutoff_secs = parse_hms(kv.at("cutoff"));
  sc.fund.settle_lag = std::stoi(kv.at("settle_lag"));
  sc.fund.cash_buffer_bps = std::stoll(kv.at("cash_buffer_bps"));
  std::set<Date> hol;
  for (auto& r : read_csv(dir + "/holidays.csv", false)) hol.insert(Date::parse(r.at(0)));
  sc.fund.calendar = Calendar(std::move(hol));
  for (auto& r : read_csv(dir + "/classes.csv"))
    sc.fund.classes[r.at(0)] = ShareClassTerms{r.at(0), r.at(1), std::stoll(r.at(2)), Price::parse(r.at(3))};
  for (auto& r : read_csv(dir + "/prices.csv")) sc.prices[Date::parse(r.at(0))][r.at(1)] = Price::parse(r.at(2));
  for (auto& r : read_csv(dir + "/orders.csv")) {
    ScenarioOrder o;
    o.req.client_id = r.at(0);
    o.req.investor = r.at(1);
    o.req.cls = r.at(2);
    o.req.side = r.at(3) == "SUB" ? Side::Sub : Side::Red;
    o.req.qty = o.req.side == Side::Sub ? Money::parse(r.at(4)).cents : Units::parse(r.at(4)).raw;
    o.received = Timestamp::parse(r.at(5));
    sc.orders.push_back(std::move(o));
  }
  std::stable_sort(sc.orders.begin(), sc.orders.end(),
                   [](const ScenarioOrder& a, const ScenarioOrder& b) { return a.received < b.received; });
  return sc;
}

void replay(FundService& svc, const Scenario& sc, std::optional<Date> until) {
  const Fund& f = svc.fund();
  if (sc.prices.empty()) return;
  Date last = sc.prices.rbegin()->first;
  if (until && *until < last) last = *until;
  size_t i = 0;
  for (Date d = f.calendar.next_business(f.launch); d <= last; d = f.calendar.next_business(d)) {
    Timestamp batch_at = Timestamp::at(d, 0, 0, f.cutoff_secs);
    for (; i < sc.orders.size() && sc.orders[i].received < batch_at; ++i)
      svc.submit(sc.orders[i].req, sc.orders[i].received);
    auto p = sc.prices.find(d);
    if (p == sc.prices.end()) throw std::runtime_error("no prices for business day " + d.str());
    svc.run_day(d, p->second);
  }
}

void export_results(Store& store, const std::string& dir) {
  {
    std::ofstream out(dir + "/navs.csv");
    out << "date,class,nav,net_assets,units,fee\n";
    Stmt q(store.db, "SELECT date, class_id, nav, net_assets, units, fee FROM navs ORDER BY date, class_id");
    while (q.step())
      out << q.text(0) << ',' << q.text(1) << ',' << Price{q.i64(2)}.str() << ',' << Money{q.i64(3)}.str() << ','
          << Units{q.i64(4)}.str() << ',' << Money{q.i64(5)}.str() << '\n';
  }
  {
    std::ofstream out(dir + "/orders.csv");
    out << "client_id,status,dealing_date,nav,units,amount,settle_date\n";
    auto orders = store.all_orders();
    std::sort(orders.begin(), orders.end(), [](auto& a, auto& b) { return a.client_id < b.client_id; });
    for (auto& o : orders) {
      out << o.client_id << ',' << status_str(o.status) << ',' << o.dealing.str() << ',';
      if (o.status == OrderStatus::Priced || o.status == OrderStatus::Settled)
        out << o.nav.str() << ',' << o.units.str() << ',' << o.amount.str() << ',' << o.settle.str();
      else
        out << ",,,";
      out << '\n';
    }
  }
}

}  // namespace fl

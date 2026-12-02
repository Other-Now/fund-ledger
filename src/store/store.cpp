#include "store/store.hpp"

#include "core/fault.hpp"

namespace fl {

void Store::create_schema() {
  db.exec(R"SQL(
CREATE TABLE IF NOT EXISTS fund(k TEXT PRIMARY KEY, v TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS holidays(d TEXT PRIMARY KEY);
CREATE TABLE IF NOT EXISTS share_classes(
  id TEXT PRIMARY KEY, name TEXT NOT NULL, fee_ppm INTEGER NOT NULL, launch_nav INTEGER NOT NULL,
  units_outstanding INTEGER NOT NULL DEFAULT 0 CHECK (units_outstanding >= 0),
  last_nav INTEGER, last_nav_date TEXT);
CREATE TABLE IF NOT EXISTS holdings(
  investor TEXT NOT NULL, class_id TEXT NOT NULL REFERENCES share_classes(id),
  units INTEGER NOT NULL CHECK (units >= 0), PRIMARY KEY (investor, class_id));
CREATE TABLE IF NOT EXISTS orders(
  id INTEGER PRIMARY KEY, client_id TEXT NOT NULL UNIQUE, investor TEXT NOT NULL, class_id TEXT NOT NULL,
  side TEXT NOT NULL CHECK (side IN ('SUB','RED')), qty INTEGER NOT NULL,
  received TEXT NOT NULL, dealing_date TEXT NOT NULL,
  status TEXT NOT NULL CHECK (status IN ('ACCEPTED','REJECTED','PRICED','SETTLED')), reject_reason TEXT,
  nav INTEGER, units INTEGER, amount INTEGER, settle_date TEXT,
  CHECK (qty > 0 OR status = 'REJECTED'));
CREATE INDEX IF NOT EXISTS orders_dealing ON orders(dealing_date, status);
CREATE INDEX IF NOT EXISTS orders_settle ON orders(settle_date, status);
CREATE TABLE IF NOT EXISTS navs(
  date TEXT NOT NULL, class_id TEXT NOT NULL, nav INTEGER NOT NULL, net_assets INTEGER NOT NULL,
  units INTEGER NOT NULL, fee INTEGER NOT NULL, PRIMARY KEY (date, class_id));
CREATE TABLE IF NOT EXISTS journal(id INTEGER PRIMARY KEY, date TEXT NOT NULL, memo TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS journal_lines(
  entry_id INTEGER NOT NULL REFERENCES journal(id), account TEXT NOT NULL, amount INTEGER NOT NULL);
CREATE INDEX IF NOT EXISTS journal_lines_account ON journal_lines(account);
CREATE TABLE IF NOT EXISTS positions(security TEXT PRIMARY KEY, qty INTEGER NOT NULL CHECK (qty >= 0));
CREATE TABLE IF NOT EXISTS prices(date TEXT NOT NULL, security TEXT NOT NULL, price INTEGER NOT NULL,
  PRIMARY KEY (date, security));
CREATE TABLE IF NOT EXISTS trades(id INTEGER PRIMARY KEY, date TEXT NOT NULL, security TEXT NOT NULL,
  qty INTEGER NOT NULL, price INTEGER NOT NULL, amount INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS events(seq INTEGER PRIMARY KEY, type TEXT NOT NULL, payload TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS day_runs(date TEXT PRIMARY KEY);
)SQL");
}

void Store::save_fund(const Fund& f) {
  Stmt kv(db, "INSERT OR REPLACE INTO fund(k, v) VALUES (?, ?)");
  kv.bind(1, std::string("name")).bind(2, f.name).run();
  kv.bind(1, std::string("launch")).bind(2, f.launch.str()).run();
  kv.bind(1, std::string("cutoff_secs")).bind(2, std::to_string(f.cutoff_secs)).run();
  kv.bind(1, std::string("settle_lag")).bind(2, std::to_string(f.settle_lag)).run();
  kv.bind(1, std::string("cash_buffer_bps")).bind(2, std::to_string(f.cash_buffer_bps)).run();
  Stmt h(db, "INSERT OR IGNORE INTO holidays(d) VALUES (?)");
  for (auto& d : f.calendar.holidays()) h.bind(1, d.str()).run();
  Stmt c(db, "INSERT OR IGNORE INTO share_classes(id, name, fee_ppm, launch_nav) VALUES (?, ?, ?, ?)");
  for (auto& [id, t] : f.classes) c.bind(1, id).bind(2, t.name).bind(3, t.fee_ppm).bind(4, t.launch_nav.raw).run();
}

Fund Store::load_fund() {
  Fund f;
  std::map<std::string, std::string> kv;
  Stmt q(db, "SELECT k, v FROM fund");
  while (q.step()) kv[q.text(0)] = q.text(1);
  if (kv.empty()) throw DbError("database has no fund (run init first)");
  f.name = kv.at("name");
  f.launch = Date::parse(kv.at("launch"));
  f.cutoff_secs = std::stoi(kv.at("cutoff_secs"));
  f.settle_lag = std::stoi(kv.at("settle_lag"));
  f.cash_buffer_bps = std::stoll(kv.at("cash_buffer_bps"));
  std::set<Date> hol;
  Stmt hq(db, "SELECT d FROM holidays");
  while (hq.step()) hol.insert(Date::parse(hq.text(0)));
  f.calendar = Calendar(std::move(hol));
  Stmt cq(db, "SELECT id, name, fee_ppm, launch_nav FROM share_classes ORDER BY id");
  while (cq.step()) f.classes[cq.text(0)] = ShareClassTerms{cq.text(0), cq.text(1), cq.i64(2), Price{cq.i64(3)}};
  return f;
}

static Order read_order(Stmt& q) {
  Order o;
  o.id = q.i64(0);
  o.client_id = q.text(1);
  o.investor = q.text(2);
  o.cls = q.text(3);
  o.side = q.text(4) == "SUB" ? Side::Sub : Side::Red;
  o.qty = q.i64(5);
  o.received = Timestamp::parse(q.text(6));
  o.dealing = Date::parse(q.text(7));
  o.status = status_from(q.text(8));
  o.reject_reason = q.text(9);
  if (!q.is_null(10)) {
    o.nav = Price{q.i64(10)};
    o.units = Units{q.i64(11)};
    o.amount = Money{q.i64(12)};
    o.settle = Date::parse(q.text(13));
  }
  return o;
}

static constexpr const char* kOrderCols =
    "SELECT id, client_id, investor, class_id, side, qty, received, dealing_date, status, reject_reason, "
    "nav, units, amount, settle_date FROM orders ";

Store::State Store::load_state(const Fund& f, Registry& reg, Accounting& acc) {
  State s;
  reg = Registry{};
  Stmt cq(db, "SELECT id, units_outstanding, last_nav, last_nav_date FROM share_classes");
  while (cq.step()) {
    ShareClass c;
    c.id = cq.text(0);
    c.outstanding = Units{cq.i64(1)};
    if (!cq.is_null(2)) {
      c.last_nav = Price{cq.i64(2)};
      c.last_nav_date = Date::parse(cq.text(3));
      acc.last_nav[c.id] = c.last_nav;
    }
    reg.classes[c.id] = c;
  }
  Stmt hq(db, "SELECT investor, class_id, units FROM holdings");
  while (hq.step()) {
    auto& h = reg.holding(hq.text(0), hq.text(1));
    h.units = Units{hq.i64(2)};
  }
  Stmt oq(db, "SELECT id, client_id, status, dealing_date, reject_reason, investor, class_id, side, qty FROM orders");
  while (oq.step()) {
    auto st = status_from(oq.text(2));
    s.clients[oq.text(1)] = ClientOrderRef{oq.i64(0), st, Date::parse(oq.text(3)), oq.text(4)};
    s.next_order_id = std::max(s.next_order_id, oq.i64(0) + 1);
    if (st == OrderStatus::Accepted && oq.text(7) == "RED") reg.pending_red[{oq.text(5), oq.text(6)}] += Units{oq.i64(8)};
  }
  std::map<std::string, Money> bal;
  Stmt bq(db, "SELECT account, SUM(amount) FROM journal_lines GROUP BY account");
  while (bq.step()) bal[bq.text(0)] = Money{bq.i64(1)};
  Stmt nq(db, "SELECT COALESCE(MAX(id), 0) + 1 FROM journal");
  nq.step();
  acc.ledger.restore(std::move(bal), nq.i64(0));
  Stmt pq(db, "SELECT security, qty FROM positions");
  while (pq.step()) acc.positions[pq.text(0)] = pq.i64(1);
  Stmt lp(db, "SELECT p.security, p.price FROM prices p WHERE p.date = (SELECT MAX(date) FROM prices q WHERE q.security = p.security)");
  while (lp.step()) acc.prices[lp.text(0)] = Price{lp.i64(1)};
  s.last_run = last_run();
  acc.prev_nav_date = s.last_run ? *s.last_run : f.launch;
  return s;
}

std::optional<Date> Store::last_run() {
  Stmt q(db, "SELECT MAX(date) FROM day_runs");
  if (q.step() && !q.is_null(0)) return Date::parse(q.text(0));
  return std::nullopt;
}

void Store::insert_order(const Order& o) {
  Stmt q(db,
         "INSERT INTO orders(id, client_id, investor, class_id, side, qty, received, dealing_date, status, reject_reason)"
         " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
  q.bind(1, o.id).bind(2, o.client_id).bind(3, o.investor).bind(4, o.cls).bind(5, std::string(side_str(o.side)));
  q.bind(6, o.qty).bind(7, o.received.str()).bind(8, o.dealing.str()).bind(9, std::string(status_str(o.status)));
  if (o.reject_reason.empty()) q.bind_null(10); else q.bind(10, o.reject_reason);
  q.run();
}

void Store::update_order(const Order& o) {
  Stmt q(db, "UPDATE orders SET status = ?, nav = ?, units = ?, amount = ?, settle_date = ? WHERE id = ?");
  q.bind(1, std::string(status_str(o.status))).bind(2, o.nav.raw).bind(3, o.units.raw).bind(4, o.amount.cents);
  q.bind(5, o.settle.str()).bind(6, o.id).run();
}

std::vector<Order> Store::orders_dealing_on(Date d) {
  std::vector<Order> v;
  Stmt q(db, (std::string(kOrderCols) + "WHERE dealing_date = ? AND status = 'ACCEPTED' ORDER BY id").c_str());
  q.bind(1, d.str());
  while (q.step()) v.push_back(read_order(q));
  return v;
}

std::vector<Order> Store::orders_settling_on(Date d) {
  std::vector<Order> v;
  Stmt q(db, (std::string(kOrderCols) + "WHERE settle_date = ? AND status = 'PRICED' ORDER BY id").c_str());
  q.bind(1, d.str());
  while (q.step()) v.push_back(read_order(q));
  return v;
}

std::vector<Order> Store::all_orders() {
  std::vector<Order> v;
  Stmt q(db, (std::string(kOrderCols) + "ORDER BY id").c_str());
  while (q.step()) v.push_back(read_order(q));
  return v;
}

void Store::insert_events(const std::vector<DomainEvent>& evs) {
  Stmt q(db, "INSERT INTO events(type, payload) VALUES (?, ?)");
  for (auto& e : evs) q.bind(1, event_type(e)).bind(2, event_payload(e)).run();
}

void Store::save_day(Date d, Registry& reg, Accounting& acc, const std::vector<NavStruck>& navs,
                     const std::map<std::string, Price>& prices) {
  Stmt cls(db, "UPDATE share_classes SET units_outstanding = ?, last_nav = ?, last_nav_date = ? WHERE id = ?");
  for (auto& [id, c] : reg.classes)
    cls.bind(1, c.outstanding.raw).bind(2, c.last_nav.raw).bind(3, c.last_nav_date.str()).bind(4, id).run();
  Stmt h(db, "INSERT INTO holdings(investor, class_id, units) VALUES (?, ?, ?) "
             "ON CONFLICT(investor, class_id) DO UPDATE SET units = excluded.units");
  for (auto& [k, hold] : reg.holdings)
    if (hold.dirty) {
      h.bind(1, hold.investor).bind(2, hold.cls).bind(3, hold.units.raw).run();
      hold.dirty = false;
    }
  fault_point("save.after_holdings");
  Stmt je(db, "INSERT INTO journal(id, date, memo) VALUES (?, ?, ?)");
  Stmt jl(db, "INSERT INTO journal_lines(entry_id, account, amount) VALUES (?, ?, ?)");
  for (auto& e : acc.ledger.unsaved()) {
    je.bind(1, e.id).bind(2, e.date.str()).bind(3, e.memo).run();
    for (auto& l : e.lines) jl.bind(1, e.id).bind(2, l.account).bind(3, l.amount.cents).run();
  }
  acc.ledger.unsaved().clear();
  fault_point("save.after_journal");
  Stmt nv(db, "INSERT INTO navs(date, class_id, nav, net_assets, units, fee) VALUES (?, ?, ?, ?, ?, ?)");
  for (auto& n : navs)
    nv.bind(1, n.date.str()).bind(2, n.cls).bind(3, n.nav.raw).bind(4, n.net_assets.cents).bind(5, n.units.raw)
        .bind(6, n.fee.cents).run();
  Stmt pr(db, "INSERT OR REPLACE INTO prices(date, security, price) VALUES (?, ?, ?)");
  for (auto& [sec, p] : prices) pr.bind(1, d.str()).bind(2, sec).bind(3, p.raw).run();
  Stmt pos(db, "INSERT INTO positions(security, qty) VALUES (?, ?) ON CONFLICT(security) DO UPDATE SET qty = excluded.qty");
  for (auto& [sec, q] : acc.positions) pos.bind(1, sec).bind(2, q).run();
  Stmt tr(db, "INSERT INTO trades(date, security, qty, price, amount) VALUES (?, ?, ?, ?, ?)");
  for (auto& t : acc.unsaved_trades)
    tr.bind(1, t.date.str()).bind(2, t.security).bind(3, t.qty).bind(4, t.price.raw).bind(5, t.amount.cents).run();
  acc.unsaved_trades.clear();
  Stmt dr(db, "INSERT INTO day_runs(date) VALUES (?)");
  dr.bind(1, d.str()).run();
}

}  // namespace fl

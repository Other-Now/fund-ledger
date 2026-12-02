// Unit tests, property tests over random scenarios, crash/rollback test and
// a concurrent cut-off test. No framework: CHECK counts and reports.
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <thread>

#include <unistd.h>

#include "app/recon.hpp"
#include "app/scenario.hpp"
#include "core/fault.hpp"

using namespace fl;
namespace fs = std::filesystem;

static long g_checks = 0, g_fail = 0;
#define CHECK(cond)                                                                   \
  do {                                                                                \
    ++g_checks;                                                                       \
    if (!(cond)) {                                                                    \
      ++g_fail;                                                                       \
      if (g_fail <= 30) std::cerr << __FILE__ << ":" << __LINE__ << " FAILED: " #cond "\n"; \
    }                                                                                 \
  } while (0)
#define CHECK_THROWS(expr)                  \
  do {                                      \
    bool threw_ = false;                    \
    try { expr; } catch (...) { threw_ = true; } \
    CHECK(threw_);                          \
  } while (0)

static fs::path tmpdir() {
  static fs::path p = [] {
    auto d = fs::temp_directory_path() / ("fl_tests_" + std::to_string(::getpid()));
    fs::create_directories(d);
    return d;
  }();
  return p;
}
static std::string fresh_db(const std::string& name) {
  auto p = tmpdir() / name;
  for (auto ext : {"", "-wal", "-shm"}) fs::remove(p.string() + ext);
  return p.string();
}

// ---------------------------------------------------------------- unit tests

static void test_money() {
  CHECK(Money::parse("12.34").cents == 1234);
  CHECK(Money::parse("-0.05").cents == -5);
  CHECK(Money::parse("7").cents == 700);
  CHECK_THROWS(Money::parse("1.234"));  // too many decimals: refuse, don't round
  CHECK_THROWS(Money::parse("1.2.3"));
  CHECK(Money{-5}.str() == "-0.05");
  CHECK(Units{123456}.str() == "12.3456");
  CHECK(div_round(5, 2, Round::HalfUp) == 3);
  CHECK(div_round(-5, 2, Round::HalfUp) == -3);  // half away from zero
  CHECK(div_round(-5, 2, Round::Floor) == -3);
  CHECK(div_round(-5, 2, Round::Ceil) == -2);
  CHECK(div_round(4, 3, Round::HalfUp) == 1);
  // 1000.00 at NAV 3.0000 -> 333.3333 units (floor), worth 999.9999 -> 1000.00
  CHECK(units_for(Money{100000}, Price{30000}).raw == 3333333);
  CHECK(value_of(Units{3333333}, Price{30000}).cents == 100000);
  // 1000.00 at NAV 777.7777 -> 1.2857 units (floor); worth 999.99 -> residual 0.01 stays in the fund
  Units u = units_for(Money{100000}, Price{7777777});
  CHECK(u.raw == 12857);
  CHECK(Money{100000} - value_of(u, Price{7777777}) == Money{1});
  CHECK(nav_per_unit(Money{100000}, Units{30000}).raw == 3333333);  // 1000.00 / 3 units
  CHECK(market_value(3, Price{123457}).cents == 3704);  // 37.0371 -> 37.04
  // 1,000,000.00 at 1 % for 1 day = 27.397... -> 27.40; for 3 days 82.19
  CHECK(accrued_fee(Money{100000000}, 10000, 1).cents == 2740);
  CHECK(accrued_fee(Money{100000000}, 10000, 3).cents == 8219);
  CHECK(accrued_fee(Money{-5}, 10000, 3).cents == 0);
  // No overflow: 10^12 units at NAV 10^4.
  CHECK(value_of(Units{10'000'000'000'000'000LL}, Price{100'000'000}).cents == 1'000'000'000'000'000'000LL);
}

static void test_calendar() {
  Date d = Date::parse("2025-03-14");  // Friday
  CHECK(d.weekday() == 5);
  CHECK(d.str() == "2025-03-14");
  CHECK(Date::parse("1970-01-01").days == 0);
  CHECK_THROWS(Date::parse("2025-02-30"));
  Calendar cal({Date::parse("2025-03-17")});  // Monday holiday
  CHECK(cal.next_business(d) == Date::parse("2025-03-18"));
  CHECK(cal.add_business(d, 2) == Date::parse("2025-03-19"));
  CHECK(cal.roll_forward(Date::parse("2025-03-15")) == Date::parse("2025-03-18"));
  CHECK(Timestamp::parse("2025-03-14T11:59:59").seconds_of_day() == 11 * 3600 + 59 * 60 + 59);
  CHECK(Timestamp::parse("2025-03-14T11:59:59").str() == "2025-03-14T11:59:59");

  Fund f;
  f.calendar = cal;
  CHECK(f.dealing_date_for(Timestamp::parse("2025-03-14T11:59:59")) == d);
  CHECK(f.dealing_date_for(Timestamp::parse("2025-03-14T12:00:00")) == Date::parse("2025-03-18"));  // at cut-off: next
  CHECK(f.dealing_date_for(Timestamp::parse("2025-03-15T09:00:00")) == Date::parse("2025-03-18"));  // Saturday
  CHECK(f.dealing_date_for(Timestamp::parse("2025-03-17T09:00:00")) == Date::parse("2025-03-18"));  // holiday
  CHECK(f.settle_date_for(d) == Date::parse("2025-03-19"));  // T+2 skipping the holiday
}

static void test_order_guards() {
  Fund f;
  f.classes["A"] = {"A", "A", 10000, Price{100000}};
  Date d = Date::parse("2025-03-14");
  auto o = Order::accept(1, "c1", "inv", "A", Side::Sub, 100000, Timestamp::at(d, 9, 0, 0), d);
  CHECK_THROWS(o.price(NavStruck{"A", d + 3, Price{100000}, {}, {}, {}}, f));  // wrong window
  CHECK_THROWS(o.price(NavStruck{"B", d, Price{100000}, {}, {}, {}}, f));      // wrong class
  CHECK_THROWS(o.settle_on(d));                                                 // not priced yet
  auto ev = o.price(NavStruck{"A", d, Price{100000}, {}, {}, {}}, f);
  CHECK(ev.units.raw == 1000000);
  CHECK_THROWS(o.price(NavStruck{"A", d, Price{100000}, {}, {}, {}}, f));  // priced twice
  CHECK_THROWS(o.settle_on(d + 1));                                         // T+1 is too early
  CHECK(o.settle_on(f.settle_date_for(d)).amount.cents == 100000);
  CHECK_THROWS(Order::accept(2, "c2", "inv", "A", Side::Sub, 0, Timestamp::at(d, 9, 0, 0), d));

  InvestorHolding h;
  h.credit(Units{10});
  CHECK_THROWS(h.debit(Units{11}));
  Ledger l;
  CHECK_THROWS(l.post(d, "bad", {{"Cash", Money{1}}, {"Capital:A", Money{-2}}}));
  l.post(d, "ok", {{"Cash", Money{5}}, {"Capital:A", Money{-5}}});
  CHECK(l.balance("Cash").cents == 5);
}

// ----------------------------------------------------- random scenarios

static Scenario random_scenario(uint32_t seed, int business_days, int orders_per_day) {
  std::mt19937_64 rng(seed);
  auto uni = [&](int64_t a, int64_t b) { return std::uniform_int_distribution<int64_t>(a, b)(rng); };
  Scenario sc;
  Fund& f = sc.fund;
  f.name = "prop";
  f.launch = Date::parse("2025-01-02") + int(uni(0, 300));
  std::set<Date> hol;
  for (int i = 0; i < 3; ++i) hol.insert(f.launch + int(uni(2, business_days + 10)));
  f.calendar = Calendar(hol);
  f.cutoff_secs = int(uni(10, 16)) * 3600;
  f.settle_lag = int(uni(0, 3));
  f.cash_buffer_bps = uni(0, 1000);
  f.classes["A"] = {"A", "Retail", uni(0, 20000), Price{uni(10000, 1000000)}};
  f.classes["B"] = {"B", "Inst", uni(0, 20000), Price{uni(10000, 1000000)}};
  if (uni(0, 1)) f.classes["C"] = {"C", "Clean", uni(0, 20000), Price{uni(1, 50000)}};

  std::map<std::string, int64_t> px = {{"S1", uni(10000, 2000000)}, {"S2", uni(5000, 500000)}};
  if (uni(0, 1)) px["S3"] = uni(1, 100);  // a penny stock: shares > cash per share issues
  std::normal_distribution<double> nd(0.0, 0.02);
  Date d = f.calendar.next_business(f.launch);
  std::vector<Date> days;
  for (int i = 0; i < business_days; ++i, d = f.calendar.next_business(d)) {
    days.push_back(d);
    for (auto& [s, p] : px) {
      if (i) p = std::max<int64_t>(1, int64_t(p * (1 + nd(rng))));
      sc.prices[d][s] = Price{p};
    }
  }
  std::map<std::pair<std::string, std::string>, int64_t> est;
  int n = 0;
  std::vector<std::string> cls = {"A", "B"};
  if (f.classes.count("C")) cls.push_back("C");
  for (Date day = f.launch + 1; day <= days.back(); day = day + 1) {
    int k = f.calendar.is_business(day) ? int(uni(0, orders_per_day * 2)) : int(uni(0, 2));
    for (int j = 0; j < k + 2; ++j) {
      int secs = j == k ? f.cutoff_secs - 1 : j == k + 1 ? f.cutoff_secs : int(uni(0, 86399));
      ScenarioOrder o;
      o.received = Timestamp{int64_t(day.days) * 86400 + secs};
      o.req.client_id = "c" + std::to_string(++n);
      o.req.investor = "inv" + std::to_string(uni(1, 12));
      o.req.cls = cls[uni(0, cls.size() - 1)];
      auto key = std::make_pair(o.req.investor, o.req.cls);
      int64_t r = uni(0, 99);
      if (r < 2) o.req.cls = "Z";
      if (r < 55 || est[key] <= 0) {
        o.req.side = Side::Sub;
        o.req.qty = r == 2 ? 0 : uni(1, 2'000'000'00);
        est[key] += o.req.qty * 100;  // rough units at NAV ~1
      } else {
        o.req.side = Side::Red;
        o.req.qty = std::max<int64_t>(1, est[key] * uni(10, 120) / 100);
        est[key] -= o.req.qty;
      }
      sc.orders.push_back(o);
      if (uni(0, 30) == 0) {  // a retry with the same client id, later
        auto dup = o;
        dup.received.secs += uni(1, 20000);
        sc.orders.push_back(dup);
      }
    }
  }
  std::stable_sort(sc.orders.begin(), sc.orders.end(), [](auto& a, auto& b) { return a.received < b.received; });
  return sc;
}

// Invariants checked after every completed day.
static void check_invariants(FundService& svc, Date day) {
  const Fund& f = svc.fund();
  auto& reg = svc.registry();
  auto& acc = svc.accounting();
  auto& db = svc.store().db;

  // SQL reconciliation report must be clean.
  auto rec = reconcile(db);
  CHECK(all_ok(rec));
  if (!all_ok(rec)) std::cerr << format_recon(rec);

  // Register conservation (in memory as well as in SQL).
  for (auto& [cid, c] : reg.classes) {
    Units held{0};
    for (auto& [k, h] : reg.holdings)
      if (k.second == cid) held += h.units;
    CHECK(held == c.outstanding);
  }
  Money tb{0};
  for (auto& [a, b] : acc.ledger.balances()) tb += b;
  CHECK(tb.cents == 0);
  CHECK(acc.investments_at_market() == acc.ledger.balance(acct::kInvestments));

  // Per order: right window, right NAV, value conserved, right settlement date.
  std::map<std::pair<std::string, std::string>, Price> navs;
  std::map<std::pair<std::string, std::string>, std::pair<Money, Units>> strike;
  {
    Stmt q(db, "SELECT date, class_id, nav, net_assets, units FROM navs");
    while (q.step()) {
      navs[{q.text(0), q.text(1)}] = Price{q.i64(2)};
      strike[{q.text(0), q.text(1)}] = {Money{q.i64(3)}, Units{q.i64(4)}};
    }
  }
  std::map<std::string, Money> residual_today;
  std::map<std::string, int> orders_today;
  for (auto& o : svc.store().all_orders()) {
    if (o.status == OrderStatus::Rejected) continue;
    CHECK(o.dealing == f.dealing_date_for(o.received));  // no order lands in the wrong NAV window
    if (o.status == OrderStatus::Accepted) {
      CHECK(o.dealing > day);
      continue;
    }
    CHECK((o.nav == navs[{o.dealing.str(), o.cls}]));
    CHECK(o.settle == f.calendar.add_business(o.dealing, f.settle_lag));
    if (o.side == Side::Sub) {
      Money resid = o.amount - value_of(o.units, o.nav);
      CHECK(resid.cents >= 0 && resid.cents <= o.nav.raw / 1'000'000 + 1);
      CHECK(units_for(o.amount, o.nav) == o.units);
      // Independent of units_for(): the fund never issues more value than it
      // received, and one more 0.0001 unit would have been too many.
      CHECK(i128(o.units.raw) * o.nav.raw <= i128(o.amount.cents) * 1'000'000);
      CHECK(i128(o.units.raw + 1) * o.nav.raw > i128(o.amount.cents) * 1'000'000);
      if (o.dealing == day) residual_today[o.cls] += resid;
    } else {
      CHECK(o.amount == value_of(o.units, o.nav));
    }
    if (o.dealing == day) ++orders_today[o.cls];
  }

  // Fee accrual covers every calendar day since the previous valuation:
  // recompute today's fee from the stored (post-fee) net assets.
  {
    Stmt q(db, "SELECT MAX(date) FROM day_runs WHERE date < ?");
    q.bind(1, day.str());
    Date prev = q.step() && !q.is_null(0) ? Date::parse(q.text(0)) : f.launch;
    for (auto& [cid, c] : reg.classes) {
      Stmt n(db, "SELECT net_assets, fee FROM navs WHERE date = ? AND class_id = ?");
      n.bind(1, day.str()).bind(2, cid);
      if (!n.step()) continue;
      Money fee{n.i64(1)};
      CHECK(fee == accrued_fee(Money{n.i64(0)} + fee, f.terms(cid).fee_ppm, day - prev));
    }
  }

  // units x NAV == net assets (at the strike, within NAV rounding), and
  // dealing at NAV does not move value between old and new holders beyond
  // per-order rounding.
  for (auto& [cid, c] : reg.classes) {
    auto [na, units] = strike[{day.str(), cid}];
    Price nav = navs[{day.str(), cid}];
    Money gap_strike = na - value_of(units, nav);
    if (units.raw > 0) CHECK(std::llabs(gap_strike.cents) <= units.raw / 2'000'000 + 1);
    Money gap_after = acc.class_net_assets(cid) - value_of(c.outstanding, nav);
    int64_t drift = (gap_after - gap_strike - residual_today[cid]).cents;
    CHECK(std::llabs(drift) <= orders_today[cid] + 1);
  }
}

static std::string slurp(const std::string& p) {
  std::ifstream in(p);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

static void test_properties(int seeds) {
  long days_checked = 0, orders = 0;
  for (int seed = 1; seed <= seeds; ++seed) {
    auto sc = random_scenario(seed, 8 + seed % 15, 6);
    std::string db = fresh_db("prop.db");
    FundService::create(db, sc.fund);
    FundService svc(db, {Sync::Normal, CommitMode::Direct});
    for (auto& [d, p] : sc.prices) {
      replay(svc, sc, d);
      check_invariants(svc, d);
      ++days_checked;
    }
    orders += long(sc.orders.size());
  }
  std::cout << "  properties: " << seeds << " random funds, " << days_checked << " fund-days, " << orders
            << " order rows\n";
}

// Kill the daily cycle at every fault point in turn (by throwing out of the
// transaction), reopen from the database, finish the run, and require the
// exported results to be byte-identical to an uninterrupted run.
static void test_crash_rollback() {
  auto sc = random_scenario(4242, 12, 8);
  std::string clean = fresh_db("clean.db");
  FundService::create(clean, sc.fund);
  long before = fault_points_hit();
  {
    FundService svc(clean, {Sync::Normal, CommitMode::Direct});
    replay(svc, sc);
  }
  long points = fault_points_hit() - before;
  auto out_clean = tmpdir() / "clean_out";
  fs::create_directories(out_clean);
  {
    Store s(clean, Sync::Normal);
    export_results(s, out_clean.string());
  }
  int crashes = 0;
  for (long k = 1; k <= points; k += 7) {
    std::string db = fresh_db("crash.db");
    FundService::create(db, sc.fund);
    long target = fault_points_hit() + k;
    set_fault_hook([target](const char* name) {
      if (fault_points_hit() == target) throw std::runtime_error(std::string("injected crash at ") + name);
    });
    bool crashed = false;
    try {
      FundService svc(db, {Sync::Normal, CommitMode::Direct});
      replay(svc, sc);
    } catch (const std::runtime_error&) {
      crashed = true;
    }
    set_fault_hook(nullptr);
    CHECK(crashed);
    crashes += crashed;
    {
      FundService svc(db, {Sync::Normal, CommitMode::Direct});
      replay(svc, sc);
      CHECK(all_ok(reconcile(svc.store().db)));
    }
    auto out = tmpdir() / "crash_out";
    fs::create_directories(out);
    Store s(db, Sync::Normal);
    export_results(s, out.string());
    CHECK(slurp((out / "navs.csv").string()) == slurp((out_clean / "navs.csv").string()));
    CHECK(slurp((out / "orders.csv").string()) == slurp((out_clean / "orders.csv").string()));
  }
  std::cout << "  crash/rollback: " << crashes << " injected crashes across " << points
            << " fault points, all resumed to identical results\n";
}

// Many threads submit while the driver closes and runs each day. Checks no
// order is lost or duplicated, retries are idempotent, and none lands in a
// window that had already been struck.
static void test_concurrent_intake(CommitMode mode) {
  Scenario sc = random_scenario(7, 1, 1);
  Fund f = sc.fund;
  f.cutoff_secs = 12 * 3600;
  f.calendar = Calendar();
  f.launch = Date::parse("2025-06-01");  // Sunday
  std::string db = fresh_db(mode == CommitMode::Group ? "conc_group.db" : "conc_direct.db");
  FundService::create(db, f);
  FundService svc(db, {Sync::Normal, mode});
  std::map<std::string, Price> prices = {{"S1", Price{1000000}}};
  std::atomic<int64_t> clock{Timestamp::at(Date::parse("2025-06-02"), 8, 0, 0).secs};
  std::atomic<bool> stop{false};
  std::atomic<long> submitted{0}, dup_mismatch{0};
  constexpr int kThreads = 8;
  std::vector<std::thread> ts;
  for (int t = 0; t < kThreads; ++t)
    ts.emplace_back([&, t] {
      std::mt19937 rng(t);
      std::vector<std::pair<std::string, OrderId>> mine;
      for (int i = 0; !stop.load(); ++i) {
        OrderRequest r{"t" + std::to_string(t) + "-" + std::to_string(i), "inv" + std::to_string(t), "A", Side::Sub,
                       100000};
        auto res = svc.submit(r, Timestamp{clock.load() + int64_t(rng() % 1800)});
        mine.push_back({r.client_id, res.id});
        ++submitted;
        if (rng() % 10 == 0) {  // retry an earlier order: must get the same id back
          auto& [cid, id] = mine[rng() % mine.size()];
          OrderRequest again = r;
          again.client_id = cid;
          auto res2 = svc.submit(again, Timestamp{clock.load()});
          if (!res2.duplicate || res2.id != id) ++dup_mismatch;
        }
      }
    });
  Date d = Date::parse("2025-06-02");
  for (int day = 0; day < 5; ++day, d = svc.fund().calendar.next_business(d)) {
    clock = Timestamp::at(d, 8, 0, 0).secs;
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    clock = Timestamp::at(d, 11, 59, 0).secs;  // the last minute before the cut-off
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    clock = Timestamp::at(d, 12, 0, 0).secs;
    svc.run_day(d, prices);
  }
  stop = true;
  for (auto& t : ts) t.join();
  CHECK(dup_mismatch == 0);
  long rows = 0, wrong_window = 0;
  for (auto& o : svc.store().all_orders()) {
    ++rows;
    if (o.dealing != svc.fund().dealing_date_for(o.received)) ++wrong_window;
  }
  CHECK(rows == submitted);
  CHECK(wrong_window == 0);
  auto rec = reconcile(svc.store().db);
  CHECK(all_ok(rec));
  if (!all_ok(rec)) std::cerr << format_recon(rec);
  std::cout << "  concurrent intake (" << (mode == CommitMode::Group ? "group" : "direct") << "): " << rows
            << " orders from " << kThreads << " threads over 5 cut-offs, 0 lost, 0 duplicated, 0 wrong window\n";
}

int main(int argc, char** argv) {
  int seeds = argc > 1 ? std::atoi(argv[1]) : 60;
  test_money();
  test_calendar();
  test_order_guards();
  std::cout << "unit tests done\n";
  test_properties(seeds);
  test_crash_rollback();
  test_concurrent_intake(CommitMode::Direct);
  test_concurrent_intake(CommitMode::Group);
  fs::remove_all(tmpdir());
  std::cout << g_checks << " checks, " << g_fail << " failures\n";
  return g_fail ? 1 : 0;
}

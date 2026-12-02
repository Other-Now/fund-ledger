// The cut-off race. Threads keep submitting orders stamped with a simulated
// clock while the driver moves the clock past 12:00 and runs the day.
// Two things must both hold for no order to be lost from its NAV window:
//
//   closed_guard   : an order processed after close_dealing(D) can't get D,
//                    even if the caller read the clock before 12:00;
//   flush_on_close : close_dealing(D) waits until every order already given
//                    dealing date D is committed (group commit queues them).
//
// Runs the safe configuration and each control with one safeguard removed,
// and counts orders stranded (ACCEPTED but their day has already run) and
// orders whose dealing date doesn't follow from their received time.
//
// usage: cutoff_race [--days N] [--threads N] [--dir DIR]
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <map>
#include <random>
#include <thread>

#include "app/fund_service.hpp"

using namespace fl;

struct Outcome {
  long orders = 0, stranded = 0, wrong_window = 0;
};

static Outcome run(const std::string& db, ServiceOptions opt, int days, int threads) {
  for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(db + ext);
  Fund f;
  f.launch = Date::parse("2025-06-01");
  f.classes["A"] = {"A", "Retail", 10000, Price{100000}};
  FundService::create(db, f);
  FundService svc(db, opt);
  std::map<std::string, Price> prices = {{"S1", Price{1000000}}};
  std::atomic<int64_t> clock{Timestamp::at(f.calendar.next_business(f.launch), 8, 0, 0).secs};
  std::atomic<bool> stop{false};
  std::vector<std::thread> ts;
  for (int t = 0; t < threads; ++t)
    ts.emplace_back([&, t] {
      std::mt19937 rng(t);
      for (long i = 0; !stop.load(std::memory_order_relaxed); ++i) {
        Timestamp now{clock.load()};  // read the clock ...
        // ... and reach the server up to 200 us later (network / queueing delay)
        std::this_thread::sleep_for(std::chrono::microseconds(rng() % 200));
        svc.submit({"t" + std::to_string(t) + "-" + std::to_string(i), "inv", "A", Side::Sub, 100000}, now);
      }
    });
  Date d = f.calendar.next_business(f.launch);
  for (int i = 0; i < days; ++i, d = f.calendar.next_business(d)) {
    clock = Timestamp::at(d, 11, 59, 59).secs;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    clock = Timestamp::at(d, 12, 0, 0).secs;
    svc.run_day(d, prices);
  }
  stop = true;
  for (auto& t : ts) t.join();
  Outcome o;
  Date last = *svc.last_run();
  for (auto& ord : svc.store().all_orders()) {
    ++o.orders;
    if (ord.status == OrderStatus::Accepted && ord.dealing <= last) {
      ++o.stranded;
      if (std::getenv("FL_DEBUG")) std::printf("  stranded id=%ld client=%s received=%s dealing=%s\n", long(ord.id), ord.client_id.c_str(), ord.received.str().c_str(), ord.dealing.str().c_str());
    }
    if (ord.dealing != f.dealing_date_for(ord.received)) ++o.wrong_window;
  }
  return o;
}

int main(int argc, char** argv) {
  std::map<std::string, std::string> a = {{"--days", "30"}, {"--threads", "8"}, {"--dir", "/tmp"}};
  for (int i = 1; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
  int days = std::stoi(a["--days"]), threads = std::stoi(a["--threads"]);
  std::string db = a["--dir"] + "/cutoff_race.db";
  struct V {
    const char* name;
    ServiceOptions opt;
  } variants[] = {
      {"safe (guard + flush)", {Sync::Normal, CommitMode::Group, true, true}},
      {"no flush on close", {Sync::Normal, CommitMode::Group, false, true}},
      {"no closed-date guard", {Sync::Normal, CommitMode::Group, true, false}},
  };
  std::printf("%-22s %9s %9s %13s\n", "variant", "orders", "stranded", "wrong_window");
  for (auto& v : variants) {
    auto o = run(db, v.opt, days, threads);
    std::printf("%-22s %9ld %9ld %13ld\n", v.name, o.orders, o.stranded, o.wrong_window);
  }
  for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(db + ext);
}

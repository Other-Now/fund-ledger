// Order-intake throughput and latency: direct commit (one transaction per
// order under the intake lock) vs group commit (a writer thread commits
// whatever is queued in one transaction; submit() returns after its batch is
// durable). Also checks that no order is lost or duplicated.
//
// usage: intake_bench --threads N --orders M --mode direct|group --sync full|normal [--dir DIR]
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <map>
#include <random>
#include <thread>

#include "app/fund_service.hpp"

using namespace fl;
using Clock = std::chrono::steady_clock;

int main(int argc, char** argv) {
  std::map<std::string, std::string> a = {{"--threads", "4"}, {"--orders", "2000"}, {"--mode", "group"},
                                          {"--sync", "full"}, {"--dir", "/tmp"}};
  for (int i = 1; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
  const int threads = std::stoi(a["--threads"]), per = std::stoi(a["--orders"]);
  const CommitMode mode = a["--mode"] == "group" ? CommitMode::Group : CommitMode::Direct;
  const Sync sync = a["--sync"] == "full" ? Sync::Full : Sync::Normal;
  std::string db = a["--dir"] + "/intake_bench.db";
  for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(db + ext);

  Fund f;
  f.launch = Date::parse("2025-06-01");
  f.classes["A"] = {"A", "Retail", 10000, Price{100000}};
  FundService::create(db, f);
  std::vector<std::vector<double>> lat(threads);
  std::atomic<long> dups_ok{0}, dups{0};
  {
    FundService svc(db, {sync, mode});
    const Timestamp now = Timestamp::at(Date::parse("2025-06-02"), 9, 0, 0);
    auto t0 = Clock::now();
    std::vector<std::thread> ts;
    for (int t = 0; t < threads; ++t)
      ts.emplace_back([&, t] {
        std::mt19937 rng(t);
        lat[t].reserve(per);
        for (int i = 0; i < per; ++i) {
          OrderRequest r{"t" + std::to_string(t) + "-" + std::to_string(i), "inv" + std::to_string(rng() % 500), "A",
                         Side::Sub, int64_t(10000 + rng() % 5000000)};
          auto s = Clock::now();
          auto res = svc.submit(r, now);
          lat[t].push_back(std::chrono::duration<double, std::micro>(Clock::now() - s).count());
          if (i > 0 && rng() % 20 == 0) {  // 5 % retries of an earlier order
            r.client_id = "t" + std::to_string(t) + "-" + std::to_string(rng() % i);
            auto again = svc.submit(r, now);
            ++dups;
            dups_ok += again.duplicate;
          }
          (void)res;
        }
      });
    for (auto& t : ts) t.join();
    double secs = std::chrono::duration<double>(Clock::now() - t0).count();
    std::vector<double> all;
    for (auto& v : lat) all.insert(all.end(), v.begin(), v.end());
    std::sort(all.begin(), all.end());
    Stmt q(svc.store().db, "SELECT COUNT(*), COUNT(DISTINCT client_id) FROM orders");
    q.step();
    long rows = q.i64(0), distinct = q.i64(1), expect = long(threads) * per;
    std::printf("mode=%s sync=%s threads=%d orders=%ld secs=%.3f orders_per_s=%.0f p50_us=%.1f p99_us=%.1f "
                "rows=%ld distinct=%ld retries=%ld retries_deduped=%ld %s\n",
                a["--mode"].c_str(), a["--sync"].c_str(), threads, expect, secs, expect / secs,
                all[all.size() / 2], all[all.size() * 99 / 100], rows, distinct, dups.load(), dups_ok.load(),
                rows == expect && distinct == expect && dups == dups_ok ? "OK" : "MISMATCH");
  }
  for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(db + ext);
}

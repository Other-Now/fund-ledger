// fundledger CLI.
//   fundledger init    --db F --scenario DIR
//   fundledger run     --db F --scenario DIR [--until YYYY-MM-DD] [--sync full|normal]
//   fundledger export  --db F --out DIR
//   fundledger recon   --db F
//   fundledger summary --db F
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <map>

#include "app/recon.hpp"
#include "app/scenario.hpp"

using namespace fl;

static int usage() {
  std::cerr << "usage: fundledger init|run|export|recon|summary --db FILE [--scenario DIR] [--out DIR] "
               "[--until YYYY-MM-DD] [--sync full|normal]\n";
  return 2;
}

int main(int argc, char** argv) {
  if (argc < 2) return usage();
  std::string cmd = argv[1];
  std::map<std::string, std::string> a;
  for (int i = 2; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
  if (!a.count("--db")) return usage();
  const std::string db = a["--db"];
  try {
    if (cmd == "init") {
      if (std::filesystem::exists(db)) throw std::runtime_error(db + " already exists");
      auto sc = load_scenario(a.at("--scenario"));
      FundService::create(db, sc.fund);
      std::cout << "created " << db << " for " << sc.fund.name << " (" << sc.fund.classes.size() << " classes)\n";
    } else if (cmd == "run") {
      auto sc = load_scenario(a.at("--scenario"));
      ServiceOptions opt;
      opt.sync = a.count("--sync") && a["--sync"] == "full" ? Sync::Full : Sync::Normal;
      FundService svc(db, opt);
      std::optional<Date> until;
      if (a.count("--until")) until = Date::parse(a["--until"]);
      replay(svc, sc, until);
      std::cout << "completed through " << (svc.last_run() ? svc.last_run()->str() : "-") << "\n";
    } else if (cmd == "export") {
      Store s(db, Sync::Normal);
      std::filesystem::create_directories(a.at("--out"));
      export_results(s, a["--out"]);
      std::cout << "wrote " << a["--out"] << "/navs.csv and orders.csv\n";
    } else if (cmd == "recon") {
      Store s(db, Sync::Normal);
      auto checks = reconcile(s.db);
      std::cout << format_recon(checks);
      return all_ok(checks) ? 0 : 1;
    } else if (cmd == "summary") {
      Store s(db, Sync::Normal);
      Stmt q(s.db, R"(SELECT n.date, n.class_id, n.nav, n.net_assets, n.units FROM navs n
                      WHERE n.date = (SELECT MAX(date) FROM navs) ORDER BY n.class_id)");
      while (q.step())
        std::cout << q.text(0) << "  class " << q.text(1) << "  NAV " << Price{q.i64(2)}.str() << "  net assets "
                  << Money{q.i64(3)}.str() << "  units " << Units{q.i64(4)}.str() << "\n";
      Stmt c(s.db, "SELECT status, COUNT(*) FROM orders GROUP BY status ORDER BY status");
      while (c.step()) std::cout << "orders " << c.text(0) << ": " << c.i64(1) << "\n";
    } else {
      return usage();
    }
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << "\n";
    return 1;
  }
  return 0;
}

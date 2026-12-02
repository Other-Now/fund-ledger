// Scenario files (CSV) and the deterministic replay driver shared by the CLI
// and the tests.
//
//   fund.csv      key,value          name, launch, cutoff (HH:MM:SS), settle_lag, cash_buffer_bps
//   classes.csv   id,name,fee_ppm,launch_nav
//   holidays.csv  date
//   prices.csv    date,security,price      one row per security per business day
//   orders.csv    client_id,investor,class,side,quantity,received
//                 quantity is money (2 dp) for SUB, units (4 dp) for RED
#pragma once
#include <map>
#include <string>
#include <vector>

#include "app/fund_service.hpp"

namespace fl {

struct ScenarioOrder {
  OrderRequest req;
  Timestamp received;
};

struct Scenario {
  Fund fund;
  std::map<Date, std::map<std::string, Price>> prices;
  std::vector<ScenarioOrder> orders;  // sorted by received (stable)
};

Scenario load_scenario(const std::string& dir);

// Replays the scenario in time order: the batch for business day D runs at
// D's cut-off, before any order received at or after that instant.
// Resumable: orders are idempotent and completed days are skipped.
void replay(FundService& svc, const Scenario& sc, std::optional<Date> until = std::nullopt);

// Writes navs.csv and orders.csv (the format the reference model writes too).
void export_results(Store& store, const std::string& dir);

}  // namespace fl

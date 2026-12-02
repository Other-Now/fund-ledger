// Reconciliation report. Reads only the database (not the in-memory model)
// and cross-checks the transfer-agency records against the accounting
// records, the way an operations team reconciles two systems.
#pragma once
#include <string>
#include <vector>

#include "store/sqlite.hpp"

namespace fl {

struct ReconCheck {
  std::string name;
  bool ok;
  std::string detail;
};

std::vector<ReconCheck> reconcile(Db& db);
std::string format_recon(const std::vector<ReconCheck>& checks);
inline bool all_ok(const std::vector<ReconCheck>& v) {
  for (auto& c : v)
    if (!c.ok) return false;
  return true;
}

}  // namespace fl

#include "ta/domain.hpp"

namespace fl {

const char* status_str(OrderStatus s) {
  switch (s) {
    case OrderStatus::Accepted: return "ACCEPTED";
    case OrderStatus::Rejected: return "REJECTED";
    case OrderStatus::Priced: return "PRICED";
    case OrderStatus::Settled: return "SETTLED";
  }
  return "?";
}

OrderStatus status_from(const std::string& s) {
  if (s == "ACCEPTED") return OrderStatus::Accepted;
  if (s == "REJECTED") return OrderStatus::Rejected;
  if (s == "PRICED") return OrderStatus::Priced;
  if (s == "SETTLED") return OrderStatus::Settled;
  throw std::invalid_argument("bad order status: " + s);
}

}  // namespace fl

#include "core/events.hpp"

namespace fl {

namespace {
struct TypeName {
  std::string operator()(const OrderAccepted&) const { return "OrderAccepted"; }
  std::string operator()(const OrderRejected&) const { return "OrderRejected"; }
  std::string operator()(const NavStruck&) const { return "NavStruck"; }
  std::string operator()(const OrderPriced&) const { return "OrderPriced"; }
  std::string operator()(const OrderSettled&) const { return "OrderSettled"; }
};
struct Payload {
  std::string operator()(const OrderAccepted& e) const {
    return "id=" + std::to_string(e.id) + " client=" + e.client_id + " investor=" + e.investor +
           " class=" + e.cls + " side=" + side_str(e.side) +
           " qty=" + (e.side == Side::Sub ? Money{e.qty}.str() : Units{e.qty}.str()) +
           " received=" + e.received.str() + " dealing=" + e.dealing.str();
  }
  std::string operator()(const OrderRejected& e) const { return "client=" + e.client_id + " reason=" + e.reason; }
  std::string operator()(const NavStruck& e) const {
    return "class=" + e.cls + " date=" + e.date.str() + " nav=" + e.nav.str() + " net_assets=" + e.net_assets.str() +
           " units=" + e.units.str() + " fee=" + e.fee.str();
  }
  std::string operator()(const OrderPriced& e) const {
    return "id=" + std::to_string(e.id) + " class=" + e.cls + " side=" + side_str(e.side) +
           " dealing=" + e.dealing.str() + " nav=" + e.nav.str() + " units=" + e.units.str() +
           " amount=" + e.amount.str() + " residual=" + e.residual.str() + " settle=" + e.settle.str();
  }
  std::string operator()(const OrderSettled& e) const {
    return "id=" + std::to_string(e.id) + " class=" + e.cls + " side=" + side_str(e.side) +
           " amount=" + e.amount.str() + " date=" + e.date.str();
  }
};
}  // namespace

std::string event_type(const DomainEvent& e) { return std::visit(TypeName{}, e); }
std::string event_payload(const DomainEvent& e) { return std::visit(Payload{}, e); }

}  // namespace fl

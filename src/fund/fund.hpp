// Fund aggregate (fund setup). Holds the dealing rules both contexts agree on:
// share class terms, cut-off, settlement lag, calendar. Immutable once launched.
#pragma once
#include <map>
#include <stdexcept>
#include <string>

#include "core/calendar.hpp"
#include "core/events.hpp"
#include "core/money.hpp"

namespace fl {

// Value object: the terms of one share class.
struct ShareClassTerms {
  ClassId id;
  std::string name;
  int64_t fee_ppm = 0;  // annual management fee, parts per million (7500 = 0.75 %)
  Price launch_nav;     // NAV per unit used while the class has no units
};

class Fund {
 public:
  std::string name = "Fund";
  Date launch;                // day before the first dealing day; fee accrual starts here
  int cutoff_secs = 12 * 3600;  // orders received strictly before this time deal today
  int settle_lag = 2;           // T+2
  int64_t cash_buffer_bps = 200;  // cash kept uninvested, basis points of net assets
  Calendar calendar;
  std::map<ClassId, ShareClassTerms> classes;

  const ShareClassTerms& terms(const ClassId& c) const {
    auto it = classes.find(c);
    if (it == classes.end()) throw std::invalid_argument("unknown share class: " + c);
    return it->second;
  }

  // Forward pricing rule: an order deals at the NAV of the first valuation
  // point *after* it was received. Received before the cut-off on a business
  // day -> that day; at/after the cut-off, or on a non-business day -> the next
  // business day. The NAV it deals at is unknown when it is placed.
  Date dealing_date_for(Timestamp received) const {
    Date d = received.date();
    if (!calendar.is_business(d)) return calendar.roll_forward(d);
    if (received.seconds_of_day() >= cutoff_secs) return calendar.next_business(d);
    return d;
  }
  Date settle_date_for(Date dealing) const { return calendar.add_business(dealing, settle_lag); }
};

}  // namespace fl

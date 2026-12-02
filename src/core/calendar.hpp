// Shared kernel: dates, timestamps and the business-day calendar.
#pragma once
#include <compare>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>

namespace fl {

struct Date {
  int32_t days = 0;  // days since 1970-01-01
  static Date from_ymd(int y, unsigned m, unsigned d);
  static Date parse(std::string_view s);  // YYYY-MM-DD
  std::string str() const;
  void ymd(int& y, unsigned& m, unsigned& d) const;
  int weekday() const;  // 0 = Sunday .. 6 = Saturday
  friend auto operator<=>(const Date&, const Date&) = default;
  Date operator+(int n) const { return Date{days + n}; }
  int operator-(Date o) const { return days - o.days; }
};

struct Timestamp {
  int64_t secs = 0;  // seconds since 1970-01-01T00:00:00, fund-local time
  static Timestamp at(Date d, int hh, int mm, int ss) { return {int64_t(d.days) * 86400 + hh * 3600 + mm * 60 + ss}; }
  static Timestamp parse(std::string_view s);  // YYYY-MM-DDTHH:MM:SS
  std::string str() const;
  Date date() const;
  int seconds_of_day() const;
  friend auto operator<=>(const Timestamp&, const Timestamp&) = default;
};

class Calendar {
 public:
  Calendar() = default;
  explicit Calendar(std::set<Date> holidays) : holidays_(std::move(holidays)) {}
  bool is_business(Date d) const;
  Date roll_forward(Date d) const;  // d if business, else the next business day
  Date next_business(Date d) const { return roll_forward(d + 1); }
  Date add_business(Date d, int n) const;  // n >= 0 business days after d
  const std::set<Date>& holidays() const { return holidays_; }

 private:
  std::set<Date> holidays_;
};

}  // namespace fl

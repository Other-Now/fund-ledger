#include "core/calendar.hpp"

#include <cstdio>
#include <stdexcept>

#include "core/money.hpp"

namespace fl {

// days_from_civil / civil_from_days: H. Hinnant's public-domain algorithms.
Date Date::from_ymd(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return Date{era * 146097 + static_cast<int>(doe) - 719468};
}

void Date::ymd(int& y, unsigned& m, unsigned& d) const {
  int z = days + 719468;
  const int era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y = static_cast<int>(yoe) + era * 400 + (m <= 2);
}

static int num(std::string_view s, size_t pos, size_t len) {
  if (pos + len > s.size()) throw std::invalid_argument("bad date/time: " + std::string(s));
  int v = 0;
  for (size_t i = pos; i < pos + len; ++i) {
    if (s[i] < '0' || s[i] > '9') throw std::invalid_argument("bad date/time: " + std::string(s));
    v = v * 10 + (s[i] - '0');
  }
  return v;
}

Date Date::parse(std::string_view s) {
  if (s.size() < 10 || s[4] != '-' || s[7] != '-') throw std::invalid_argument("bad date: " + std::string(s));
  int y = num(s, 0, 4), m = num(s, 5, 2), d = num(s, 8, 2);
  if (m < 1 || m > 12 || d < 1 || d > 31) throw std::invalid_argument("bad date: " + std::string(s));
  Date r = from_ymd(y, m, d);
  int y2; unsigned m2, d2;
  r.ymd(y2, m2, d2);
  if (int(d2) != d) throw std::invalid_argument("no such date: " + std::string(s));
  return r;
}

std::string Date::str() const {
  int y; unsigned m, d;
  ymd(y, m, d);
  char buf[32];
  std::snprintf(buf, sizeof buf, "%04d-%02u-%02u", y, m, d);
  return buf;
}

int Date::weekday() const {  // 1970-01-01 was a Thursday (4)
  int w = (days + 4) % 7;
  return w < 0 ? w + 7 : w;
}

Timestamp Timestamp::parse(std::string_view s) {
  if (s.size() != 19 || s[10] != 'T' || s[13] != ':' || s[16] != ':')
    throw std::invalid_argument("bad timestamp: " + std::string(s));
  int hh = num(s, 11, 2), mm = num(s, 14, 2), ss = num(s, 17, 2);
  if (hh > 23 || mm > 59 || ss > 59) throw std::invalid_argument("bad timestamp: " + std::string(s));
  return at(Date::parse(s.substr(0, 10)), hh, mm, ss);
}

Date Timestamp::date() const { return Date{static_cast<int32_t>(div_round(secs, 86400, Round::Floor))}; }
int Timestamp::seconds_of_day() const { return static_cast<int>(secs - int64_t(date().days) * 86400); }

std::string Timestamp::str() const {
  int s = seconds_of_day();
  char buf[32];
  std::snprintf(buf, sizeof buf, "T%02d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
  return date().str() + buf;
}

bool Calendar::is_business(Date d) const {
  int w = d.weekday();
  return w != 0 && w != 6 && !holidays_.count(d);
}

Date Calendar::roll_forward(Date d) const {
  for (int i = 0; i < 366; ++i, d = d + 1)
    if (is_business(d)) return d;
  throw std::runtime_error("calendar: no business day within a year");
}

Date Calendar::add_business(Date d, int n) const {
  for (int i = 0; i < n; ++i) d = next_business(d);
  return d;
}

}  // namespace fl

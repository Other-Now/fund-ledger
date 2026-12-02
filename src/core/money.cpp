#include "core/money.hpp"

namespace fl {

int64_t parse_fixed(std::string_view s, int dp) {
  if (s.empty()) throw std::invalid_argument("empty decimal");
  bool neg = false;
  size_t i = 0;
  if (s[0] == '-' || s[0] == '+') { neg = s[0] == '-'; i = 1; }
  i128 v = 0;
  int frac = -1;  // -1 = no '.' seen yet
  bool digits = false;
  for (; i < s.size(); ++i) {
    char c = s[i];
    if (c == '.') {
      if (frac >= 0) throw std::invalid_argument("bad decimal: " + std::string(s));
      frac = 0;
      continue;
    }
    if (c < '0' || c > '9') throw std::invalid_argument("bad decimal: " + std::string(s));
    digits = true;
    if (frac >= 0 && ++frac > dp)
      throw std::invalid_argument("too many decimals (max " + std::to_string(dp) + "): " + std::string(s));
    v = v * 10 + (c - '0');
    if (v > INT64_MAX) throw std::overflow_error("decimal overflow: " + std::string(s));
  }
  if (!digits) throw std::invalid_argument("bad decimal: " + std::string(s));
  for (int k = frac < 0 ? 0 : frac; k < dp; ++k) v *= 10;
  if (v > INT64_MAX) throw std::overflow_error("decimal overflow: " + std::string(s));
  return static_cast<int64_t>(neg ? -v : v);
}

std::string format_fixed(int64_t v, int dp) {
  bool neg = v < 0;
  unsigned long long a = neg ? 0ULL - static_cast<unsigned long long>(v) : static_cast<unsigned long long>(v);
  if (dp <= 0) return (neg ? "-" : "") + std::to_string(a);
  unsigned long long scale = 1;
  for (int i = 0; i < dp; ++i) scale *= 10;
  std::string frac = std::to_string(a % scale);
  frac.insert(0, static_cast<size_t>(dp) - frac.size(), '0');
  return (neg ? "-" : "") + std::to_string(a / scale) + "." + frac;
}

}  // namespace fl

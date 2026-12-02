// Shared kernel: fixed-point value objects. No floating point anywhere in the
// money path. Every conversion names its rounding rule explicitly.
//
//   Money  : cents            (2 dp)
//   Units  : 1/10000 of a unit (4 dp)
//   Price  : 1/10000 of a currency unit (4 dp) — NAV per unit and security prices
//
// Products are formed in __int128 so (units x price) cannot overflow before the
// final division.
#pragma once
#include <compare>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace fl {

__extension__ typedef __int128 i128;

enum class Round { HalfUp /* half away from zero */, Floor, Ceil };

inline int64_t div_round(i128 num, i128 den, Round r) {
  if (den <= 0) throw std::invalid_argument("div_round: denominator must be > 0");
  i128 q = num / den, rem = num % den;  // truncates toward zero
  if (rem != 0) {
    switch (r) {
      case Round::Floor:
        if (num < 0) --q;
        break;
      case Round::Ceil:
        if (num > 0) ++q;
        break;
      case Round::HalfUp: {
        i128 a = rem < 0 ? -rem : rem;
        if (2 * a >= den) q += (num < 0 ? -1 : 1);
        break;
      }
    }
  }
  if (q > INT64_MAX || q < INT64_MIN) throw std::overflow_error("div_round: result overflows int64");
  return static_cast<int64_t>(q);
}

// Exact decimal text <-> scaled integer. Rejects more decimals than `dp`
// instead of silently rounding: an input file with 3-dp money is an error.
int64_t parse_fixed(std::string_view s, int dp);
std::string format_fixed(int64_t v, int dp);

#define FL_FIXED_TYPE(Name, field, DP)                                              \
  struct Name {                                                                     \
    int64_t field = 0;                                                              \
    static constexpr int kDp = DP;                                                  \
    static Name parse(std::string_view s) { return Name{parse_fixed(s, DP)}; }      \
    std::string str() const { return format_fixed(field, DP); }                     \
    friend auto operator<=>(const Name&, const Name&) = default;                    \
    Name operator+(Name o) const { return Name{field + o.field}; }                  \
    Name operator-(Name o) const { return Name{field - o.field}; }                  \
    Name operator-() const { return Name{-field}; }                                 \
    Name& operator+=(Name o) { field += o.field; return *this; }                    \
    Name& operator-=(Name o) { field -= o.field; return *this; }                    \
  };

FL_FIXED_TYPE(Money, cents, 2)
FL_FIXED_TYPE(Units, raw, 4)
FL_FIXED_TYPE(Price, raw, 4)
#undef FL_FIXED_TYPE

// Subscription: units allotted = amount / NAV, rounded DOWN to 4 dp, so the
// fund never issues more value than it received. The remainder (the
// "residual", < one 0.0001 unit) stays in the fund.
inline Units units_for(Money amount, Price nav) {
  return Units{div_round(i128(amount.cents) * 1'000'000, nav.raw, Round::Floor)};
}

// Value of units at a NAV, to the cent, half-up. Used for redemption proceeds.
inline Money value_of(Units u, Price nav) {
  return Money{div_round(i128(u.raw) * nav.raw, 1'000'000, Round::HalfUp)};
}

// NAV per unit = net assets / units outstanding, 4 dp half-up.
inline Price nav_per_unit(Money net_assets, Units outstanding) {
  return Price{div_round(i128(net_assets.cents) * 1'000'000, outstanding.raw, Round::HalfUp)};
}

// Market value of an integer share quantity, half-up to the cent.
inline Money market_value(int64_t qty, Price p) {
  return Money{div_round(i128(qty) * p.raw, 100, Round::HalfUp)};
}

// Management fee for `days` calendar days on `base` at `ppm` per annum
// (7500 ppm = 0.75 %), ACT/365, half-up to the cent.
inline Money accrued_fee(Money base, int64_t ppm, int days) {
  if (base.cents <= 0 || days <= 0) return Money{0};
  return Money{div_round(i128(base.cents) * ppm * days, i128(1'000'000) * 365, Round::HalfUp)};
}

// share = total * weight / weight_sum, half-up. Callers give the last bucket
// the remainder so the parts always sum to the total exactly.
inline Money pro_rata(Money total, Money weight, Money weight_sum) {
  return Money{div_round(i128(total.cents) * weight.cents, weight_sum.cents, Round::HalfUp)};
}

}  // namespace fl

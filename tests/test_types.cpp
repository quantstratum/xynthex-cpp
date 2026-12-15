// SPDX-License-Identifier: MIT

#include "xynthex/types.hpp"

#include "test_assert.hpp"
#include <limits>

using namespace xynthex;

int main() {
  // Uint128 round-trip
  {
    const auto zero = Uint128::from_string("0");
    CHECK(zero.has_value() && zero->lo == 0ULL && zero->hi == 0ULL);
    CHECK(zero->to_string() == "0");

    const auto big = Uint128::from_string("340282366920938463463374607431768211455");
    CHECK(big.has_value());
    CHECK(big->lo == std::numeric_limits<uint64_t>::max());
    CHECK(big->hi == std::numeric_limits<uint64_t>::max());
    CHECK(big->to_string() == "340282366920938463463374607431768211455");

    const auto overflow = Uint128::from_string("340282366920938463463374607431768211456");
    CHECK(!overflow.has_value() && overflow.error().code == ErrorCode::Overflow);

    const auto bad = Uint128::from_string("-1");
    CHECK(!bad.has_value() && bad.error().code == ErrorCode::ParseError);
  }

  // Int128 round-trip
  {
    const auto neg = Int128::from_string("-123456789012345678901234567890");
    CHECK(neg.has_value() && neg->is_negative());
    CHECK(neg->to_string() == "-123456789012345678901234567890");

    const auto min_i128 = Int128::from_string("-170141183460469231731687303715884105728");
    CHECK(min_i128.has_value());
    CHECK(min_i128->to_string() == "-170141183460469231731687303715884105728");

    const auto pos = Int128::from_i64(-42);
    CHECK(pos.to_string() == "-42");
  }

  // Dec128 round-trip
  {
    const auto d1 = Dec128::from_string("0.001");
    CHECK(d1.has_value() && d1->scale == 3U && d1->lo == 1ULL && d1->hi == 0LL);
    CHECK(d1->to_string() == "0.001");

    const auto d2 = Dec128::from_string("-100.25");
    CHECK(d2.has_value() && d2->scale == 2U);
    CHECK(d2->to_string() == "-100.25");

    const auto d3 = Dec128::from_string("42");
    CHECK(d3.has_value() && d3->scale == 0U && d3->to_string() == "42");

    const auto bad = Dec128::from_string("12.34.56");
    CHECK(!bad.has_value());
  }

  // Unified ReasonCodes 0..31
  {
    for (uint16_t i = 0; i <= 31U; ++i) {
      const auto rc = reason_code_from_u16(i);
      CHECK(rc.has_value());
      CHECK(reason_code_name(*rc) != "Unknown");
    }
    CHECK(!reason_code_from_u16(32U).has_value());
    CHECK(reason_code_name(ReasonCode::UnknownInstrument) == "UnknownInstrument");
    CHECK(reason_code_name(ReasonCode::ReduceOnly) == "ReduceOnly");
  }

  // parse_u64 / parse_i64
  {
    CHECK(parse_u64("18446744073709551615").value() == std::numeric_limits<uint64_t>::max());
    CHECK(!parse_u64("18446744073709551616").has_value());
    CHECK(parse_i64("-9223372036854775808").value() == std::numeric_limits<int64_t>::min());
    CHECK(!parse_i64("-9223372036854775809").has_value());
  }

  return 0;
}

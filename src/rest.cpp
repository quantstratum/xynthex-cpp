// SPDX-License-Identifier: MIT

#include "xynthex/rest.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>

namespace xynthex {
namespace {

constexpr size_t kMaxHttpHeaderBytes = 65536U;
constexpr size_t kMaxHttpBodyBytes = 32U * 1024U * 1024U;
constexpr size_t kMaxErrorBodyChars = 512U;

std::string_view trim_ascii_whitespace(std::string_view sv) {
  auto is_ws = [](char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f';
  };
  while (!sv.empty() && is_ws(sv.front())) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && is_ws(sv.back())) {
    sv.remove_suffix(1);
  }
  return sv;
}

std::string to_lower_ascii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (char ch : sv) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

std::string_view trim_ows(std::string_view sv) {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
    sv.remove_suffix(1);
  }
  return sv;
}

std::optional<uint64_t> parse_retry_after(const HttpResponse& resp) {
  for (const auto& [name, value] : resp.headers) {
    if (to_lower_ascii(name) == "retry-after") {
      auto parsed = parse_u64(trim_ows(value));
      if (parsed) {
        return *parsed;
      }
    }
  }
  return std::nullopt;
}

Result<size_t> parse_hex_size(std::string_view sv) {
  const size_t semi = sv.find(';');
  if (semi != std::string_view::npos) {
    sv = sv.substr(0, semi);
  }
  sv = trim_ows(sv);
  if (sv.empty()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "empty chunk size"));
  }
  size_t value = 0;
  for (char ch : sv) {
    size_t digit = 0;
    if (ch >= '0' && ch <= '9') {
      digit = static_cast<size_t>(ch - '0');
    } else if (ch >= 'a' && ch <= 'f') {
      digit = static_cast<size_t>(10 + (ch - 'a'));
    } else if (ch >= 'A' && ch <= 'F') {
      digit = static_cast<size_t>(10 + (ch - 'A'));
    } else {
      return std::unexpected(Error::make(ErrorCode::ParseError, "invalid hex digit in chunk size"));
    }
    if (value > (kMaxHttpBodyBytes - digit) / 16U) {
      return std::unexpected(Error::make(ErrorCode::FrameTooLarge, "chunk size exceeds limit"));
    }
    value = value * 16U + digit;
  }
  return value;
}

Result<uint64_t> json_u64_field(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return 0ULL;
  }
  if (it->is_string()) {
    return parse_u64(it->get_ref<const std::string&>());
  }
  if (it->is_number_unsigned()) {
    return it->get<uint64_t>();
  }
  return std::unexpected(
      Error::make(ErrorCode::ParseError, "expected u64 string or integer for " + std::string(key)));
}

Result<uint32_t> json_u32_field(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return 0U;
  }
  if (it->is_number_unsigned()) {
    const uint64_t v = it->get<uint64_t>();
    if (v > 0xFFFFFFFFULL) {
      return std::unexpected(Error::make(ErrorCode::Overflow, "u32 overflow for " + std::string(key)));
    }
    return static_cast<uint32_t>(v);
  }
  return std::unexpected(
      Error::make(ErrorCode::ParseError, "expected u32 integer for " + std::string(key)));
}

std::string json_string_or_empty(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it != obj.end() && it->is_string()) {
    return it->get_ref<const std::string&>();
  }
  return {};
}

bool json_bool_or_false(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it != obj.end() && it->is_boolean()) {
    return it->get<bool>();
  }
  return false;
}

std::optional<std::string> json_opt_string(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it != obj.end() && it->is_string()) {
    return it->get_ref<const std::string&>();
  }
  return std::nullopt;
}

std::optional<bool> json_opt_bool(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it != obj.end() && it->is_boolean()) {
    return it->get<bool>();
  }
  return std::nullopt;
}

Result<std::optional<PositionSide>> json_opt_position_side(const nlohmann::json& obj,
                                                           std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return std::nullopt;
  }
  if (!it->is_string()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "expected positionSide string for " + std::string(key)));
  }
  auto ps = parse_position_side(it->get_ref<const std::string&>());
  if (!ps) {
    return std::unexpected(ps.error());
  }
  return *ps;
}

Result<std::optional<PositionMode>> json_opt_position_mode(const nlohmann::json& obj,
                                                           std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return std::nullopt;
  }
  if (!it->is_string()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "expected positionMode string for " + std::string(key)));
  }
  auto pm = parse_position_mode(it->get_ref<const std::string&>());
  if (!pm) {
    return std::unexpected(pm.error());
  }
  return *pm;
}

std::optional<PositionSide> position_side_from_reports(const std::vector<nlohmann::json>& reports) {
  for (const auto& rep : reports) {
    if (!rep.is_object()) {
      continue;
    }
    const auto it = rep.find("positionSide");
    if (it != rep.end() && it->is_string()) {
      auto ps = parse_position_side(it->get_ref<const std::string&>());
      if (ps) {
        return *ps;
      }
    }
  }
  return std::nullopt;
}

std::optional<uint64_t> display_qty_from_reports(const std::vector<nlohmann::json>& reports) {
  for (const auto& rep : reports) {
    if (!rep.is_object()) {
      continue;
    }
    const auto it = rep.find("displayQty");
    if (it == rep.end() || it->is_null()) {
      continue;
    }
    if (it->is_string()) {
      if (auto v = parse_u64(it->get_ref<const std::string&>())) {
        return *v;
      }
    } else if (it->is_number_unsigned()) {
      return it->get<uint64_t>();
    }
  }
  return std::nullopt;
}

Result<std::optional<uint64_t>> json_opt_u64(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return std::nullopt;
  }
  if (it->is_string()) {
    auto v = parse_u64(it->get_ref<const std::string&>());
    if (!v) {
      return std::unexpected(v.error());
    }
    return *v;
  }
  if (it->is_number_unsigned()) {
    return it->get<uint64_t>();
  }
  return std::unexpected(
      Error::make(ErrorCode::ParseError, "expected u64 string or integer for " + std::string(key)));
}

Result<std::optional<uint32_t>> json_opt_u32(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return std::nullopt;
  }
  if (it->is_number_unsigned()) {
    const uint64_t v = it->get<uint64_t>();
    if (v > 0xFFFFFFFFULL) {
      return std::unexpected(Error::make(ErrorCode::Overflow, "u32 overflow for " + std::string(key)));
    }
    return static_cast<uint32_t>(v);
  }
  return std::unexpected(
      Error::make(ErrorCode::ParseError, "expected u32 integer for " + std::string(key)));
}

Result<int64_t> json_i64_field(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return 0LL;
  }
  if (it->is_string()) {
    return parse_i64(it->get_ref<const std::string&>());
  }
  if (it->is_number_integer()) {
    return it->get<int64_t>();
  }
  return std::unexpected(
      Error::make(ErrorCode::ParseError, "expected i64 string or integer for " + std::string(key)));
}

Result<Int128> json_i128_field(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return Int128{};
  }
  if (it->is_string()) {
    return Int128::from_string(it->get_ref<const std::string&>());
  }
  if (it->is_number_integer()) {
    return Int128::from_i64(it->get<int64_t>());
  }
  return std::unexpected(
      Error::make(ErrorCode::ParseError, "expected i128 string or integer for " + std::string(key)));
}

Result<std::optional<Int128>> json_opt_i128(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return std::nullopt;
  }
  if (it->is_string()) {
    auto v = Int128::from_string(it->get_ref<const std::string&>());
    if (!v) {
      return std::unexpected(v.error());
    }
    return *v;
  }
  if (it->is_number_integer()) {
    return Int128::from_i64(it->get<int64_t>());
  }
  return std::unexpected(
      Error::make(ErrorCode::ParseError, "expected i128 string or integer for " + std::string(key)));
}

std::vector<nlohmann::json> json_array_or_empty(const nlohmann::json& obj, std::string_view key) {
  std::vector<nlohmann::json> out;
  const auto it = obj.find(std::string(key));
  if (it != obj.end() && it->is_array()) {
    out.reserve(it->size());
    for (const auto& elem : *it) {
      out.push_back(elem);
    }
  }
  return out;
}

Result<OrderView> parse_order_view(nlohmann::json&& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "order view must be a json object"));
  }
  auto top_pos_side = json_opt_position_side(j, "positionSide");
  auto top_display_qty = json_opt_u64(j, "displayQty");
  if (!top_pos_side || !top_display_qty) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "malformed fields in OrderView"));
  }
  OrderView view;
  const auto it = j.find("order");
  if (it != j.end() && !it->is_null()) {
    auto ord = parse_open_order(*it);
    if (!ord) {
      return std::unexpected(ord.error());
    }
    view.order = std::move(*ord);
  }
  view.reports = json_array_or_empty(j, "reports");
  if (top_pos_side->has_value()) {
    view.position_side = *top_pos_side;
  } else if (view.order.has_value() && view.order->position_side.has_value()) {
    view.position_side = view.order->position_side;
  } else {
    view.position_side = position_side_from_reports(view.reports);
  }
  if (top_display_qty->has_value()) {
    view.display_qty = *top_display_qty;
  } else if (view.order.has_value() && view.order->display_qty.has_value()) {
    view.display_qty = view.order->display_qty;
  } else {
    view.display_qty = display_qty_from_reports(view.reports);
  }
  view.raw = std::move(j);
  return view;
}

Result<OrderAnswer> parse_order_answer(nlohmann::json&& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "order answer must be a json object"));
  }
  auto order_id = json_opt_u64(j, "orderId");
  auto cl_ord_id = json_opt_u64(j, "clOrdId");
  auto trigger_id = json_opt_u64(j, "triggerId");
  auto cum_qty = json_opt_u64(j, "cumQty");
  auto leaves = json_opt_u64(j, "leaves");
  auto top_pos_side = json_opt_position_side(j, "positionSide");
  auto top_display_qty = json_opt_u64(j, "displayQty");
  if (!order_id || !cl_ord_id || !trigger_id || !cum_qty || !leaves || !top_pos_side ||
      !top_display_qty) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed numeric field in OrderAnswer"));
  }
  OrderAnswer ans;
  ans.outcome = json_string_or_empty(j, "outcome");
  ans.reason = json_opt_string(j, "reason");
  ans.order_id = *order_id;
  ans.cl_ord_id = *cl_ord_id;
  ans.trigger_id = *trigger_id;
  ans.status = json_opt_string(j, "status");
  ans.cum_qty = *cum_qty;
  ans.leaves = *leaves;
  ans.reports = json_array_or_empty(j, "reports");
  ans.position_side =
      top_pos_side->has_value() ? *top_pos_side : position_side_from_reports(ans.reports);
  ans.display_qty =
      top_display_qty->has_value() ? *top_display_qty : display_qty_from_reports(ans.reports);
  ans.raw = std::move(j);
  return ans;
}

Result<MassCancelAnswer> parse_mass_cancel_answer(nlohmann::json&& j) {
  if (!j.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "mass cancel answer must be a json object"));
  }
  auto orders = json_opt_u32(j, "orders");
  auto triggers_cancelled = json_opt_u32(j, "triggersCancelled");
  if (!orders || !triggers_cancelled) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "malformed numeric field in MassCancelAnswer"));
  }
  MassCancelAnswer ans;
  ans.outcome = json_string_or_empty(j, "outcome");
  ans.reason = json_opt_string(j, "reason");
  ans.orders = *orders;
  ans.triggers_cancelled = *triggers_cancelled;
  ans.reports = json_array_or_empty(j, "reports");
  ans.raw = std::move(j);
  return ans;
}

Result<SessionAnswer> parse_session_answer(nlohmann::json&& j) {
  if (!j.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "session answer must be a json object"));
  }
  auto sess = json_opt_u32(j, "session");
  if (!sess) {
    return std::unexpected(sess.error());
  }
  SessionAnswer ans;
  ans.session = *sess;
  ans.cod = json_opt_string(j, "cod");
  ans.closed = json_opt_bool(j, "closed");
  ans.raw = std::move(j);
  return ans;
}

nlohmann::json serialize_replace_body(const ReplaceBody& body) {
  return nlohmann::json{
      {"price", body.price.to_string()},
      {"qty", std::to_string(body.qty)},
  };
}

Result<InstrumentDefinition> parse_instrument_definition(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "instrument definition must be an object"));
  }
  auto inst = json_u32_field(j, "instrument");
  auto min_qty = json_u64_field(j, "minQty");
  auto max_qty = json_u64_field(j, "maxQty");
  auto fee_sched = json_u32_field(j, "feeSchedule");
  auto expiry = json_u64_field(j, "expiry");
  auto listing = json_u64_field(j, "listingTime");
  if (!inst || !min_qty || !max_qty || !fee_sched || !expiry || !listing) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed numeric field in instrumentDefinition"));
  }
  InstrumentDefinition def;
  def.instrument = *inst;
  def.symbol = json_string_or_empty(j, "symbol");
  def.kind = json_string_or_empty(j, "kind");
  def.underlying = json_string_or_empty(j, "underlying");
  def.quote = json_string_or_empty(j, "quote");
  def.settlement = json_string_or_empty(j, "settlement");
  def.contract_size = json_string_or_empty(j, "contractSize");
  def.tick = json_string_or_empty(j, "tick");
  def.lot = json_string_or_empty(j, "lot");
  def.min_qty = *min_qty;
  def.max_qty = *max_qty;
  def.fee_schedule = *fee_sched;
  def.expiry = *expiry;
  def.listing_time = *listing;
  def.strike = json_string_or_empty(j, "strike");
  def.put_call = json_string_or_empty(j, "putCall");
  def.status = json_string_or_empty(j, "status");
  def.raw = j;
  return def;
}

std::string build_candle_query_string(const CandleQuery& q) {
  std::string qs;
  auto append_param = [&](std::string_view k, const std::string& v) {
    qs.push_back(qs.empty() ? '?' : '&');
    qs.append(k);
    qs.push_back('=');
    qs.append(url_encode(v));
  };
  if (q.tf.has_value()) {
    append_param("tf", *q.tf);
  }
  if (q.from.has_value()) {
    append_param("from", std::to_string(*q.from));
  }
  if (q.to.has_value()) {
    append_param("to", std::to_string(*q.to));
  }
  if (q.limit.has_value()) {
    append_param("limit", std::to_string(*q.limit));
  }
  if (q.segment.has_value()) {
    append_param("segment", *q.segment);
  }
  return qs;
}

Result<ClosedTotals> parse_closed_totals(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "closed totals must be a json object"));
  }
  auto realised = json_i128_field(j, "realised");
  auto fees = json_i128_field(j, "fees");
  auto funding = json_i128_field(j, "funding");
  if (!realised || !fees || !funding) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in ClosedTotals"));
  }
  ClosedTotals out;
  out.realised = *realised;
  out.fees = *fees;
  out.funding = *funding;
  return out;
}

Result<Liquidation> parse_liquidation(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "liquidation must be a json object"));
  }
  auto seq = json_u64_field(j, "seq");
  auto t = json_u64_field(j, "t");
  if (!seq || !t) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in Liquidation"));
  }
  Liquidation out;
  out.state = json_string_or_empty(j, "state");
  out.outcome = json_string_or_empty(j, "outcome");
  out.seq = *seq;
  out.t = *t;
  out.raw = j;
  return out;
}

Result<SettledRow> parse_settled_row(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "settled row must be a json object"));
  }
  auto seq = json_u64_field(j, "seq");
  auto t = json_u64_field(j, "t");
  auto instrument = json_u32_field(j, "instrument");
  auto lots = json_i64_field(j, "lots");
  auto cash = json_i128_field(j, "cash");
  auto pos_side = json_opt_position_side(j, "positionSide");
  if (!seq || !t || !instrument || !lots || !cash || !pos_side) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in SettledRow"));
  }
  SettledRow out;
  out.seq = *seq;
  out.t = *t;
  out.instrument = *instrument;
  out.lots = *lots;
  out.price = json_string_or_empty(j, "price");
  out.cash = *cash;
  out.at_run_start = json_opt_string(j, "atRunStart");
  out.raw = j;
  out.position_side = *pos_side;
  return out;
}

Result<AccountPreviousRun> parse_account_previous_run(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "account previousRun must be a json object"));
  }
  auto realised = json_i128_field(j, "realised");
  auto fees = json_i128_field(j, "fees");
  auto funding = json_i128_field(j, "funding");
  if (!realised || !fees || !funding) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "malformed fields in AccountPreviousRun"));
  }
  AccountPreviousRun out;
  out.run_id = json_string_or_empty(j, "runId");
  out.realised = *realised;
  out.fees = *fees;
  out.funding = *funding;
  out.raw = j;
  return out;
}

Result<RunRow> parse_run_row(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "run row must be a json object"));
  }
  auto start_wall = json_u64_field(j, "startWall");
  auto end_wall = json_opt_u64(j, "endWall");
  auto start_t = json_u64_field(j, "startT");
  auto end_t = json_opt_u64(j, "endT");
  if (!start_wall || !end_wall || !start_t || !end_t) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in RunRow"));
  }
  RunRow out;
  out.run_id = json_string_or_empty(j, "runId");
  out.status = json_string_or_empty(j, "status");
  out.start_wall = *start_wall;
  out.end_wall = *end_wall;
  out.start_t = *start_t;
  out.end_t = *end_t;
  out.raw = j;
  return out;
}

Result<Greeks> parse_greeks(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "greeks must be a json object"));
  }
  Greeks out{};
  out.delta = json_string_or_empty(j, "delta");
  out.gamma = json_string_or_empty(j, "gamma");
  out.vega = json_string_or_empty(j, "vega");
  out.theta = json_string_or_empty(j, "theta");
  return out;
}

Result<Mark> parse_mark(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "mark must be a json object"));
  }
  auto inst = json_u32_field(j, "instrument");
  auto inst_seq = json_u64_field(j, "instSeq");
  auto open_interest = json_opt_u64(j, "openInterest");
  if (!inst || !inst_seq || !open_interest) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in Mark"));
  }
  Mark out{};
  out.instrument = *inst;
  out.inst_seq = *inst_seq;
  out.value = json_string_or_empty(j, "value");
  out.open_interest = *open_interest;
  out.status = json_string_or_empty(j, "status");
  if (const auto it = j.find("greeks"); it != j.end() && !it->is_null()) {
    auto g = parse_mark_greeks(*it);
    if (!g) {
      return std::unexpected(g.error());
    }
    out.greeks = std::move(*g);
  }
  out.raw = j;
  return out;
}

std::string build_positions_query_string(const PositionsQuery& q) {
  std::string qs;
  auto append_param = [&](std::string_view k, std::string_view v) {
    qs.push_back(qs.empty() ? '?' : '&');
    qs.append(k);
    qs.push_back('=');
    qs.append(url_encode(v));
  };
  if (q.instrument.has_value()) {
    append_param("instrument", std::to_string(*q.instrument));
  }
  if (q.underlying.has_value()) {
    append_param("underlying", *q.underlying);
  }
  if (q.kind.has_value()) {
    append_param("kind", *q.kind);
  }
  for (const auto& pid : q.position_ids) {
    append_param("positionId", pid);
  }
  if (q.ids.has_value()) {
    append_param("ids", *q.ids);
  }
  if (q.limit.has_value()) {
    append_param("limit", std::to_string(*q.limit));
  }
  if (q.cursor.has_value()) {
    append_param("cursor", *q.cursor);
  }
  if (q.include_greeks.has_value()) {
    append_param("includeGreeks", *q.include_greeks ? "true" : "false");
  }
  return qs;
}

}  // namespace

Result<OpenOrder> parse_open_order(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "open order must be a json object"));
  }
  auto order_id = json_u64_field(j, "orderId");
  auto cl_ord_id = json_u64_field(j, "clOrdId");
  auto session = json_u32_field(j, "session");
  auto instrument = json_u32_field(j, "instrument");
  auto side = side_from_ws(json_string_or_empty(j, "side"));
  auto price = Uint128::from_string(json_string_or_empty(j, "price"));
  auto leaves = json_u64_field(j, "leaves");
  auto cum_qty = json_u64_field(j, "cumQty");
  auto pos_side = json_opt_position_side(j, "positionSide");
  auto display_qty = json_opt_u64(j, "displayQty");
  if (!order_id || !cl_ord_id || !session || !instrument || !side || !price || !leaves || !cum_qty ||
      !pos_side || !display_qty) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in OpenOrder"));
  }
  OpenOrder out{};
  out.order_id = *order_id;
  out.cl_ord_id = *cl_ord_id;
  out.session = *session;
  out.instrument = *instrument;
  out.side = *side;
  out.price = *price;
  out.leaves = *leaves;
  out.cum_qty = *cum_qty;
  out.status = json_string_or_empty(j, "status");
  out.raw = j;
  out.position_side = *pos_side;
  out.display_qty = *display_qty;
  return out;
}

Result<std::vector<LevelOrder>> parse_level_orders(const nlohmann::json& arr) {
  if (!arr.is_array()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "level orders must be a json array"));
  }
  std::vector<LevelOrder> out;
  out.reserve(arr.size());
  for (const auto& elem : arr) {
    if (!elem.is_object()) {
      return std::unexpected(
          Error::make(ErrorCode::ParseError, "level order entry must be a json object"));
    }
    auto oid = json_u64_field(elem, "orderId");
    auto qty = json_u64_field(elem, "qty");
    if (!oid || !qty) {
      return std::unexpected(Error::make(ErrorCode::ParseError, "malformed LevelOrder entry"));
    }
    out.push_back(LevelOrder{*oid, *qty});
  }
  return out;
}

Result<CollateralTotals> parse_collateral_totals(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "collateral totals must be a json object"));
  }
  auto seq = json_u64_field(j, "seq");
  auto t = json_u64_field(j, "t");
  auto cash = json_i128_field(j, "cash");
  auto xyz = json_i128_field(j, "xyz");
  auto equity = json_i128_field(j, "equity");
  auto collateral = json_i128_field(j, "collateral");
  auto im = json_i128_field(j, "im");
  auto mm = json_i128_field(j, "mm");
  if (!seq || !t || !cash || !xyz || !equity || !collateral || !im || !mm) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "malformed fields in CollateralTotals"));
  }
  CollateralTotals out{};
  out.seq = *seq;
  out.t = *t;
  out.cash = *cash;
  out.xyz = *xyz;
  out.equity = *equity;
  out.collateral = *collateral;
  out.im = *im;
  out.mm = *mm;
  if (const auto it = j.find("closed"); it != j.end() && !it->is_null()) {
    auto closed = parse_closed_totals(*it);
    if (!closed) {
      return std::unexpected(closed.error());
    }
    out.closed = *closed;
  }
  out.raw = j;
  return out;
}

Result<MarkGreeks> parse_mark_greeks(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "mark greeks must be a json object"));
  }
  MarkGreeks out{};
  out.forward = json_string_or_empty(j, "forward");
  out.iv = json_opt_string(j, "iv");
  out.delta = json_string_or_empty(j, "delta");
  out.gamma = json_string_or_empty(j, "gamma");
  out.vega = json_string_or_empty(j, "vega");
  out.theta = json_string_or_empty(j, "theta");
  out.raw = j;
  return out;
}

Result<PositionGreeks> parse_position_greeks(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "position greeks must be a json object"));
  }
  PositionGreeks out{};
  out.forward = json_string_or_empty(j, "forward");
  out.iv = json_opt_string(j, "iv");
  if (const auto it = j.find("unit"); it != j.end() && !it->is_null()) {
    auto g = parse_greeks(*it);
    if (!g) {
      return std::unexpected(g.error());
    }
    out.unit = std::move(*g);
  }
  if (const auto it = j.find("position"); it != j.end() && !it->is_null()) {
    auto g = parse_greeks(*it);
    if (!g) {
      return std::unexpected(g.error());
    }
    out.position = std::move(*g);
  }
  out.raw = j;
  return out;
}

Result<UnderlyingGreeks> parse_underlying_greeks(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "underlying greeks must be a json object"));
  }
  UnderlyingGreeks out{};
  out.underlying = json_string_or_empty(j, "underlying");
  out.delta = json_string_or_empty(j, "delta");
  out.gamma = json_string_or_empty(j, "gamma");
  out.vega = json_string_or_empty(j, "vega");
  out.theta = json_string_or_empty(j, "theta");
  out.raw = j;
  return out;
}

Result<PositionView> parse_position_view(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "position view must be a json object"));
  }
  auto instrument = json_u32_field(j, "instrument");
  auto lots = json_i64_field(j, "lots");
  auto basis = json_i128_field(j, "basis");
  auto realised = json_i128_field(j, "realised");
  auto fees = json_i128_field(j, "fees");
  auto funding = json_i128_field(j, "funding");
  auto upnl = json_opt_i128(j, "upnl");
  auto im = json_opt_i128(j, "im");
  auto mm = json_opt_i128(j, "mm");
  auto pos_side = json_opt_position_side(j, "positionSide");
  if (!instrument || !lots || !basis || !realised || !fees || !funding || !upnl || !im || !mm ||
      !pos_side) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in PositionView"));
  }
  PositionView out{};
  out.position_id = json_string_or_empty(j, "positionId");
  out.instrument = *instrument;
  out.lots = *lots;
  out.basis = *basis;
  out.realised = *realised;
  out.fees = *fees;
  out.funding = *funding;
  out.entry_price = json_opt_string(j, "entryPrice");
  out.mark = json_opt_string(j, "mark");
  out.upnl = *upnl;
  out.im = *im;
  out.mm = *mm;
  if (const auto it = j.find("greeks"); it != j.end() && !it->is_null()) {
    auto g = parse_position_greeks(*it);
    if (!g) {
      return std::unexpected(g.error());
    }
    out.greeks = std::move(*g);
  }
  out.raw = j;
  out.position_side = *pos_side;
  return out;
}

std::string url_encode(std::string_view input) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(input.size() * 3U);
  for (unsigned char c : input) {
    const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
    if (unreserved) {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[(c >> 4U) & 0x0FU]);
      out.push_back(kHex[c & 0x0FU]);
    }
  }
  return out;
}

Result<HttpResponse> read_http_response(ByteStream& stream) {
  std::string raw;
  raw.reserve(4096U);
  std::array<uint8_t, 4096U> chunk{};
  size_t header_end = std::string::npos;

  while (header_end == std::string::npos) {
    auto n = stream.read_some(chunk);
    if (!n) {
      return std::unexpected(n.error());
    }
    if (*n == 0U) {
      return std::unexpected(
          Error::make(ErrorCode::ConnectionClosed, "eof before end of http response headers"));
    }
    raw.append(reinterpret_cast<const char*>(chunk.data()), *n);
    header_end = raw.find("\r\n\r\n");
    if (header_end == std::string::npos && raw.size() > kMaxHttpHeaderBytes) {
      return std::unexpected(
          Error::make(ErrorCode::FrameTooLarge, "http response headers exceed limit"));
    }
  }

  const std::string_view header_block(raw.data(), header_end);
  const size_t first_crlf = header_block.find("\r\n");
  const std::string_view status_line =
      first_crlf == std::string_view::npos ? header_block : header_block.substr(0, first_crlf);

  const size_t sp1 = status_line.find(' ');
  if (sp1 == std::string_view::npos || !status_line.starts_with("HTTP/")) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "malformed http status line"));
  }
  const std::string_view after_sp1 = status_line.substr(sp1 + 1U);
  if (after_sp1.size() < 3U) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "truncated http status code"));
  }
  auto status_parsed = parse_u64(after_sp1.substr(0, 3U));
  if (!status_parsed || *status_parsed > 999ULL) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "invalid http status code"));
  }

  HttpResponse resp;
  resp.status_code = static_cast<uint16_t>(*status_parsed);

  bool chunked = false;
  std::optional<size_t> content_length;

  size_t pos = (first_crlf == std::string_view::npos) ? header_block.size() : first_crlf + 2U;
  while (pos < header_block.size()) {
    const size_t next = header_block.find("\r\n", pos);
    const std::string_view line = (next == std::string_view::npos)
                                      ? header_block.substr(pos)
                                      : header_block.substr(pos, next - pos);
    pos = (next == std::string_view::npos) ? header_block.size() : next + 2U;

    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) {
      continue;
    }
    const std::string_view name = trim_ows(line.substr(0, colon));
    const std::string_view value = trim_ows(line.substr(colon + 1U));
    resp.headers.emplace_back(std::string(name), std::string(value));

    const std::string lower_name = to_lower_ascii(name);
    if (lower_name == "content-length") {
      auto cl = parse_u64(value);
      if (!cl || *cl > kMaxHttpBodyBytes) {
        return std::unexpected(Error::make(ErrorCode::ProtocolError, "invalid content-length"));
      }
      content_length = static_cast<size_t>(*cl);
    } else if (lower_name == "transfer-encoding") {
      if (to_lower_ascii(value).find("chunked") != std::string::npos) {
        chunked = true;
      }
    }
  }

  std::string remainder = raw.substr(header_end + 4U);

  if (chunked) {
    auto ensure_bytes = [&](size_t needed) -> Result<void> {
      while (remainder.size() < needed) {
        auto n = stream.read_some(chunk);
        if (!n) {
          return std::unexpected(n.error());
        }
        if (*n == 0U) {
          return std::unexpected(
              Error::make(ErrorCode::ConnectionClosed, "unexpected eof in chunked body"));
        }
        remainder.append(reinterpret_cast<const char*>(chunk.data()), *n);
      }
      return {};
    };

    size_t cursor = 0;
    for (;;) {
      size_t line_end = remainder.find("\r\n", cursor);
      while (line_end == std::string::npos) {
        auto n = stream.read_some(chunk);
        if (!n) {
          return std::unexpected(n.error());
        }
        if (*n == 0U) {
          return std::unexpected(
              Error::make(ErrorCode::ConnectionClosed, "eof reading chunk size line"));
        }
        remainder.append(reinterpret_cast<const char*>(chunk.data()), *n);
        line_end = remainder.find("\r\n", cursor);
      }
      const std::string_view size_line(remainder.data() + cursor, line_end - cursor);
      auto chunk_len = parse_hex_size(size_line);
      if (!chunk_len) {
        return std::unexpected(chunk_len.error());
      }
      cursor = line_end + 2U;
      if (*chunk_len == 0U) {
        break;
      }
      if (resp.body.size() + *chunk_len > kMaxHttpBodyBytes) {
        return std::unexpected(Error::make(ErrorCode::FrameTooLarge, "http body exceeds limit"));
      }
      auto ok = ensure_bytes(cursor + *chunk_len + 2U);
      if (!ok) {
        return std::unexpected(ok.error());
      }
      resp.body.append(remainder.data() + cursor, *chunk_len);
      cursor += *chunk_len + 2U;
    }
  } else if (content_length.has_value()) {
    resp.body = std::move(remainder);
    while (resp.body.size() < *content_length) {
      auto n = stream.read_some(chunk);
      if (!n) {
        return std::unexpected(n.error());
      }
      if (*n == 0U) {
        return std::unexpected(
            Error::make(ErrorCode::ConnectionClosed, "eof before content-length satisfied"));
      }
      resp.body.append(reinterpret_cast<const char*>(chunk.data()), *n);
    }
    if (resp.body.size() > *content_length) {
      resp.body.resize(*content_length);
    }
  } else {
    resp.body = std::move(remainder);
    for (;;) {
      auto n = stream.read_some(chunk);
      if (!n) {
        return std::unexpected(n.error());
      }
      if (*n == 0U) {
        break;
      }
      if (resp.body.size() + *n > kMaxHttpBodyBytes) {
        return std::unexpected(Error::make(ErrorCode::FrameTooLarge, "http body exceeds limit"));
      }
      resp.body.append(reinterpret_cast<const char*>(chunk.data()), *n);
    }
  }

  return resp;
}

RestClient::RestClient(std::string host, uint16_t port, std::string bearer_token,
                       StreamFactory factory)
    : host_(std::move(host)),
      port_(port),
      bearer_token_(std::move(bearer_token)),
      stream_factory_(std::move(factory)) {}

RestClient RestClient::https(std::string host, uint16_t port, std::string bearer_token,
                             TlsConfig tls_config) {
  const std::string host_copy = host;
  StreamFactory factory = [host_copy, port, tls_config]() -> Result<std::unique_ptr<ByteStream>> {
    auto tls = TlsStream::connect(host_copy, port, tls_config);
    if (!tls) {
      return std::unexpected(tls.error());
    }
    return std::unique_ptr<ByteStream>(std::move(*tls));
  };
  return RestClient(std::move(host), port, std::move(bearer_token), std::move(factory));
}

RestClient RestClient::with_stream_factory(std::string host, uint16_t port,
                                           std::string bearer_token, StreamFactory factory) {
  return RestClient(std::move(host), port, std::move(bearer_token), std::move(factory));
}

Result<HttpResponse> RestClient::perform_request(std::string_view method,
                                                 std::string_view path_and_query, bool require_auth,
                                                 std::optional<std::string_view> json_body) const {
  if (require_auth && bearer_token_.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "bearer token is required for authenticated route"));
  }
  auto stream = stream_factory_();
  if (!stream) {
    return std::unexpected(stream.error());
  }

  std::string req;
  req.reserve(256U + method.size() + path_and_query.size() + bearer_token_.size() +
              (json_body ? json_body->size() : 0U));
  req.append(method);
  req.push_back(' ');
  req.append(path_and_query);
  req.append(" HTTP/1.1\r\nHost: ");
  req.append(host_);
  if (port_ != 443U && port_ != 80U) {
    req.push_back(':');
    req.append(std::to_string(port_));
  }
  req.append("\r\nAccept: application/json\r\nUser-Agent: xynthex-cpp/0.11.3\r\nConnection: close\r\n");
  if (require_auth) {
    req.append("Authorization: Bearer ");
    req.append(bearer_token_);
    req.append("\r\n");
  }
  if (json_body.has_value()) {
    req.append("Content-Type: application/json\r\nContent-Length: ");
    req.append(std::to_string(json_body->size()));
    req.append("\r\n");
  }
  req.append("\r\n");
  if (json_body.has_value()) {
    req.append(*json_body);
  }

  const auto bytes = std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(req.data()), req.size());
  auto wr = (*stream)->write_all(bytes);
  if (!wr) {
    return std::unexpected(wr.error());
  }
  return read_http_response(**stream);
}

Result<nlohmann::json> RestClient::request_json(
    std::string_view method, std::string_view path_and_query, bool require_auth,
    const std::optional<nlohmann::json>& body) const {
  std::optional<std::string> dumped;
  std::optional<std::string_view> body_sv;
  if (body.has_value()) {
    dumped = body->dump();
    body_sv = *dumped;
  }
  auto resp = perform_request(method, path_and_query, require_auth, body_sv);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    std::string reason = "http status " + std::to_string(resp->status_code);
    std::optional<std::string> param;
    std::optional<std::string> detail;
    std::optional<uint64_t> retry_after;
    if (resp->status_code == 429U) {
      retry_after = parse_retry_after(*resp);
    }
    std::optional<std::string> text;
    std::optional<uint16_t> sub_code;
    bool has_reason = false;
    bool has_report_text = false;
    bool parsed_json = false;
    try {
      const auto err_json = nlohmann::json::parse(resp->body);
      parsed_json = true;
      if (err_json.is_object()) {
        if (err_json.contains("reason") && err_json["reason"].is_string()) {
          reason = err_json["reason"].get<std::string>();
          has_reason = true;
        }
        param = json_opt_string(err_json, "param");
        detail = json_opt_string(err_json, "detail");
        if (const auto rep_it = err_json.find("reports");
            rep_it != err_json.end() && rep_it->is_array() && !rep_it->empty() &&
            (*rep_it)[0].is_object()) {
          const auto& first = (*rep_it)[0];
          if (auto t = json_opt_string(first, "text"); t.has_value() && !t->empty()) {
            text = std::move(t);
            has_report_text = true;
          }
          if (const auto sc_it = first.find("subCode");
              sc_it != first.end() && sc_it->is_number_unsigned()) {
            const uint64_t raw = sc_it->get<uint64_t>();
            if (raw <= 0xFFFFULL) {
              sub_code = static_cast<uint16_t>(raw);
            }
          }
        }
        if (!has_reason) {
          if (auto err_str = json_opt_string(err_json, "error")) {
            std::string_view trimmed = trim_ascii_whitespace(*err_str);
            if (trimmed.size() > kMaxErrorBodyChars) {
              trimmed = trimmed.substr(0, kMaxErrorBodyChars);
            }
            if (!trimmed.empty()) {
              reason.append(": ");
              reason.append(trimmed);
              if (!text.has_value()) {
                text = std::string(trimmed);
              }
            }
          }
        }
      }
    } catch (...) {
      // Non-JSON error body handled below.
    }
    if (!parsed_json) {
      std::string_view trimmed = trim_ascii_whitespace(resp->body);
      if (trimmed.size() > kMaxErrorBodyChars) {
        trimmed = trimmed.substr(0, kMaxErrorBodyChars);
      }
      if (!trimmed.empty()) {
        reason.append(": ");
        reason.append(trimmed);
        text = std::string(trimmed);
      }
    }
    if (has_report_text && text.has_value()) {
      reason.append(" (");
      reason.append(*text);
      reason.push_back(')');
    }
    return std::unexpected(Error::make(ErrorCode::HttpError, std::move(reason), resp->status_code,
                                       std::move(param), std::move(detail), retry_after,
                                       std::move(text), sub_code));
  }

  try {
    return nlohmann::json::parse(resp->body);
  } catch (const std::exception& ex) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, std::string("json parse error: ") + ex.what()));
  }
}

Result<nlohmann::json> RestClient::get_json(std::string_view path_and_query,
                                            bool require_auth) const {
  return request_json("GET", path_and_query, require_auth, std::nullopt);
}

Result<AuthConfig> RestClient::auth_config() const {
  auto j = get_json("/auth/config", false);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "auth/config must be a json object"));
  }
  AuthConfig cfg;
  cfg.api_origin = json_string_or_empty(*j, "apiOrigin");
  cfg.fix_endpoint = json_string_or_empty(*j, "fixEndpoint");
  cfg.google_enabled = json_bool_or_false(*j, "googleEnabled");
  cfg.guest_enabled = json_bool_or_false(*j, "guestEnabled");
  cfg.sbe_md_endpoint = json_string_or_empty(*j, "sbeMdEndpoint");
  cfg.sbe_oe_endpoint = json_string_or_empty(*j, "sbeOeEndpoint");
  cfg.raw = std::move(*j);
  return cfg;
}

Result<StatusAnswer> RestClient::status() const {
  auto j = get_json("/api/v1/status", false);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "status must be a json object"));
  }
  StatusAnswer ans{};
  ans.run_id = json_string_or_empty(*j, "runId");
  ans.phase = json_string_or_empty(*j, "phase");
  ans.sealed = json_bool_or_false(*j, "sealed");
  if (const auto it = j->find("arbitrage"); it != j->end() && !it->is_null()) {
    if (!it->is_object()) {
      return std::unexpected(
          Error::make(ErrorCode::ParseError, "arbitrage in status must be a json object"));
    }
    ArbitragePackages arb{};
    arb.started = json_string_or_empty(*it, "started");
    arb.executed = json_string_or_empty(*it, "executed");
    ans.arbitrage = std::move(arb);
  }
  ans.raw = std::move(*j);
  return ans;
}

Result<nlohmann::json> RestClient::openapi() const {
  return get_json("/api/v1/openapi.json", false);
}

Result<RunAnswer> RestClient::run() const {
  auto j = get_json("/api/v1/run", true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "run must be a json object"));
  }
  auto cash_dec = json_u32_field(*j, "cashDecimals");
  auto lag_ns = json_u64_field(*j, "lagNs");
  auto late_cnt = json_u64_field(*j, "lateCount");
  auto feed_seq = json_u64_field(*j, "feedSeq");
  auto release_t = json_u64_field(*j, "releaseT");
  if (!cash_dec || !lag_ns || !late_cnt || !feed_seq || !release_t) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed numeric fields in run answer"));
  }
  RunAnswer ans;
  ans.run_id = json_string_or_empty(*j, "runId");
  ans.phase = json_string_or_empty(*j, "phase");
  ans.sealed = json_bool_or_false(*j, "sealed");
  ans.cash_decimals = *cash_dec;
  ans.xyz_quantum = json_string_or_empty(*j, "xyzQuantum");
  ans.lag_ns = *lag_ns;
  ans.late_count = *late_cnt;
  ans.feed_seq = *feed_seq;
  ans.release_t = *release_t;
  ans.raw = std::move(*j);
  return ans;
}

Result<RunsAnswer> RestClient::runs(std::optional<uint64_t> before,
                                    std::optional<uint32_t> limit) const {
  std::string path = "/api/v1/runs";
  auto append_param = [&](std::string_view k, const std::string& v) {
    path.push_back(path.find('?') == std::string::npos ? '?' : '&');
    path.append(k);
    path.push_back('=');
    path.append(v);
  };
  if (before.has_value()) {
    append_param("before", std::to_string(*before));
  }
  if (limit.has_value()) {
    append_param("limit", std::to_string(*limit));
  }
  auto j = get_json(path, true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "runs must be a json object"));
  }
  auto next = json_opt_u64(*j, "next");
  if (!next) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed next field in runs"));
  }
  RunsAnswer ans;
  ans.next = *next;
  if (const auto it = j->find("runs"); it != j->end() && it->is_array()) {
    ans.runs.reserve(it->size());
    for (const auto& elem : *it) {
      auto row = parse_run_row(elem);
      if (!row) {
        return std::unexpected(row.error());
      }
      ans.runs.push_back(std::move(*row));
    }
  }
  ans.raw = std::move(*j);
  return ans;
}

Result<InstrumentsAnswer> RestClient::instruments(
    std::optional<std::string_view> status_filter) const {
  std::string path = "/api/v1/instruments";
  if (status_filter.has_value()) {
    path.append("?status=");
    path.append(url_encode(*status_filter));
  }
  auto j = get_json(path, true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "instruments must be a json object"));
  }
  auto def_seq = json_u64_field(*j, "defSeq");
  auto feed_seq = json_u64_field(*j, "feedSeq");
  auto release_t = json_u64_field(*j, "releaseT");
  if (!def_seq || !feed_seq || !release_t) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed sequence in instruments"));
  }
  InstrumentsAnswer ans;
  ans.run_id = json_opt_string(*j, "runId");
  ans.def_seq = *def_seq;
  ans.feed_seq = *feed_seq;
  ans.release_t = *release_t;
  if (j->contains("instruments") && (*j)["instruments"].is_array()) {
    for (const auto& elem : (*j)["instruments"]) {
      auto def = parse_instrument_definition(elem);
      if (!def) {
        return std::unexpected(def.error());
      }
      ans.instruments.push_back(std::move(*def));
    }
  }
  ans.raw = std::move(*j);
  return ans;
}

Result<InstrumentAnswer> RestClient::instrument(uint32_t id) const {
  auto j = get_json("/api/v1/instruments/" + std::to_string(id), true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object() || !j->contains("instrument")) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "missing instrument field"));
  }
  auto def = parse_instrument_definition((*j)["instrument"]);
  if (!def) {
    return std::unexpected(def.error());
  }
  auto feed_seq = json_u64_field(*j, "feedSeq");
  auto release_t = json_u64_field(*j, "releaseT");
  if (!feed_seq || !release_t) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed sequence in instrument"));
  }
  InstrumentAnswer ans;
  ans.instrument = std::move(*def);
  ans.feed_seq = *feed_seq;
  ans.release_t = *release_t;
  ans.raw = std::move(*j);
  return ans;
}

Result<nlohmann::json> RestClient::reference() const { return get_json("/api/v1/reference", true); }

Result<MarksAnswer> RestClient::marks(bool include_greeks) const {
  const std::string_view path =
      include_greeks ? "/api/v1/marks?includeGreeks=true" : "/api/v1/marks";
  auto j = get_json(path, true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "marks must be a json object"));
  }
  auto feed_seq = json_u64_field(*j, "feedSeq");
  auto release_t = json_u64_field(*j, "releaseT");
  if (!feed_seq || !release_t) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed sequence in marks"));
  }
  MarksAnswer ans{};
  ans.feed_seq = *feed_seq;
  ans.release_t = *release_t;
  if (const auto it = j->find("marks"); it != j->end() && it->is_array()) {
    ans.marks.reserve(it->size());
    for (const auto& elem : *it) {
      auto m = parse_mark(elem);
      if (!m) {
        return std::unexpected(m.error());
      }
      ans.marks.push_back(std::move(*m));
    }
  }
  ans.raw = std::move(*j);
  return ans;
}

Result<nlohmann::json> RestClient::funding(uint32_t id) const {
  return get_json("/api/v1/funding/" + std::to_string(id), true);
}

Result<BookAnswer> RestClient::book(uint32_t id, bool orders) const {
  std::string path = "/api/v1/book/" + std::to_string(id);
  if (orders) {
    path.append("?orders=true");
  }
  auto j = get_json(path, true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object() || !j->contains("book") || !(*j)["book"].is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "missing book object"));
  }
  const auto& b = (*j)["book"];
  auto inst = json_u32_field(b, "instrument");
  auto inst_seq = json_u64_field(b, "instSeq");
  auto feed_seq = json_u64_field(*j, "feedSeq");
  auto release_t = json_u64_field(*j, "releaseT");
  if (!inst || !inst_seq || !feed_seq || !release_t) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed book header fields"));
  }

  auto parse_levels = [](const nlohmann::json& arr) -> Result<std::vector<BookLevel>> {
    std::vector<BookLevel> out;
    if (!arr.is_array()) {
      return out;
    }
    for (const auto& item : arr) {
      if (item.is_object()) {
        auto px = Uint128::from_string(json_string_or_empty(item, "price"));
        auto qty = json_u64_field(item, "qty");
        if (!px || !qty) {
          return std::unexpected(Error::make(ErrorCode::ParseError, "malformed book level object"));
        }
        std::vector<LevelOrder> level_orders;
        if (const auto oit = item.find("orders"); oit != item.end() && !oit->is_null()) {
          auto parsed_orders = parse_level_orders(*oit);
          if (!parsed_orders) {
            return std::unexpected(parsed_orders.error());
          }
          level_orders = std::move(*parsed_orders);
        }
        out.push_back(BookLevel{*px, *qty, std::move(level_orders)});
      } else if (item.is_array() && item.size() >= 2U && item[0].is_string() && item[1].is_string()) {
        auto px = Uint128::from_string(item[0].get_ref<const std::string&>());
        auto qty = parse_u64(item[1].get_ref<const std::string&>());
        if (!px || !qty) {
          return std::unexpected(Error::make(ErrorCode::ParseError, "malformed book level tuple"));
        }
        out.push_back(BookLevel{*px, *qty, {}});
      }
    }
    return out;
  };

  BookAnswer ans;
  ans.instrument = *inst;
  ans.inst_seq = *inst_seq;
  ans.feed_seq = *feed_seq;
  ans.release_t = *release_t;
  if (b.contains("bids")) {
    auto bids = parse_levels(b["bids"]);
    if (!bids) {
      return std::unexpected(bids.error());
    }
    ans.bids = std::move(*bids);
  }
  if (b.contains("asks")) {
    auto asks = parse_levels(b["asks"]);
    if (!asks) {
      return std::unexpected(asks.error());
    }
    ans.asks = std::move(*asks);
  }
  if (b.contains("levels") && b["levels"].is_array()) {
    for (const auto& item : b["levels"]) {
      if (!item.is_object()) {
        return std::unexpected(Error::make(ErrorCode::ParseError, "malformed book level entry"));
      }
      auto px = Uint128::from_string(json_string_or_empty(item, "price"));
      auto qty = json_u64_field(item, "qty");
      if (!px || !qty) {
        return std::unexpected(Error::make(ErrorCode::ParseError, "malformed book level object"));
      }
      std::vector<LevelOrder> level_orders;
      if (const auto oit = item.find("orders"); oit != item.end() && !oit->is_null()) {
        auto parsed_orders = parse_level_orders(*oit);
        if (!parsed_orders) {
          return std::unexpected(parsed_orders.error());
        }
        level_orders = std::move(*parsed_orders);
      }
      const std::string side = to_lower_ascii(json_string_or_empty(item, "side"));
      if (side == "bid" || side == "buy") {
        ans.bids.push_back(BookLevel{*px, *qty, std::move(level_orders)});
      } else if (side == "ask" || side == "sell") {
        ans.asks.push_back(BookLevel{*px, *qty, std::move(level_orders)});
      } else {
        return std::unexpected(Error::make(ErrorCode::ParseError, "unknown book level side"));
      }
    }
  }
  ans.raw = std::move(*j);
  return ans;
}

Result<nlohmann::json> RestClient::trades(uint32_t id, std::optional<uint32_t> limit) const {
  std::string path = "/api/v1/trades/" + std::to_string(id);
  if (limit.has_value()) {
    path.append("?limit=");
    path.append(std::to_string(*limit));
  }
  return get_json(path, true);
}

Result<nlohmann::json> RestClient::candles(std::string_view key, const CandleQuery& query) const {
  std::string path = "/api/v1/candles/" + url_encode(key);
  path.append(build_candle_query_string(query));
  return get_json(path, true);
}

Result<nlohmann::json> RestClient::index(const CandleQuery& query) const {
  std::string path = "/api/v1/index";
  path.append(build_candle_query_string(query));
  return get_json(path, true);
}

Result<nlohmann::json> RestClient::triggers() const { return get_json("/api/v1/triggers", true); }

Result<nlohmann::json> RestClient::equity() const { return get_json("/api/v1/equity", true); }

Result<OrdersAnswer> RestClient::orders() const {
  auto j = get_json("/api/v1/orders", true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "orders must be a json object"));
  }
  OrdersAnswer ans;
  if (j->contains("orders") && (*j)["orders"].is_array()) {
    for (const auto& elem : (*j)["orders"]) {
      auto ord = parse_open_order(elem);
      if (!ord) {
        return std::unexpected(ord.error());
      }
      ans.orders.push_back(std::move(*ord));
    }
  }
  ans.raw = std::move(*j);
  return ans;
}

Result<OrderAnswer> RestClient::place_order(const NewOrderBody& body) const {
  nlohmann::json payload = {
      {"clOrdId", std::to_string(body.cl_ord_id)},
      {"side", side_to_ws(body.side)},
      {"qty", std::to_string(body.qty)},
      {"ordType", ord_type_to_ws(body.ord_type)},
  };
  if (body.instrument.has_value()) {
    payload["instrument"] = *body.instrument;
  }
  if (body.symbol.has_value()) {
    payload["symbol"] = *body.symbol;
  }
  if (body.price.has_value()) {
    payload["price"] = body.price->to_string();
  }
  if (body.tif.has_value() && *body.tif != TimeInForce::None) {
    payload["tif"] = tif_to_ws(*body.tif);
  }
  if (body.post_only) {
    payload["postOnly"] = true;
  }
  if (body.reduce_only) {
    payload["reduceOnly"] = true;
  }
  if (body.position_side.has_value()) {
    payload["positionSide"] = to_string(*body.position_side);
  }
  if (body.display_qty.has_value()) {
    payload["displayQty"] = std::to_string(*body.display_qty);
  }
  auto j = request_json("POST", "/api/v1/orders", true,
                        std::optional<nlohmann::json>(std::in_place, std::move(payload)));
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_order_answer(std::move(*j));
}

Result<MassCancelAnswer> RestClient::mass_cancel_orders(std::optional<uint32_t> instrument,
                                                        std::optional<Side> side,
                                                        std::optional<bool> triggers) const {
  std::string path = "/api/v1/orders";
  auto append_param = [&](std::string_view k, std::string_view v) {
    path.push_back(path.find('?') == std::string::npos ? '?' : '&');
    path.append(k);
    path.push_back('=');
    path.append(v);
  };
  if (instrument.has_value()) {
    append_param("instrument", std::to_string(*instrument));
  }
  if (side.has_value()) {
    append_param("side", side_to_ws(*side));
  }
  if (triggers.has_value()) {
    append_param("triggers", *triggers ? "true" : "false");
  }
  auto j = request_json("DELETE", path, true, std::nullopt);
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_mass_cancel_answer(std::move(*j));
}

Result<OrderView> RestClient::order_by_id(uint64_t order_id) const {
  auto j = get_json("/api/v1/orders/" + std::to_string(order_id), true);
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_order_view(std::move(*j));
}

Result<OrderAnswer> RestClient::replace_order_by_id(uint64_t order_id,
                                                    const ReplaceBody& body) const {
  auto j = request_json("PUT", "/api/v1/orders/" + std::to_string(order_id), true,
                        serialize_replace_body(body));
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_order_answer(std::move(*j));
}

Result<OrderAnswer> RestClient::cancel_order_by_id(uint64_t order_id) const {
  auto j = request_json("DELETE", "/api/v1/orders/" + std::to_string(order_id), true, std::nullopt);
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_order_answer(std::move(*j));
}

Result<OrderView> RestClient::order_by_client_id(uint64_t cl_ord_id) const {
  auto j = get_json("/api/v1/client-orders/" + std::to_string(cl_ord_id), true);
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_order_view(std::move(*j));
}

Result<OrderAnswer> RestClient::replace_order_by_client_id(uint64_t cl_ord_id,
                                                           const ReplaceBody& body) const {
  auto j = request_json("PUT", "/api/v1/client-orders/" + std::to_string(cl_ord_id), true,
                        serialize_replace_body(body));
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_order_answer(std::move(*j));
}

Result<OrderAnswer> RestClient::cancel_order_by_client_id(uint64_t cl_ord_id) const {
  auto j = request_json("DELETE", "/api/v1/client-orders/" + std::to_string(cl_ord_id), true,
                        std::nullopt);
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_order_answer(std::move(*j));
}

Result<OrderAnswer> RestClient::place_trigger(const PlaceTriggerBody& body) const {
  nlohmann::json payload = {
      {"clOrdId", std::to_string(body.cl_ord_id)},
      {"instrument", body.instrument},
      {"side", side_to_ws(body.side)},
      {"qty", std::to_string(body.qty)},
      {"source", trigger_source_to_ws(body.source)},
      {"op", trigger_op_to_ws(body.op)},
      {"level", body.level.to_string()},
      {"ordType", ord_type_to_ws(body.ord_type)},
  };
  if (body.price.has_value()) {
    payload["price"] = body.price->to_string();
  }
  if (body.tif.has_value() && *body.tif != TimeInForce::None) {
    payload["tif"] = tif_to_ws(*body.tif);
  }
  if (body.reduce_only) {
    payload["reduceOnly"] = true;
  }
  if (body.oco.has_value()) {
    payload["oco"] = std::to_string(*body.oco);
  }
  if (body.position_side.has_value()) {
    payload["positionSide"] = to_string(*body.position_side);
  }
  auto j = request_json("POST", "/api/v1/triggers", true, payload);
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_order_answer(std::move(*j));
}

Result<OrderAnswer> RestClient::cancel_trigger(uint64_t cl_ord_id) const {
  auto j = request_json("DELETE", "/api/v1/triggers/" + std::to_string(cl_ord_id), true,
                        std::nullopt);
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_order_answer(std::move(*j));
}

Result<FillsAnswer> RestClient::fills(std::optional<uint64_t> from,
                                      std::optional<uint32_t> limit,
                                      std::optional<bool> adl,
                                      std::optional<std::string_view> run_id) const {
  std::string path = "/api/v1/fills";
  auto append_param = [&](std::string_view k, std::string_view v) {
    path.push_back(path.find('?') == std::string::npos ? '?' : '&');
    path.append(k);
    path.push_back('=');
    path.append(v);
  };
  if (from.has_value()) {
    append_param("from", std::to_string(*from));
  }
  if (limit.has_value()) {
    append_param("limit", std::to_string(*limit));
  }
  if (adl.has_value()) {
    append_param("adl", *adl ? "true" : "false");
  }
  if (run_id.has_value()) {
    append_param("runId", url_encode(*run_id));
  }
  auto j = get_json(path, true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "fills must be a json object"));
  }
  auto through = json_u64_field(*j, "through");
  auto latest = json_u64_field(*j, "latest");
  auto oldest = json_opt_u64(*j, "oldest");
  if (!through || !latest || !oldest) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed numeric fields in fills"));
  }
  FillsAnswer ans;
  ans.run_id = json_opt_string(*j, "runId");
  ans.fills = json_array_or_empty(*j, "fills");
  ans.through = *through;
  ans.latest = *latest;
  ans.oldest = *oldest;
  ans.raw = std::move(*j);
  return ans;
}

Result<SessionAnswer> RestClient::session() const {
  auto j = get_json("/api/v1/session", true);
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_session_answer(std::move(*j));
}

Result<SessionAnswer> RestClient::close_session() const {
  auto j = request_json("DELETE", "/api/v1/session", true, std::nullopt);
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_session_answer(std::move(*j));
}

std::optional<PositionModeRejectReason> position_mode_reject_reason(const Error& err) noexcept {
  if (err.code != ErrorCode::HttpError || !err.detail_code.has_value() ||
      *err.detail_code != 409U) {
    return std::nullopt;
  }
  return parse_position_mode_reject_reason(err.message);
}

Result<PositionModeAnswer> RestClient::position_mode() const {
  auto j = get_json("/api/v1/account/position-mode", true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "position-mode must be a json object"));
  }
  auto mode = parse_position_mode(json_string_or_empty(*j, "mode"));
  if (!mode) {
    return std::unexpected(mode.error());
  }
  PositionModeAnswer ans;
  ans.mode = *mode;
  ans.raw = std::move(*j);
  return ans;
}

Result<PositionModeAnswer> RestClient::set_position_mode(PositionMode mode) const {
  const nlohmann::json payload = {
      {"mode", to_string(mode)},
  };
  auto j = request_json("PUT", "/api/v1/account/position-mode", true,
                        std::optional<nlohmann::json>(std::in_place, payload));
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "position-mode must be a json object"));
  }
  auto parsed = parse_position_mode(json_string_or_empty(*j, "mode"));
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  PositionModeAnswer ans;
  ans.mode = *parsed;
  ans.raw = std::move(*j);
  return ans;
}

Result<AccountAnswer> RestClient::account() const {
  auto j = get_json("/api/v1/account", true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "account must be a json object"));
  }
  auto seq = json_u64_field(*j, "seq");
  auto t = json_u64_field(*j, "t");
  auto position_count = json_u64_field(*j, "positionCount");
  auto pos_mode = json_opt_position_mode(*j, "positionMode");
  if (!seq || !t || !position_count || !pos_mode) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "malformed numeric fields in account"));
  }
  AccountAnswer ans;
  ans.seq = *seq;
  ans.t = *t;
  ans.position_count = *position_count;
  ans.position_mode = *pos_mode;
  if (const auto it = j->find("collateral"); it != j->end() && !it->is_null()) {
    auto col = parse_collateral_totals(*it);
    if (!col) {
      return std::unexpected(col.error());
    }
    ans.collateral = std::move(*col);
  }
  if (const auto it = j->find("liquidation"); it != j->end() && !it->is_null()) {
    auto liq = parse_liquidation(*it);
    if (!liq) {
      return std::unexpected(liq.error());
    }
    ans.liquidation = std::move(*liq);
  }
  if (const auto it = j->find("settled"); it != j->end() && it->is_array()) {
    ans.settled.reserve(it->size());
    for (const auto& elem : *it) {
      auto row = parse_settled_row(elem);
      if (!row) {
        return std::unexpected(row.error());
      }
      ans.settled.push_back(std::move(*row));
    }
  }
  if (const auto it = j->find("previousRun"); it != j->end() && !it->is_null()) {
    auto prev = parse_account_previous_run(*it);
    if (!prev) {
      return std::unexpected(prev.error());
    }
    ans.previous_run = std::move(*prev);
  }
  ans.raw = std::move(*j);
  return ans;
}

Result<PositionsAnswer> RestClient::positions(const PositionsQuery& query) const {
  std::string path = "/api/v1/positions";
  path.append(build_positions_query_string(query));
  auto j = get_json(path, true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "positions must be a json object"));
  }
  auto seq = json_u64_field(*j, "seq");
  auto t = json_u64_field(*j, "t");
  if (!seq || !t) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "malformed numeric fields in positions"));
  }
  PositionsAnswer ans;
  ans.seq = *seq;
  ans.t = *t;
  if (const auto it = j->find("positions"); it != j->end() && it->is_array()) {
    ans.positions.reserve(it->size());
    for (const auto& elem : *it) {
      auto pv = parse_position_view(elem);
      if (!pv) {
        return std::unexpected(pv.error());
      }
      ans.positions.push_back(std::move(*pv));
    }
  }
  ans.next = json_opt_string(*j, "next");
  if (const auto it = j->find("missing"); it != j->end() && it->is_array()) {
    ans.missing.reserve(it->size());
    for (const auto& elem : *it) {
      if (elem.is_string()) {
        ans.missing.push_back(elem.get<std::string>());
      }
    }
  }
  if (const auto it = j->find("greeks"); it != j->end() && it->is_array()) {
    ans.greeks.reserve(it->size());
    for (const auto& elem : *it) {
      auto ug = parse_underlying_greeks(elem);
      if (!ug) {
        return std::unexpected(ug.error());
      }
      ans.greeks.push_back(std::move(*ug));
    }
  }
  ans.raw = std::move(*j);
  return ans;
}

Result<PositionAnswer> RestClient::position(std::string_view position_id,
                                            std::optional<bool> include_greeks) const {
  std::string path = "/api/v1/positions/" + url_encode(position_id);
  if (include_greeks.has_value()) {
    path.append("?includeGreeks=");
    path.append(*include_greeks ? "true" : "false");
  }
  auto j = get_json(path, true);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object() || !j->contains("position")) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "missing position field"));
  }
  auto seq = json_u64_field(*j, "seq");
  auto t = json_u64_field(*j, "t");
  auto pos = parse_position_view((*j)["position"]);
  if (!seq || !t || !pos) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in PositionAnswer"));
  }
  PositionAnswer ans;
  ans.seq = *seq;
  ans.t = *t;
  ans.position = std::move(*pos);
  ans.raw = std::move(*j);
  return ans;
}

}  // namespace xynthex

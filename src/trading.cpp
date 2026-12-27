// SPDX-License-Identifier: MIT

#include "xynthex/trading.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <thread>
#include <unordered_map>
#include <utility>

namespace xynthex {

namespace {

constexpr size_t kMaxUnmatchedWsFrames = 4096U;

[[nodiscard]] uint64_t abs_i64(int64_t value) noexcept {
  if (value >= 0) {
    return static_cast<uint64_t>(value);
  }
  return static_cast<uint64_t>(-(value + 1)) + 1ULL;
}

[[nodiscard]] bool is_spot_kind(std::string_view kind) noexcept {
  if (kind.size() != 4U) {
    return false;
  }
  return std::tolower(static_cast<unsigned char>(kind[0])) == 's' &&
         std::tolower(static_cast<unsigned char>(kind[1])) == 'p' &&
         std::tolower(static_cast<unsigned char>(kind[2])) == 'o' &&
         std::tolower(static_cast<unsigned char>(kind[3])) == 't';
}

[[nodiscard]] bool is_rest_rejected(std::string_view outcome) noexcept {
  return outcome == "rejected" || outcome == "refused" || outcome == "error";
}

[[nodiscard]] bool is_retryable_ingress_full(const Error& err) noexcept {
  if (err.code != ErrorCode::HttpError) {
    return false;
  }
  if (!err.detail_code.has_value() || *err.detail_code != 503U) {
    return false;
  }
  if (err.message.find("IngressFull") != std::string::npos) {
    return true;
  }
  return err.detail.has_value() && err.detail->find("IngressFull") != std::string::npos;
}

template <typename Fn>
[[nodiscard]] auto retry_read_call(const ReadRetryConfig& cfg, Fn&& fn) -> decltype(fn()) {
  using Clock = std::chrono::steady_clock;
  const auto start = Clock::now();
  const auto max_wait = std::chrono::milliseconds(cfg.max_wait_ms);
  uint32_t delay_ms = cfg.initial_delay_ms == 0U ? 1U : cfg.initial_delay_ms;
  const uint32_t max_delay_ms = cfg.max_delay_ms < delay_ms ? delay_ms : cfg.max_delay_ms;

  for (;;) {
    auto res = fn();
    if (res || !is_retryable_ingress_full(res.error())) {
      return res;
    }
    if (cfg.max_wait_ms == 0U) {
      return res;
    }
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
    if (elapsed >= max_wait) {
      return res;
    }
    const auto remaining = max_wait - elapsed;
    const auto sleep_for =
        std::min<std::chrono::milliseconds>(std::chrono::milliseconds(delay_ms), remaining);
    if (sleep_for.count() <= 0) {
      return res;
    }
    std::this_thread::sleep_for(sleep_for);
    if (delay_ms < max_delay_ms) {
      delay_ms = delay_ms > (max_delay_ms / 2U) ? max_delay_ms : (delay_ms * 2U);
    }
  }
}

[[nodiscard]] std::string format_rest_rejection(const OrderAnswer& ans) {
  if (ans.reason.has_value() && !ans.reason->empty()) {
    return *ans.reason;
  }
  return ans.outcome.empty() ? std::string("rejected") : ans.outcome;
}

[[nodiscard]] std::string format_mass_cancel_rejection(const MassCancelAnswer& ans) {
  if (ans.reason.has_value() && !ans.reason->empty()) {
    return *ans.reason;
  }
  return ans.outcome.empty() ? std::string("rejected") : ans.outcome;
}

[[nodiscard]] PlaceTriggerBody to_rest_trigger_body(const TriggerTicket& ticket, uint64_t cl_ord_id,
                                                    uint64_t oco) {
  PlaceTriggerBody body;
  body.cl_ord_id = cl_ord_id;
  body.instrument = ticket.instrument;
  body.side = ticket.side;
  body.qty = ticket.qty;
  body.source = ticket.source;
  body.op = ticket.op;
  body.level = ticket.level;
  body.ord_type = ticket.ord_type;
  if (ticket.ord_type == OrdType::Limit) {
    body.price = ticket.price;
    if (ticket.tif != TimeInForce::None) {
      body.tif = ticket.tif;
    }
  } else {
    // REST market child triggers MUST omit price and tif.
    body.price = std::nullopt;
    body.tif = std::nullopt;
  }
  body.reduce_only = ticket.reduce_only;
  if (oco != 0ULL) {
    body.oco = oco;
  }
  body.position_side = ticket.position_side;
  return body;
}

[[nodiscard]] WsPlaceTrigger to_ws_trigger_req(const TriggerTicket& ticket, uint64_t req_id,
                                               uint64_t cl_ord_id, uint64_t oco) {
  WsPlaceTrigger req;
  req.req_id = req_id;
  req.cl_ord_id = cl_ord_id;
  req.instrument = ticket.instrument;
  req.side = ticket.side;
  req.qty = ticket.qty;
  req.source = ticket.source;
  req.op = ticket.op;
  req.level = ticket.level;
  req.ord_type = ticket.ord_type;
  if (ticket.ord_type == OrdType::Market) {
    // WS market child triggers MUST send price="0" and tif="".
    req.price = Uint128::from_u64(0ULL);
    req.tif = TimeInForce::None;
  } else {
    req.price = ticket.price;
    req.tif = ticket.tif;
  }
  req.reduce_only = ticket.reduce_only;
  req.oco = oco;
  req.position_side = ticket.position_side;
  return req;
}

[[nodiscard]] std::optional<uint64_t> json_extract_u64(const nlohmann::json& obj,
                                                       std::string_view key) {
  if (!obj.is_object()) {
    return std::nullopt;
  }
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return std::nullopt;
  }
  if (it->is_number_unsigned()) {
    return it->get<uint64_t>();
  }
  if (it->is_number_integer()) {
    const int64_t v = it->get<int64_t>();
    if (v >= 0) {
      return static_cast<uint64_t>(v);
    }
    return std::nullopt;
  }
  if (it->is_string()) {
    auto parsed = parse_u64(it->get_ref<const std::string&>());
    if (parsed) {
      return *parsed;
    }
  }
  return std::nullopt;
}

[[nodiscard]] std::string json_extract_string(const nlohmann::json& obj, std::string_view key) {
  if (!obj.is_object()) {
    return {};
  }
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || !it->is_string()) {
    return {};
  }
  return it->get<std::string>();
}

[[nodiscard]] bool json_matches_u64(const nlohmann::json& obj, std::string_view key,
                                    uint64_t expected) {
  const auto val = json_extract_u64(obj, key);
  return val.has_value() && *val == expected;
}

[[nodiscard]] std::string format_ws_rejection(const nlohmann::json& payload,
                                              std::string_view fallback) {
  std::string reason = json_extract_string(payload, "reason");
  const std::string detail = json_extract_string(payload, "detail");
  if (reason.empty()) {
    reason = std::string(fallback);
  }
  if (!detail.empty()) {
    reason.append(": ");
    reason.append(detail);
  }
  return reason;
}

}  // namespace

std::string_view close_skip_reason_name(CloseSkipReason reason) noexcept {
  switch (reason) {
    case CloseSkipReason::FlatPosition:
      return "FlatPosition";
    case CloseSkipReason::UnknownInstrument:
      return "UnknownInstrument";
    case CloseSkipReason::SpotInstrument:
      return "SpotInstrument";
    case CloseSkipReason::ExceedsMaxQty:
      return "ExceedsMaxQty";
  }
  return "Unknown";
}

std::string position_id_for(uint32_t instrument, std::optional<PositionSide> position_side) {
  std::string out = std::to_string(instrument);
  if (position_side.has_value()) {
    out.push_back(':');
    out.append(to_string(*position_side));
  }
  return out;
}

ClosePositionPlan plan_close_position(const PositionView& position,
                                      const InstrumentDefinition* instrument_meta,
                                      bool split_oversize) {
  ClosePositionPlan plan;
  const std::string symbol = instrument_meta != nullptr ? instrument_meta->symbol : std::string{};

  if (position.lots == 0) {
    plan.skipped = SkippedPosition{
        .instrument = position.instrument,
        .symbol = symbol,
        .lots = 0,
        .reason = CloseSkipReason::FlatPosition,
        .detail = "position is flat",
        .position_side = position.position_side,
    };
    return plan;
  }

  if (instrument_meta == nullptr) {
    plan.skipped = SkippedPosition{
        .instrument = position.instrument,
        .symbol = {},
        .lots = position.lots,
        .reason = CloseSkipReason::UnknownInstrument,
        .detail = "instrument definition not found",
        .position_side = position.position_side,
    };
    return plan;
  }

  if (is_spot_kind(instrument_meta->kind)) {
    plan.skipped = SkippedPosition{
        .instrument = position.instrument,
        .symbol = instrument_meta->symbol,
        .lots = position.lots,
        .reason = CloseSkipReason::SpotInstrument,
        .detail = "spot instruments are not closed as derivative positions",
        .position_side = position.position_side,
    };
    return plan;
  }

  const Side closing_side = position.lots > 0 ? Side::Sell : Side::Buy;
  const uint64_t size = abs_i64(position.lots);
  const uint64_t max_qty = instrument_meta->max_qty;

  // Dust closes (size < min_qty) are allowed at market by the venue.
  if (max_qty > 0ULL && size > max_qty) {
    if (!split_oversize) {
      plan.skipped = SkippedPosition{
          .instrument = position.instrument,
          .symbol = instrument_meta->symbol,
          .lots = position.lots,
          .reason = CloseSkipReason::ExceedsMaxQty,
          .detail = "position exceeds max order size; close from ticket or enable split_oversize",
          .position_side = position.position_side,
      };
      return plan;
    }

    uint64_t remaining = size;
    while (remaining > 0ULL) {
      const uint64_t chunk = std::min(remaining, max_qty);
      plan.tickets.push_back(CloseOrderTicket{
          .instrument = position.instrument,
          .side = closing_side,
          .qty = chunk,
          .reduce_only = true,
          .position_side = position.position_side,
      });
      remaining -= chunk;
    }
    return plan;
  }

  plan.tickets.push_back(CloseOrderTicket{
      .instrument = position.instrument,
      .side = closing_side,
      .qty = size,
      .reduce_only = true,
      .position_side = position.position_side,
  });
  return plan;
}

CloseAllPlan plan_close_all(std::span<const PositionView> positions,
                            std::span<const InstrumentDefinition> instruments,
                            std::optional<uint32_t> instrument_filter, bool split_oversize) {
  std::unordered_map<uint32_t, const InstrumentDefinition*> inst_map;
  inst_map.reserve(instruments.size());
  for (const auto& inst : instruments) {
    inst_map.emplace(inst.instrument, &inst);
  }

  CloseAllPlan plan;
  for (const auto& pos : positions) {
    if (instrument_filter.has_value() && pos.instrument != *instrument_filter) {
      continue;
    }
    const auto it = inst_map.find(pos.instrument);
    const InstrumentDefinition* meta = it != inst_map.end() ? it->second : nullptr;
    auto single = plan_close_position(pos, meta, split_oversize);
    if (single.skipped.has_value()) {
      plan.skipped.push_back(std::move(*single.skipped));
    }
    for (auto& ticket : single.tickets) {
      plan.tickets.push_back(std::move(ticket));
    }
  }
  return plan;
}

Result<std::vector<TriggerTicket>> build_tp_sl_tickets(const TpSlRequest& req) {
  if (req.position_lots == 0) {
    return std::unexpected(Error::make(ErrorCode::InvalidArgument, "no position to protect"));
  }
  if (!req.tp_level.has_value() && !req.sl_level.has_value()) {
    return std::unexpected(Error::make(
        ErrorCode::InvalidArgument, "at least one of tp_level or sl_level must be provided"));
  }
  const Uint128 zero = Uint128::from_u64(0ULL);
  if (req.tp_level.has_value() && *req.tp_level == zero) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "tp_level must be greater than zero"));
  }
  if (req.sl_level.has_value() && *req.sl_level == zero) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "sl_level must be greater than zero"));
  }

  const uint64_t abs_lots = abs_i64(req.position_lots);
  const uint64_t qty = req.qty.value_or(abs_lots);
  if (qty == 0ULL || qty > abs_lots) {
    return std::unexpected(Error::make(ErrorCode::InvalidArgument,
                                       "qty must be greater than zero and at most abs(position_lots)"));
  }
  if (req.max_qty.has_value() && *req.max_qty > 0ULL && qty > *req.max_qty) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "qty exceeds instrument max_qty"));
  }

  const bool is_long = req.position_lots > 0;
  if (req.position_side.has_value()) {
    if (*req.position_side == PositionSide::Long && !is_long) {
      return std::unexpected(
          Error::make(ErrorCode::InvalidArgument, "position_side Long requires positive position_lots"));
    }
    if (*req.position_side == PositionSide::Short && is_long) {
      return std::unexpected(
          Error::make(ErrorCode::InvalidArgument, "position_side Short requires negative position_lots"));
    }
  }
  const Side closing_side = is_long ? Side::Sell : Side::Buy;
  const TriggerOp tp_op = is_long ? TriggerOp::AtOrAbove : TriggerOp::AtOrBelow;
  const TriggerOp sl_op = is_long ? TriggerOp::AtOrBelow : TriggerOp::AtOrAbove;

  std::vector<TriggerTicket> tickets;
  tickets.reserve(2U);

  if (req.tp_level.has_value()) {
    tickets.push_back(TriggerTicket{
        .instrument = req.instrument,
        .side = closing_side,
        .qty = qty,
        .source = req.source,
        .op = tp_op,
        .level = *req.tp_level,
        .ord_type = OrdType::Market,
        .price = zero,
        .tif = TimeInForce::None,
        .reduce_only = true,
        .position_side = req.position_side,
    });
  }

  if (req.sl_level.has_value()) {
    tickets.push_back(TriggerTicket{
        .instrument = req.instrument,
        .side = closing_side,
        .qty = qty,
        .source = req.source,
        .op = sl_op,
        .level = *req.sl_level,
        .ord_type = OrdType::Market,
        .price = zero,
        .tif = TimeInForce::None,
        .reduce_only = true,
        .position_side = req.position_side,
    });
  }

  return tickets;
}

// ---------------------------------------------------------------------------
// RestTrading
// ---------------------------------------------------------------------------

RestTrading::RestTrading(RestClient& client, uint64_t initial_cl_ord_id,
                         ReadRetryConfig read_retry) noexcept
    : client_(&client),
      next_cl_ord_id_(initial_cl_ord_id == 0ULL ? 1ULL : initial_cl_ord_id),
      read_retry_(read_retry) {}

void RestTrading::set_read_retry(ReadRetryConfig config) noexcept { read_retry_ = config; }

ReadRetryConfig RestTrading::read_retry() const noexcept { return read_retry_; }

uint64_t RestTrading::next_cl_ord_id() noexcept { return next_cl_ord_id_++; }

uint64_t RestTrading::peek_cl_ord_id() const noexcept { return next_cl_ord_id_; }

Result<ClosePositionResult> RestTrading::close_position(
    uint32_t instrument_id, bool split_oversize, std::optional<PositionSide> position_side) {
  PositionsQuery query;
  query.instrument = instrument_id;
  auto pos_ans = retry_read_call(read_retry_, [&]() { return client_->positions(query); });
  if (!pos_ans) {
    return std::unexpected(pos_ans.error());
  }
  auto inst_ans = retry_read_call(read_retry_, [&]() { return client_->instruments(); });
  if (!inst_ans) {
    return std::unexpected(inst_ans.error());
  }

  std::vector<const PositionView*> matches;
  for (const auto& pos : pos_ans->positions) {
    if (pos.instrument != instrument_id) {
      continue;
    }
    if (position_side.has_value() && pos.position_side != position_side) {
      continue;
    }
    matches.push_back(&pos);
  }
  if (matches.size() > 1U) {
    return std::unexpected(Error::make(
        ErrorCode::InvalidArgument,
        "multiple hedged legs open for instrument; specify position_side"));
  }

  PositionView target_pos;
  if (matches.size() == 1U) {
    target_pos = *matches[0];
  } else {
    target_pos.position_id = position_id_for(instrument_id, position_side);
    target_pos.instrument = instrument_id;
    target_pos.lots = 0;
    target_pos.position_side = position_side;
  }

  const InstrumentDefinition* meta = nullptr;
  for (const auto& inst : inst_ans->instruments) {
    if (inst.instrument == instrument_id) {
      meta = &inst;
      break;
    }
  }

  return close_position(target_pos, meta, split_oversize);
}

Result<ClosePositionResult> RestTrading::close_position(
    const PositionView& position, const InstrumentDefinition* instrument_meta,
    bool split_oversize) {
  auto plan = plan_close_position(position, instrument_meta, split_oversize);
  ClosePositionResult res;
  res.skipped = std::move(plan.skipped);

  for (const auto& ticket : plan.tickets) {
    const uint64_t cl_id = next_cl_ord_id();
    NewOrderBody body;
    body.cl_ord_id = cl_id;
    body.instrument = ticket.instrument;
    body.side = ticket.side;
    body.qty = ticket.qty;
    body.ord_type = OrdType::Market;
    // REST market orders MUST omit price and tif per OpenAPI.
    body.price = std::nullopt;
    body.tif = std::nullopt;
    body.reduce_only = ticket.reduce_only;
    body.position_side = ticket.position_side;

    auto ans = client_->place_order(body);
    if (!ans) {
      res.failures.push_back(OrderFailure{
          .cl_ord_id = cl_id,
          .instrument = ticket.instrument,
          .side = ticket.side,
          .qty = ticket.qty,
          .reason = ans.error().message,
          .position_side = ticket.position_side,
      });
      continue;
    }
    if (is_rest_rejected(ans->outcome)) {
      res.failures.push_back(OrderFailure{
          .cl_ord_id = cl_id,
          .instrument = ticket.instrument,
          .side = ticket.side,
          .qty = ticket.qty,
          .reason = format_rest_rejection(*ans),
          .position_side = ticket.position_side,
      });
      continue;
    }
    res.sent.push_back(SentOrder{
        .cl_ord_id = cl_id,
        .order_id = ans->order_id,
        .instrument = ticket.instrument,
        .side = ticket.side,
        .qty = ticket.qty,
        .status = ans->status.value_or(ans->outcome),
        .position_side = ticket.position_side,
    });
  }

  return res;
}

Result<CloseAllResult> RestTrading::close_all_positions(std::optional<uint32_t> instrument_filter,
                                                        bool split_oversize) {
  PositionsQuery query;
  query.instrument = instrument_filter;
  auto pos_ans = retry_read_call(read_retry_, [&]() { return client_->positions(query); });
  if (!pos_ans) {
    return std::unexpected(pos_ans.error());
  }
  auto inst_ans = retry_read_call(read_retry_, [&]() { return client_->instruments(); });
  if (!inst_ans) {
    return std::unexpected(inst_ans.error());
  }

  auto plan = plan_close_all(pos_ans->positions, inst_ans->instruments, instrument_filter,
                             split_oversize);
  CloseAllResult res;
  res.skipped = std::move(plan.skipped);

  for (const auto& ticket : plan.tickets) {
    const uint64_t cl_id = next_cl_ord_id();
    NewOrderBody body;
    body.cl_ord_id = cl_id;
    body.instrument = ticket.instrument;
    body.side = ticket.side;
    body.qty = ticket.qty;
    body.ord_type = OrdType::Market;
    // REST market orders MUST omit price and tif per OpenAPI.
    body.price = std::nullopt;
    body.tif = std::nullopt;
    body.reduce_only = ticket.reduce_only;
    body.position_side = ticket.position_side;

    auto ans = client_->place_order(body);
    if (!ans) {
      res.failures.push_back(OrderFailure{
          .cl_ord_id = cl_id,
          .instrument = ticket.instrument,
          .side = ticket.side,
          .qty = ticket.qty,
          .reason = ans.error().message,
          .position_side = ticket.position_side,
      });
      continue;
    }
    if (is_rest_rejected(ans->outcome)) {
      res.failures.push_back(OrderFailure{
          .cl_ord_id = cl_id,
          .instrument = ticket.instrument,
          .side = ticket.side,
          .qty = ticket.qty,
          .reason = format_rest_rejection(*ans),
          .position_side = ticket.position_side,
      });
      continue;
    }
    res.sent.push_back(SentOrder{
        .cl_ord_id = cl_id,
        .order_id = ans->order_id,
        .instrument = ticket.instrument,
        .side = ticket.side,
        .qty = ticket.qty,
        .status = ans->status.value_or(ans->outcome),
        .position_side = ticket.position_side,
    });
  }

  return res;
}

Result<CancelAllResult> RestTrading::cancel_all_orders(std::optional<uint32_t> instrument_filter,
                                                       bool triggers) {
  auto orders_ans = retry_read_call(read_retry_, [&]() { return client_->orders(); });
  if (!orders_ans) {
    return std::unexpected(orders_ans.error());
  }
  auto sess_ans = retry_read_call(read_retry_, [&]() { return client_->session(); });
  if (!sess_ans) {
    return std::unexpected(sess_ans.error());
  }

  const std::optional<uint32_t> own_session = sess_ans->session;
  std::vector<OpenOrder> own_orders;
  std::vector<OpenOrder> other_orders;

  for (const auto& ord : orders_ans->orders) {
    if (instrument_filter.has_value() && ord.instrument != *instrument_filter) {
      continue;
    }
    if (own_session.has_value() && ord.session == *own_session) {
      own_orders.push_back(ord);
    } else {
      other_orders.push_back(ord);
    }
  }

  CancelAllResult res;
  res.own_session_orders = static_cast<uint32_t>(own_orders.size());

  if (!own_orders.empty() || (triggers && own_session.has_value())) {
    const std::optional<bool> triggers_opt =
        triggers ? std::optional<bool>(true) : std::nullopt;
    auto mc = client_->mass_cancel_orders(instrument_filter, std::nullopt, triggers_opt);
    if (!mc) {
      res.failures.push_back(CancelFailure{.order_id = 0ULL, .reason = mc.error().message});
    } else if (is_rest_rejected(mc->outcome)) {
      res.failures.push_back(
          CancelFailure{.order_id = 0ULL, .reason = format_mass_cancel_rejection(*mc)});
    } else {
      res.mass_cancelled_count = mc->orders.value_or(0U);
    }
  }

  for (const auto& ord : other_orders) {
    auto cancel_ans = client_->cancel_order_by_id(ord.order_id);
    if (!cancel_ans) {
      res.failures.push_back(
          CancelFailure{.order_id = ord.order_id, .reason = cancel_ans.error().message});
      continue;
    }
    if (is_rest_rejected(cancel_ans->outcome)) {
      res.failures.push_back(
          CancelFailure{.order_id = ord.order_id, .reason = format_rest_rejection(*cancel_ans)});
      continue;
    }
    res.individual_cancelled.push_back(ord.order_id);
  }

  return res;
}

TpSlResult RestTrading::place_trigger_group(std::span<const TriggerTicket> tickets) {
  TpSlResult res;
  if (tickets.empty()) {
    return res;
  }

  if (tickets.size() == 1U) {
    const uint64_t cl1 = next_cl_ord_id();
    const auto& t = tickets[0];
    auto ans = client_->place_trigger(to_rest_trigger_body(t, cl1, 0ULL));
    if (!ans) {
      res.rejected_leg =
          RejectedTrigger{.cl_ord_id = cl1, .leg_index = 0U, .reason = ans.error().message};
      return res;
    }
    if (is_rest_rejected(ans->outcome)) {
      res.rejected_leg = RejectedTrigger{
          .cl_ord_id = cl1, .leg_index = 0U, .reason = format_rest_rejection(*ans)};
      return res;
    }
    res.placed.push_back(PlacedTrigger{
        .cl_ord_id = cl1,
        .trigger_id = ans->trigger_id,
        .instrument = t.instrument,
        .side = t.side,
        .qty = t.qty,
        .source = t.source,
        .op = t.op,
        .level = t.level,
        .oco = 0ULL,
        .position_side = t.position_side,
    });
    return res;
  }

  // Two-leg OCO pair: shared oco = cl1 on both legs.
  const uint64_t cl1 = next_cl_ord_id();
  const uint64_t cl2 = next_cl_ord_id();
  const uint64_t oco_group = cl1;
  res.oco_group = oco_group;

  const auto& t1 = tickets[0];
  auto ans1 = client_->place_trigger(to_rest_trigger_body(t1, cl1, oco_group));
  if (!ans1) {
    res.rejected_leg =
        RejectedTrigger{.cl_ord_id = cl1, .leg_index = 0U, .reason = ans1.error().message};
    return res;
  }
  if (is_rest_rejected(ans1->outcome)) {
    res.rejected_leg = RejectedTrigger{
        .cl_ord_id = cl1, .leg_index = 0U, .reason = format_rest_rejection(*ans1)};
    return res;
  }

  PlacedTrigger placed1{
      .cl_ord_id = cl1,
      .trigger_id = ans1->trigger_id,
      .instrument = t1.instrument,
      .side = t1.side,
      .qty = t1.qty,
      .source = t1.source,
      .op = t1.op,
      .level = t1.level,
      .oco = oco_group,
      .position_side = t1.position_side,
  };

  const auto& t2 = tickets[1];
  auto ans2 = client_->place_trigger(to_rest_trigger_body(t2, cl2, oco_group));
  std::optional<std::string> leg2_failure;
  if (!ans2) {
    leg2_failure = ans2.error().message;
  } else if (is_rest_rejected(ans2->outcome)) {
    leg2_failure = format_rest_rejection(*ans2);
  }

  if (leg2_failure.has_value()) {
    res.rejected_leg =
        RejectedTrigger{.cl_ord_id = cl2, .leg_index = 1U, .reason = *leg2_failure};
    // Roll back accepted leg 1.
    auto rb = client_->cancel_trigger(cl1);
    if (!rb) {
      res.rollback_errors.push_back(
          TriggerCancelFailure{.cl_ord_id = cl1, .reason = rb.error().message});
      res.placed.push_back(std::move(placed1));
    } else if (is_rest_rejected(rb->outcome)) {
      res.rollback_errors.push_back(
          TriggerCancelFailure{.cl_ord_id = cl1, .reason = format_rest_rejection(*rb)});
      res.placed.push_back(std::move(placed1));
    } else {
      res.rolled_back.push_back(cl1);
    }
    return res;
  }

  res.placed.push_back(std::move(placed1));
  res.placed.push_back(PlacedTrigger{
      .cl_ord_id = cl2,
      .trigger_id = ans2->trigger_id,
      .instrument = t2.instrument,
      .side = t2.side,
      .qty = t2.qty,
      .source = t2.source,
      .op = t2.op,
      .level = t2.level,
      .oco = oco_group,
      .position_side = t2.position_side,
  });
  return res;
}

Result<TpSlResult> RestTrading::place_tp_sl(const TpSlRequest& req) {
  auto tickets = build_tp_sl_tickets(req);
  if (!tickets) {
    return std::unexpected(tickets.error());
  }
  return place_trigger_group(*tickets);
}

Result<ReplaceTriggersResult> RestTrading::replace_triggers(
    std::span<const uint64_t> old_cl_ord_ids, std::span<const TriggerTicket> new_tickets) {
  if (new_tickets.empty() || new_tickets.size() > 2U) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "new_tickets must contain 1 or 2 triggers"));
  }
  for (const auto& t : new_tickets) {
    if (!t.reduce_only) {
      return std::unexpected(Error::make(
          ErrorCode::InvalidArgument, "all replacement triggers must have reduce_only = true"));
    }
  }

  auto placed_res = place_trigger_group(new_tickets);

  ReplaceTriggersResult res;
  res.oco_group = placed_res.oco_group;
  res.placed_new = std::move(placed_res.placed);
  res.rolled_back_new = std::move(placed_res.rolled_back);
  res.rollback_errors = std::move(placed_res.rollback_errors);

  if (placed_res.rejected_leg.has_value()) {
    res.old_kept = true;
    res.rejected_reason = placed_res.rejected_leg->reason;
    return res;
  }

  res.old_kept = false;
  for (const uint64_t old_id : old_cl_ord_ids) {
    auto cancel_ans = client_->cancel_trigger(old_id);
    if (!cancel_ans) {
      res.cancel_old_errors.push_back(
          TriggerCancelFailure{.cl_ord_id = old_id, .reason = cancel_ans.error().message});
      continue;
    }
    if (is_rest_rejected(cancel_ans->outcome)) {
      res.cancel_old_errors.push_back(TriggerCancelFailure{
          .cl_ord_id = old_id, .reason = format_rest_rejection(*cancel_ans)});
      continue;
    }
    res.cancelled_old.push_back(old_id);
  }

  return res;
}

Result<std::vector<PlaceAgainGroupResult>> RestTrading::place_triggers_again(
    std::span<const std::vector<TriggerTicket>> groups) {
  std::vector<PlaceAgainGroupResult> results;
  results.reserve(groups.size());

  for (size_t i = 0U; i < groups.size(); ++i) {
    PlaceAgainGroupResult g;
    g.group_index = i;
    const auto& group = groups[i];
    if (group.empty() || group.size() > 2U) {
      g.error = "not a single trigger or a pair";
      results.push_back(std::move(g));
      continue;
    }

    auto placed = place_trigger_group(group);
    g.oco_group = placed.oco_group;
    for (const auto& p : placed.placed) {
      g.placed_cl_ord_ids.push_back(p.cl_ord_id);
    }
    g.rolled_back = std::move(placed.rolled_back);
    g.rollback_errors = std::move(placed.rollback_errors);
    if (placed.rejected_leg.has_value()) {
      g.error = placed.rejected_leg->reason;
    }
    results.push_back(std::move(g));
  }

  return results;
}

// ---------------------------------------------------------------------------
// WsTrading
// ---------------------------------------------------------------------------

WsTrading::WsTrading(WsClient& client, uint64_t initial_req_id, uint64_t initial_cl_ord_id,
                     FrameCallback on_unmatched_frame) noexcept
    : client_(&client),
      next_req_id_(initial_req_id == 0ULL ? 1ULL : initial_req_id),
      next_cl_ord_id_(initial_cl_ord_id == 0ULL ? 1ULL : initial_cl_ord_id),
      on_unmatched_frame_(std::move(on_unmatched_frame)) {}

uint64_t WsTrading::next_req_id() noexcept { return next_req_id_++; }

uint64_t WsTrading::next_cl_ord_id() noexcept { return next_cl_ord_id_++; }

uint64_t WsTrading::peek_req_id() const noexcept { return next_req_id_; }

uint64_t WsTrading::peek_cl_ord_id() const noexcept { return next_cl_ord_id_; }

Result<ClosePositionResult> WsTrading::close_position(
    const PositionView& position, const InstrumentDefinition* instrument_meta,
    bool split_oversize) {
  auto plan = plan_close_position(position, instrument_meta, split_oversize);
  ClosePositionResult res;
  res.skipped = std::move(plan.skipped);

  for (const auto& ticket : plan.tickets) {
    const uint64_t req_id = next_req_id();
    const uint64_t cl_id = next_cl_ord_id();
    // WS market orders MUST send price="0" and tif="ioc".
    WsNewOrder req;
    req.req_id = req_id;
    req.cl_ord_id = cl_id;
    req.instrument = ticket.instrument;
    req.side = ticket.side;
    req.qty = ticket.qty;
    req.ord_type = OrdType::Market;
    req.price = Uint128::from_u64(0ULL);
    req.tif = TimeInForce::Ioc;
    req.post_only = false;
    req.reduce_only = ticket.reduce_only;
    req.position_side = ticket.position_side;

    auto send_res = client_->new_order(req);
    if (!send_res) {
      return std::unexpected(send_res.error());
    }

    bool matched = false;
    for (size_t i = 0U; i < kMaxUnmatchedWsFrames; ++i) {
      auto frame = client_->read_server_frame();
      if (!frame) {
        return std::unexpected(frame.error());
      }
      const auto& p = frame->payload;
      if (frame->kind == WsServerFrameKind::OrderAccepted &&
          (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "clOrdId", cl_id))) {
        res.sent.push_back(SentOrder{
            .cl_ord_id = cl_id,
            .order_id = json_extract_u64(p, "orderId"),
            .instrument = ticket.instrument,
            .side = ticket.side,
            .qty = ticket.qty,
            .status = "accepted",
            .position_side = ticket.position_side,
        });
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::OrderRejected &&
          (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "clOrdId", cl_id))) {
        res.failures.push_back(OrderFailure{
            .cl_ord_id = cl_id,
            .instrument = ticket.instrument,
            .side = ticket.side,
            .qty = ticket.qty,
            .reason = format_ws_rejection(p, "orderRejected"),
            .position_side = ticket.position_side,
        });
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::EdgeReject &&
          (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "reqId", req_id))) {
        res.failures.push_back(OrderFailure{
            .cl_ord_id = cl_id,
            .instrument = ticket.instrument,
            .side = ticket.side,
            .qty = ticket.qty,
            .reason = format_ws_rejection(p, "edgeReject"),
            .position_side = ticket.position_side,
        });
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::Error) {
        res.failures.push_back(OrderFailure{
            .cl_ord_id = cl_id,
            .instrument = ticket.instrument,
            .side = ticket.side,
            .qty = ticket.qty,
            .reason = format_ws_rejection(p, "error"),
            .position_side = ticket.position_side,
        });
        matched = true;
        break;
      }
      if (on_unmatched_frame_) {
        on_unmatched_frame_(*frame);
      }
    }
    if (!matched) {
      return std::unexpected(
          Error::make(ErrorCode::ProtocolError, "exceeded unmatched ws frame limit waiting for order report"));
    }
  }

  return res;
}

Result<CloseAllResult> WsTrading::close_all_positions(
    std::span<const PositionView> positions, std::span<const InstrumentDefinition> instruments,
    std::optional<uint32_t> instrument_filter, bool split_oversize) {
  auto plan = plan_close_all(positions, instruments, instrument_filter, split_oversize);
  CloseAllResult res;
  res.skipped = std::move(plan.skipped);

  for (const auto& ticket : plan.tickets) {
    const uint64_t req_id = next_req_id();
    const uint64_t cl_id = next_cl_ord_id();
    WsNewOrder req;
    req.req_id = req_id;
    req.cl_ord_id = cl_id;
    req.instrument = ticket.instrument;
    req.side = ticket.side;
    req.qty = ticket.qty;
    req.ord_type = OrdType::Market;
    req.price = Uint128::from_u64(0ULL);
    req.tif = TimeInForce::Ioc;
    req.post_only = false;
    req.reduce_only = ticket.reduce_only;
    req.position_side = ticket.position_side;

    auto send_res = client_->new_order(req);
    if (!send_res) {
      return std::unexpected(send_res.error());
    }

    bool matched = false;
    for (size_t i = 0U; i < kMaxUnmatchedWsFrames; ++i) {
      auto frame = client_->read_server_frame();
      if (!frame) {
        return std::unexpected(frame.error());
      }
      const auto& p = frame->payload;
      if (frame->kind == WsServerFrameKind::OrderAccepted &&
          (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "clOrdId", cl_id))) {
        res.sent.push_back(SentOrder{
            .cl_ord_id = cl_id,
            .order_id = json_extract_u64(p, "orderId"),
            .instrument = ticket.instrument,
            .side = ticket.side,
            .qty = ticket.qty,
            .status = "accepted",
            .position_side = ticket.position_side,
        });
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::OrderRejected &&
          (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "clOrdId", cl_id))) {
        res.failures.push_back(OrderFailure{
            .cl_ord_id = cl_id,
            .instrument = ticket.instrument,
            .side = ticket.side,
            .qty = ticket.qty,
            .reason = format_ws_rejection(p, "orderRejected"),
            .position_side = ticket.position_side,
        });
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::EdgeReject &&
          (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "reqId", req_id))) {
        res.failures.push_back(OrderFailure{
            .cl_ord_id = cl_id,
            .instrument = ticket.instrument,
            .side = ticket.side,
            .qty = ticket.qty,
            .reason = format_ws_rejection(p, "edgeReject"),
            .position_side = ticket.position_side,
        });
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::Error) {
        res.failures.push_back(OrderFailure{
            .cl_ord_id = cl_id,
            .instrument = ticket.instrument,
            .side = ticket.side,
            .qty = ticket.qty,
            .reason = format_ws_rejection(p, "error"),
            .position_side = ticket.position_side,
        });
        matched = true;
        break;
      }
      if (on_unmatched_frame_) {
        on_unmatched_frame_(*frame);
      }
    }
    if (!matched) {
      return std::unexpected(
          Error::make(ErrorCode::ProtocolError, "exceeded unmatched ws frame limit waiting for order report"));
    }
  }

  return res;
}

Result<CancelAllResult> WsTrading::cancel_all_orders(std::span<const OpenOrder> open_orders,
                                                     uint32_t own_session_id,
                                                     std::optional<uint32_t> instrument_filter,
                                                     bool triggers) {
  std::vector<OpenOrder> own_orders;
  std::vector<OpenOrder> other_orders;
  for (const auto& ord : open_orders) {
    if (instrument_filter.has_value() && ord.instrument != *instrument_filter) {
      continue;
    }
    if (ord.session == own_session_id) {
      own_orders.push_back(ord);
    } else {
      other_orders.push_back(ord);
    }
  }

  CancelAllResult res;
  res.own_session_orders = static_cast<uint32_t>(own_orders.size());

  if (!own_orders.empty() || triggers) {
    const uint64_t req_id = next_req_id();
    auto send_res = client_->mass_cancel(req_id, instrument_filter, std::nullopt, triggers);
    if (!send_res) {
      return std::unexpected(send_res.error());
    }

    bool matched = false;
    for (size_t i = 0U; i < kMaxUnmatchedWsFrames; ++i) {
      auto frame = client_->read_server_frame();
      if (!frame) {
        return std::unexpected(frame.error());
      }
      const auto& p = frame->payload;
      if (frame->kind == WsServerFrameKind::MassCancelReport &&
          (json_matches_u64(p, "reqRef", req_id) || !json_extract_u64(p, "reqRef").has_value())) {
        const std::string outcome = json_extract_string(p, "outcome");
        if (is_rest_rejected(outcome)) {
          res.failures.push_back(CancelFailure{
              .order_id = 0ULL, .reason = format_ws_rejection(p, "massCancelRejected")});
        } else {
          auto count = json_extract_u64(p, "orders");
          if (!count.has_value()) {
            count = json_extract_u64(p, "cancelled");
          }
          res.mass_cancelled_count = static_cast<uint32_t>(count.value_or(0ULL));
        }
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::MassCancelRejected &&
          (json_matches_u64(p, "reqRef", req_id) || !json_extract_u64(p, "reqRef").has_value())) {
        res.failures.push_back(CancelFailure{
            .order_id = 0ULL, .reason = format_ws_rejection(p, "massCancelRejected")});
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::EdgeReject &&
          (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "reqId", req_id))) {
        res.failures.push_back(
            CancelFailure{.order_id = 0ULL, .reason = format_ws_rejection(p, "edgeReject")});
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::Error) {
        res.failures.push_back(
            CancelFailure{.order_id = 0ULL, .reason = format_ws_rejection(p, "error")});
        matched = true;
        break;
      }
      if (on_unmatched_frame_) {
        on_unmatched_frame_(*frame);
      }
    }
    if (!matched) {
      return std::unexpected(Error::make(
          ErrorCode::ProtocolError, "exceeded unmatched ws frame limit waiting for massCancelReport"));
    }
  }

  for (const auto& ord : other_orders) {
    const uint64_t req_id = next_req_id();
    auto send_res = client_->cancel_order(WsCancelOrder{
        .req_id = req_id,
        .by = CancelBy::OrderId,
        .order_id = ord.order_id,
        .cl_ord_id = 0ULL,
    });
    if (!send_res) {
      return std::unexpected(send_res.error());
    }

    bool matched = false;
    for (size_t i = 0U; i < kMaxUnmatchedWsFrames; ++i) {
      auto frame = client_->read_server_frame();
      if (!frame) {
        return std::unexpected(frame.error());
      }
      const auto& p = frame->payload;
      if (frame->kind == WsServerFrameKind::OrderDone &&
          (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "orderId", ord.order_id))) {
        res.individual_cancelled.push_back(ord.order_id);
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::CancelRejected &&
          (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "orderId", ord.order_id))) {
        res.failures.push_back(CancelFailure{
            .order_id = ord.order_id, .reason = format_ws_rejection(p, "cancelRejected")});
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::EdgeReject &&
          (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "reqId", req_id))) {
        res.failures.push_back(
            CancelFailure{.order_id = ord.order_id, .reason = format_ws_rejection(p, "edgeReject")});
        matched = true;
        break;
      }
      if (frame->kind == WsServerFrameKind::Error) {
        res.failures.push_back(
            CancelFailure{.order_id = ord.order_id, .reason = format_ws_rejection(p, "error")});
        matched = true;
        break;
      }
      if (on_unmatched_frame_) {
        on_unmatched_frame_(*frame);
      }
    }
    if (!matched) {
      return std::unexpected(Error::make(
          ErrorCode::ProtocolError, "exceeded unmatched ws frame limit waiting for cancel report"));
    }
  }

  return res;
}

WsTrading::WsTriggerLegOutcome WsTrading::submit_ws_trigger(const TriggerTicket& ticket,
                                                            uint64_t cl_ord_id, uint64_t oco) {
  const uint64_t req_id = next_req_id();
  auto send_res = client_->place_trigger(to_ws_trigger_req(ticket, req_id, cl_ord_id, oco));
  if (!send_res) {
    return WsTriggerLegOutcome{.accepted = false, .trigger_id = std::nullopt, .reason = send_res.error().message};
  }

  for (size_t i = 0U; i < kMaxUnmatchedWsFrames; ++i) {
    auto frame = client_->read_server_frame();
    if (!frame) {
      return WsTriggerLegOutcome{.accepted = false, .trigger_id = std::nullopt, .reason = frame.error().message};
    }
    const auto& p = frame->payload;
    if (frame->kind == WsServerFrameKind::TriggerAccepted &&
        (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "clOrdId", cl_ord_id))) {
      return WsTriggerLegOutcome{
          .accepted = true,
          .trigger_id = json_extract_u64(p, "triggerId"),
          .reason = {},
      };
    }
    if (frame->kind == WsServerFrameKind::TriggerRejected &&
        (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "clOrdId", cl_ord_id))) {
      return WsTriggerLegOutcome{
          .accepted = false,
          .trigger_id = std::nullopt,
          .reason = format_ws_rejection(p, "triggerRejected"),
      };
    }
    if (frame->kind == WsServerFrameKind::EdgeReject &&
        (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "reqId", req_id))) {
      return WsTriggerLegOutcome{
          .accepted = false,
          .trigger_id = std::nullopt,
          .reason = format_ws_rejection(p, "edgeReject"),
      };
    }
    if (frame->kind == WsServerFrameKind::Error) {
      return WsTriggerLegOutcome{
          .accepted = false,
          .trigger_id = std::nullopt,
          .reason = format_ws_rejection(p, "error"),
      };
    }
    if (on_unmatched_frame_) {
      on_unmatched_frame_(*frame);
    }
  }
  return WsTriggerLegOutcome{
      .accepted = false,
      .trigger_id = std::nullopt,
      .reason = "exceeded unmatched ws frame limit waiting for trigger report",
  };
}

WsTrading::WsCancelOutcome WsTrading::cancel_ws_trigger(uint64_t cl_ord_id) {
  const uint64_t req_id = next_req_id();
  auto send_res = client_->cancel_trigger(req_id, cl_ord_id);
  if (!send_res) {
    return WsCancelOutcome{.cancelled = false, .reason = send_res.error().message};
  }

  for (size_t i = 0U; i < kMaxUnmatchedWsFrames; ++i) {
    auto frame = client_->read_server_frame();
    if (!frame) {
      return WsCancelOutcome{.cancelled = false, .reason = frame.error().message};
    }
    const auto& p = frame->payload;
    if (frame->kind == WsServerFrameKind::TriggerCancelled &&
        (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "clOrdId", cl_ord_id))) {
      return WsCancelOutcome{.cancelled = true, .reason = {}};
    }
    if ((frame->kind == WsServerFrameKind::CancelRejected ||
         frame->kind == WsServerFrameKind::TriggerRejected) &&
        (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "clOrdId", cl_ord_id))) {
      return WsCancelOutcome{
          .cancelled = false,
          .reason = format_ws_rejection(p, frame->type),
      };
    }
    if (frame->kind == WsServerFrameKind::EdgeReject &&
        (json_matches_u64(p, "reqRef", req_id) || json_matches_u64(p, "reqId", req_id))) {
      return WsCancelOutcome{
          .cancelled = false,
          .reason = format_ws_rejection(p, "edgeReject"),
      };
    }
    if (frame->kind == WsServerFrameKind::Error) {
      return WsCancelOutcome{
          .cancelled = false,
          .reason = format_ws_rejection(p, "error"),
      };
    }
    if (on_unmatched_frame_) {
      on_unmatched_frame_(*frame);
    }
  }
  return WsCancelOutcome{
      .cancelled = false,
      .reason = "exceeded unmatched ws frame limit waiting for trigger cancel report",
  };
}

TpSlResult WsTrading::place_trigger_group(std::span<const TriggerTicket> tickets) {
  TpSlResult res;
  if (tickets.empty()) {
    return res;
  }

  if (tickets.size() == 1U) {
    const uint64_t cl1 = next_cl_ord_id();
    const auto& t = tickets[0];
    auto out = submit_ws_trigger(t, cl1, 0ULL);
    if (!out.accepted) {
      res.rejected_leg = RejectedTrigger{.cl_ord_id = cl1, .leg_index = 0U, .reason = out.reason};
      return res;
    }
    res.placed.push_back(PlacedTrigger{
        .cl_ord_id = cl1,
        .trigger_id = out.trigger_id,
        .instrument = t.instrument,
        .side = t.side,
        .qty = t.qty,
        .source = t.source,
        .op = t.op,
        .level = t.level,
        .oco = 0ULL,
        .position_side = t.position_side,
    });
    return res;
  }

  // Two-leg OCO pair: shared oco = cl1 on both legs.
  const uint64_t cl1 = next_cl_ord_id();
  const uint64_t cl2 = next_cl_ord_id();
  const uint64_t oco_group = cl1;
  res.oco_group = oco_group;

  const auto& t1 = tickets[0];
  auto out1 = submit_ws_trigger(t1, cl1, oco_group);
  if (!out1.accepted) {
    res.rejected_leg = RejectedTrigger{.cl_ord_id = cl1, .leg_index = 0U, .reason = out1.reason};
    return res;
  }

  PlacedTrigger placed1{
      .cl_ord_id = cl1,
      .trigger_id = out1.trigger_id,
      .instrument = t1.instrument,
      .side = t1.side,
      .qty = t1.qty,
      .source = t1.source,
      .op = t1.op,
      .level = t1.level,
      .oco = oco_group,
      .position_side = t1.position_side,
  };

  const auto& t2 = tickets[1];
  auto out2 = submit_ws_trigger(t2, cl2, oco_group);
  if (!out2.accepted) {
    res.rejected_leg = RejectedTrigger{.cl_ord_id = cl2, .leg_index = 1U, .reason = out2.reason};
    auto rb = cancel_ws_trigger(cl1);
    if (rb.cancelled) {
      res.rolled_back.push_back(cl1);
    } else {
      res.rollback_errors.push_back(TriggerCancelFailure{.cl_ord_id = cl1, .reason = rb.reason});
      res.placed.push_back(std::move(placed1));
    }
    return res;
  }

  res.placed.push_back(std::move(placed1));
  res.placed.push_back(PlacedTrigger{
      .cl_ord_id = cl2,
      .trigger_id = out2.trigger_id,
      .instrument = t2.instrument,
      .side = t2.side,
      .qty = t2.qty,
      .source = t2.source,
      .op = t2.op,
      .level = t2.level,
      .oco = oco_group,
      .position_side = t2.position_side,
  });
  return res;
}

Result<TpSlResult> WsTrading::place_tp_sl(const TpSlRequest& req) {
  auto tickets = build_tp_sl_tickets(req);
  if (!tickets) {
    return std::unexpected(tickets.error());
  }
  return place_trigger_group(*tickets);
}

Result<ReplaceTriggersResult> WsTrading::replace_triggers(
    std::span<const uint64_t> old_cl_ord_ids, std::span<const TriggerTicket> new_tickets) {
  if (new_tickets.empty() || new_tickets.size() > 2U) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "new_tickets must contain 1 or 2 triggers"));
  }
  for (const auto& t : new_tickets) {
    if (!t.reduce_only) {
      return std::unexpected(Error::make(
          ErrorCode::InvalidArgument, "all replacement triggers must have reduce_only = true"));
    }
  }

  auto placed_res = place_trigger_group(new_tickets);

  ReplaceTriggersResult res;
  res.oco_group = placed_res.oco_group;
  res.placed_new = std::move(placed_res.placed);
  res.rolled_back_new = std::move(placed_res.rolled_back);
  res.rollback_errors = std::move(placed_res.rollback_errors);

  if (placed_res.rejected_leg.has_value()) {
    res.old_kept = true;
    res.rejected_reason = placed_res.rejected_leg->reason;
    return res;
  }

  res.old_kept = false;
  for (const uint64_t old_id : old_cl_ord_ids) {
    auto cancel_out = cancel_ws_trigger(old_id);
    if (cancel_out.cancelled) {
      res.cancelled_old.push_back(old_id);
    } else {
      res.cancel_old_errors.push_back(
          TriggerCancelFailure{.cl_ord_id = old_id, .reason = cancel_out.reason});
    }
  }

  return res;
}

Result<std::vector<PlaceAgainGroupResult>> WsTrading::place_triggers_again(
    std::span<const std::vector<TriggerTicket>> groups) {
  std::vector<PlaceAgainGroupResult> results;
  results.reserve(groups.size());

  for (size_t i = 0U; i < groups.size(); ++i) {
    PlaceAgainGroupResult g;
    g.group_index = i;
    const auto& group = groups[i];
    if (group.empty() || group.size() > 2U) {
      g.error = "not a single trigger or a pair";
      results.push_back(std::move(g));
      continue;
    }

    auto placed = place_trigger_group(group);
    g.oco_group = placed.oco_group;
    for (const auto& p : placed.placed) {
      g.placed_cl_ord_ids.push_back(p.cl_ord_id);
    }
    g.rolled_back = std::move(placed.rolled_back);
    g.rollback_errors = std::move(placed.rollback_errors);
    if (placed.rejected_leg.has_value()) {
      g.error = placed.rejected_leg->reason;
    }
    results.push_back(std::move(g));
  }

  return results;
}

}  // namespace xynthex

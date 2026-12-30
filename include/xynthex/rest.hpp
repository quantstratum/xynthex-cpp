// SPDX-License-Identifier: MIT

#pragma once

#include "xynthex/tls.hpp"
#include "xynthex/types.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xynthex {

/// Raw HTTP/1.1 response returned by the transport layer.
struct HttpResponse {
  uint16_t status_code{0};
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
};

/// Optional query parameters for `/api/v1/candles/{key}` and `/api/v1/index`.
struct CandleQuery {
  std::optional<std::string> tf;
  std::optional<uint64_t> from;
  std::optional<uint64_t> to;
  std::optional<uint32_t> limit;
  std::optional<std::string> segment;
};

/// Response from `GET /auth/config`.
struct AuthConfig {
  std::string api_origin;
  std::string fix_endpoint;
  bool google_enabled{false};
  bool guest_enabled{false};
  std::string sbe_md_endpoint;
  std::string sbe_oe_endpoint;
  nlohmann::json raw;
};

/// Arbitrage package counts reported by `GET /api/v1/status` (v1.2.80).
struct ArbitragePackages {
  std::string started{};
  std::string executed{};
};

/// Response from `GET /api/v1/status`.
struct StatusAnswer {
  std::string run_id{};
  std::string phase{};
  bool sealed{false};
  std::optional<ArbitragePackages> arbitrage{};
  nlohmann::json raw{};
};

/// Response from `GET /api/v1/run`.
struct RunAnswer {
  std::string run_id;
  std::string phase;
  bool sealed{false};
  uint32_t cash_decimals{0};
  std::string xyz_quantum;
  uint64_t lag_ns{0};
  uint64_t late_count{0};
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  nlohmann::json raw;
};

/// Run history entry returned by `GET /api/v1/runs` (v1.2.12).
struct RunRow {
  std::string run_id;
  std::string status;
  uint64_t start_wall{0};
  std::optional<uint64_t> end_wall;
  uint64_t start_t{0};
  std::optional<uint64_t> end_t;
  nlohmann::json raw;
};

/// Response from `GET /api/v1/runs` (v1.2.12).
struct RunsAnswer {
  std::vector<RunRow> runs;
  std::optional<uint64_t> next;
  nlohmann::json raw;
};

/// Instrument definition returned by `/api/v1/instruments` and `/api/v1/instruments/{id}`.
struct InstrumentDefinition {
  uint32_t instrument{0};
  std::string symbol;
  std::string kind;
  std::string underlying;
  std::string quote;
  std::string settlement;
  std::string contract_size;
  std::string tick;
  std::string lot;
  uint64_t min_qty{0};
  uint64_t max_qty{0};
  uint32_t fee_schedule{0};
  uint64_t expiry{0};
  uint64_t listing_time{0};
  std::string strike;
  std::string put_call;
  std::string status{};
  nlohmann::json raw{};
};

struct InstrumentsAnswer {
  std::optional<std::string> run_id;
  uint64_t def_seq{0};
  std::vector<InstrumentDefinition> instruments;
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  nlohmann::json raw;
};

struct InstrumentAnswer {
  InstrumentDefinition instrument;
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  nlohmann::json raw;
};

/// One resting order in a book level's queue, first to trade first (v1.2.83 / ADR 0032).
struct LevelOrder {
  uint64_t order_id{0};
  uint64_t qty{0};

  constexpr bool operator==(const LevelOrder&) const = default;
};

struct BookLevel {
  Uint128 price{};
  uint64_t qty{0};
  std::vector<LevelOrder> orders{};
};

struct BookAnswer {
  uint32_t instrument{0};
  uint64_t inst_seq{0};
  std::vector<BookLevel> bids;
  std::vector<BookLevel> asks;
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  nlohmann::json raw;
};

/// Resting open order returned by `/api/v1/orders` and `/api/v1/orders/{orderId}`.
struct OpenOrder {
  uint64_t order_id{0};
  uint64_t cl_ord_id{0};
  uint32_t session{0};
  uint32_t instrument{0};
  Side side{Side::Buy};
  Uint128 price{};
  uint64_t leaves{0};
  uint64_t cum_qty{0};
  std::string status{};
  nlohmann::json raw{};
  std::optional<PositionSide> position_side{};
  std::optional<uint64_t> display_qty{};
};

/// Response from `GET /api/v1/orders`.
struct OrdersAnswer {
  std::vector<OpenOrder> orders;
  nlohmann::json raw;
};

/// Response from `GET /api/v1/orders/{orderId}` and `GET /api/v1/client-orders/{clOrdId}`.
struct OrderView {
  std::optional<OpenOrder> order;
  std::vector<nlohmann::json> reports;
  nlohmann::json raw;
  std::optional<PositionSide> position_side{};
  std::optional<uint64_t> display_qty{};
};

/// Response from REST order and trigger mutation endpoints (HTTP 200 or 202).
struct OrderAnswer {
  std::string outcome;
  std::optional<std::string> reason;
  std::optional<uint64_t> order_id;
  std::optional<uint64_t> cl_ord_id;
  std::optional<uint64_t> trigger_id;
  std::optional<std::string> status;
  std::optional<uint64_t> cum_qty;
  std::optional<uint64_t> leaves;
  std::vector<nlohmann::json> reports;
  nlohmann::json raw;
  std::optional<PositionSide> position_side{};
  std::optional<uint64_t> display_qty{};
};

/// Response from `DELETE /api/v1/orders` (HTTP 200 or 202).
struct MassCancelAnswer {
  std::string outcome;
  std::optional<std::string> reason;
  std::optional<uint32_t> orders;
  std::optional<uint32_t> triggers_cancelled;
  std::vector<nlohmann::json> reports;
  nlohmann::json raw;
};

/// Response from `GET /api/v1/fills`.
struct FillsAnswer {
  std::optional<std::string> run_id;
  std::vector<nlohmann::json> fills;
  uint64_t through{0};
  uint64_t latest{0};
  std::optional<uint64_t> oldest;
  nlohmann::json raw;
};

/// Response from `GET /api/v1/session` and `DELETE /api/v1/session`.
struct SessionAnswer {
  std::optional<uint32_t> session;
  std::optional<std::string> cod;
  std::optional<bool> closed;
  nlohmann::json raw;
};

/// Realised PnL, fees, and funding accumulated from closed positions in the current run (v1.2.37).
struct ClosedTotals {
  Int128 realised{};
  Int128 fees{};
  Int128 funding{};
};

/// Account collateral totals snapshot (v1.2.1; closed added in v1.2.37).
struct CollateralTotals {
  uint64_t seq{0};
  uint64_t t{0};
  Int128 cash{};
  Int128 xyz{};
  Int128 equity{};
  Int128 collateral{};
  Int128 im{};
  Int128 mm{};
  std::optional<ClosedTotals> closed;
  nlohmann::json raw;
};

/// Account liquidation state snapshot (v1.2.1).
struct Liquidation {
  std::string state;
  std::string outcome;
  uint64_t seq{0};
  uint64_t t{0};
  nlohmann::json raw;
};

/// Settled instrument position entry (v1.2.1; at_run_start added in v1.2.12).
struct SettledRow {
  uint64_t seq{0};
  uint64_t t{0};
  uint32_t instrument{0};
  int64_t lots{0};
  std::string price;
  Int128 cash{};
  std::optional<std::string> at_run_start;
  nlohmann::json raw;
  std::optional<PositionSide> position_side{};
};

/// First- and second-order option sensitivities (v1.2.1).
struct Greeks {
  std::string delta{};
  std::string gamma{};
  std::string vega{};
  std::string theta{};
};

/// An option's Greeks per unit of the underlying at its mark (v1.2.80).
struct MarkGreeks {
  std::string forward{};
  std::optional<std::string> iv{};
  std::string delta{};
  std::string gamma{};
  std::string vega{};
  std::string theta{};
  nlohmann::json raw{};
};

/// An instrument's last mark returned by `GET /api/v1/marks` (v1.2.80).
struct Mark {
  uint32_t instrument{0};
  uint64_t inst_seq{0};
  std::string value{};
  std::optional<uint64_t> open_interest{};
  std::string status{};
  std::optional<MarkGreeks> greeks{};
  nlohmann::json raw{};
};

/// Response from `GET /api/v1/marks` (v1.2.80).
struct MarksAnswer {
  std::vector<Mark> marks{};
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  nlohmann::json raw{};
};

/// Per-position option Greeks (v1.2.1).
struct PositionGreeks {
  std::string forward{};
  std::optional<std::string> iv{};
  Greeks unit{};
  Greeks position{};
  nlohmann::json raw{};
};

/// Aggregated portfolio Greeks per underlying (v1.2.1).
struct UnderlyingGreeks {
  std::string underlying{};
  std::string delta{};
  std::string gamma{};
  std::string vega{};
  std::string theta{};
  nlohmann::json raw{};
};

/// Open position view returned by `/api/v1/positions` and `/api/v1/positions/{positionId}` (v1.2.1).
struct PositionView {
  std::string position_id;
  uint32_t instrument{0};
  int64_t lots{0};
  Int128 basis{};
  Int128 realised{};
  Int128 fees{};
  Int128 funding{};
  std::optional<std::string> entry_price;
  std::optional<std::string> mark;
  std::optional<Int128> upnl;
  std::optional<Int128> im;
  std::optional<Int128> mm;
  std::optional<PositionGreeks> greeks;
  nlohmann::json raw;
  std::optional<PositionSide> position_side{};
};

/// Previous run PnL summary on `GET /api/v1/account` (v1.2.12).
struct AccountPreviousRun {
  std::string run_id;
  Int128 realised{};
  Int128 fees{};
  Int128 funding{};
  nlohmann::json raw;
};

/// Response from `GET /api/v1/account/position-mode` and `PUT /api/v1/account/position-mode`.
struct PositionModeAnswer {
  PositionMode mode{PositionMode::OneWay};
  nlohmann::json raw{};
};

/// Extract a typed PositionModeRejectReason from a RestClient::set_position_mode error (HTTP 409).
[[nodiscard]] std::optional<PositionModeRejectReason> position_mode_reject_reason(
    const Error& err) noexcept;

/// Response from `GET /api/v1/account` (v1.2.1; previous_run added in v1.2.12; position_mode in v1.2.76).
struct AccountAnswer {
  uint64_t seq{0};
  uint64_t t{0};
  uint64_t position_count{0};
  std::optional<CollateralTotals> collateral;
  std::optional<Liquidation> liquidation;
  std::vector<SettledRow> settled;
  std::optional<AccountPreviousRun> previous_run;
  nlohmann::json raw;
  std::optional<PositionMode> position_mode{};
};

/// Optional query parameters for `GET /api/v1/positions` (v1.2.1).
struct PositionsQuery {
  std::optional<uint32_t> instrument;
  std::optional<std::string> underlying;
  std::optional<std::string> kind;
  std::vector<std::string> position_ids;
  std::optional<std::string> ids;
  std::optional<uint32_t> limit;
  std::optional<std::string> cursor;
  std::optional<bool> include_greeks;
};

/// Response from `GET /api/v1/positions` (v1.2.1).
struct PositionsAnswer {
  uint64_t seq{0};
  uint64_t t{0};
  std::vector<PositionView> positions;
  std::optional<std::string> next;
  std::vector<std::string> missing;
  std::vector<UnderlyingGreeks> greeks;
  nlohmann::json raw;
};

/// Response from `GET /api/v1/positions/{positionId}` (v1.2.1).
struct PositionAnswer {
  uint64_t seq{0};
  uint64_t t{0};
  PositionView position;
  nlohmann::json raw;
};

/// Request body for `POST /api/v1/orders`.
struct NewOrderBody {
  uint64_t cl_ord_id{0};
  std::optional<uint32_t> instrument{};
  std::optional<std::string> symbol{};
  Side side{Side::Buy};
  uint64_t qty{0};
  OrdType ord_type{OrdType::Limit};
  std::optional<Uint128> price{};
  std::optional<TimeInForce> tif{};
  bool post_only{false};
  bool reduce_only{false};
  std::optional<PositionSide> position_side{};
  std::optional<uint64_t> display_qty{};
};

/// Request body for `PUT /api/v1/orders/{orderId}` and `PUT /api/v1/client-orders/{clOrdId}`.
struct ReplaceBody {
  Uint128 price{};
  uint64_t qty{0};
};

/// Request body for `POST /api/v1/triggers`.
struct PlaceTriggerBody {
  uint64_t cl_ord_id{0};
  uint32_t instrument{0};
  Side side{Side::Buy};
  uint64_t qty{0};
  TriggerSource source{TriggerSource::Last};
  TriggerOp op{TriggerOp::AtOrAbove};
  Uint128 level{};
  OrdType ord_type{OrdType::Limit};
  std::optional<Uint128> price;
  std::optional<TimeInForce> tif;
  bool reduce_only{false};
  /// Shared OCO group identifier across sibling legs (omit or 0 if none).
  /// Manually cancelling one leg does not cancel the other.
  std::optional<uint64_t> oco;
  std::optional<PositionSide> position_side{};
};

/// Decode a `MarkGreeks` object from REST or WebSocket JSON (v1.2.80).
[[nodiscard]] Result<MarkGreeks> parse_mark_greeks(const nlohmann::json& j);

/// Decode a `PositionGreeks` object from REST or WebSocket JSON.
[[nodiscard]] Result<PositionGreeks> parse_position_greeks(const nlohmann::json& j);

/// Decode an `UnderlyingGreeks` object from REST or WebSocket JSON.
[[nodiscard]] Result<UnderlyingGreeks> parse_underlying_greeks(const nlohmann::json& j);

/// Decode a `PositionView` object from REST or WebSocket JSON.
[[nodiscard]] Result<PositionView> parse_position_view(const nlohmann::json& j);

/// Decode a `CollateralTotals` object from REST or WebSocket JSON.
[[nodiscard]] Result<CollateralTotals> parse_collateral_totals(const nlohmann::json& j);

/// Decode an `OpenOrder` object from REST or WebSocket JSON.
[[nodiscard]] Result<OpenOrder> parse_open_order(const nlohmann::json& j);

/// Decode an array of `LevelOrder` objects from REST or WebSocket JSON.
[[nodiscard]] Result<std::vector<LevelOrder>> parse_level_orders(const nlohmann::json& arr);

/// URL-encode a query parameter or path segment (RFC 3986 unreserved characters).
[[nodiscard]] std::string url_encode(std::string_view input);

/// Parse a raw HTTP/1.1 response from a ByteStream (supports Content-Length and chunked encoding).
[[nodiscard]] Result<HttpResponse> read_http_response(ByteStream& stream);

/// Synchronous HTTP/1.1 + TLS REST client for Xynthex `/api/v1/*` and `/auth/config`.
/// Non-2xx responses return `ErrorCode::HttpError` with the HTTP status code in
/// `Error::detail_code` and whole-second `Retry-After` values in `Error::retry_after` on 429
/// responses (`std::nullopt` when absent, non-integer, or on non-429 statuses).
class RestClient {
 public:
  using StreamFactory = std::function<Result<std::unique_ptr<ByteStream>>()>;

  /// Create a production HTTPS client targeting `host:port` (default 443).
  [[nodiscard]] static RestClient https(std::string host, uint16_t port = 443,
                                        std::string bearer_token = {},
                                        TlsConfig tls_config = {});

  /// Create a client backed by a custom ByteStream factory (useful for unit tests).
  [[nodiscard]] static RestClient with_stream_factory(std::string host, uint16_t port,
                                                      std::string bearer_token,
                                                      StreamFactory factory);

  /// Perform a raw HTTP GET request and return the parsed JSON body.
  [[nodiscard]] Result<nlohmann::json> get_json(std::string_view path_and_query,
                                                bool require_auth = true) const;

  /// Perform a raw HTTP request (GET, POST, PUT, DELETE) with optional JSON body.
  [[nodiscard]] Result<nlohmann::json> request_json(
      std::string_view method, std::string_view path_and_query, bool require_auth = true,
      const std::optional<nlohmann::json>& body = std::nullopt) const;

  // Public endpoints
  [[nodiscard]] Result<AuthConfig> auth_config() const;
  [[nodiscard]] Result<StatusAnswer> status() const;
  [[nodiscard]] Result<nlohmann::json> openapi() const;

  // Authenticated Bearer endpoints
  [[nodiscard]] Result<RunAnswer> run() const;
  [[nodiscard]] Result<RunsAnswer> runs(std::optional<uint64_t> before = std::nullopt,
                                        std::optional<uint32_t> limit = std::nullopt) const;
  [[nodiscard]] Result<InstrumentsAnswer> instruments(
      std::optional<std::string_view> status_filter = std::nullopt) const;
  [[nodiscard]] Result<InstrumentAnswer> instrument(uint32_t id) const;
  [[nodiscard]] Result<nlohmann::json> reference() const;
  [[nodiscard]] Result<MarksAnswer> marks(bool include_greeks = false) const;
  [[nodiscard]] Result<nlohmann::json> funding(uint32_t id) const;
  [[nodiscard]] Result<BookAnswer> book(uint32_t id, bool orders = false) const;
  [[nodiscard]] Result<nlohmann::json> trades(uint32_t id,
                                              std::optional<uint32_t> limit = std::nullopt) const;
  [[nodiscard]] Result<nlohmann::json> candles(std::string_view key,
                                               const CandleQuery& query = {}) const;
  [[nodiscard]] Result<nlohmann::json> index(const CandleQuery& query = {}) const;
  [[nodiscard]] Result<nlohmann::json> triggers() const;
  [[nodiscard]] Result<nlohmann::json> equity() const;

  // REST Order Entry, Triggers, Fills & Session (v1.1.4)
  [[nodiscard]] Result<OrdersAnswer> orders() const;
  [[nodiscard]] Result<OrderAnswer> place_order(const NewOrderBody& body) const;
  [[nodiscard]] Result<MassCancelAnswer> mass_cancel_orders(
      std::optional<uint32_t> instrument = std::nullopt,
      std::optional<Side> side = std::nullopt,
      std::optional<bool> triggers = std::nullopt) const;
  [[nodiscard]] Result<OrderView> order_by_id(uint64_t order_id) const;
  [[nodiscard]] Result<OrderAnswer> replace_order_by_id(uint64_t order_id,
                                                        const ReplaceBody& body) const;
  [[nodiscard]] Result<OrderAnswer> cancel_order_by_id(uint64_t order_id) const;
  [[nodiscard]] Result<OrderView> order_by_client_id(uint64_t cl_ord_id) const;
  [[nodiscard]] Result<OrderAnswer> replace_order_by_client_id(uint64_t cl_ord_id,
                                                               const ReplaceBody& body) const;
  [[nodiscard]] Result<OrderAnswer> cancel_order_by_client_id(uint64_t cl_ord_id) const;
  [[nodiscard]] Result<OrderAnswer> place_trigger(const PlaceTriggerBody& body) const;
  /// Cancel a resting trigger by client order ID. A trigger can only be cancelled
  /// from the same session that placed it. Manually cancelling one OCO leg does
  /// not cancel the other leg.
  [[nodiscard]] Result<OrderAnswer> cancel_trigger(uint64_t cl_ord_id) const;
  [[nodiscard]] Result<FillsAnswer> fills(
      std::optional<uint64_t> from = std::nullopt,
      std::optional<uint32_t> limit = std::nullopt,
      std::optional<bool> adl = std::nullopt,
      std::optional<std::string_view> run_id = std::nullopt) const;
  [[nodiscard]] Result<SessionAnswer> session() const;
  [[nodiscard]] Result<SessionAnswer> close_session() const;

  // Account & Positions (v1.2.1; position mode added in v1.2.76)
  [[nodiscard]] Result<AccountAnswer> account() const;
  [[nodiscard]] Result<PositionModeAnswer> position_mode() const;
  [[nodiscard]] Result<PositionModeAnswer> set_position_mode(PositionMode mode) const;
  [[nodiscard]] Result<PositionsAnswer> positions(const PositionsQuery& query = {}) const;
  [[nodiscard]] Result<PositionAnswer> position(
      std::string_view position_id, std::optional<bool> include_greeks = std::nullopt) const;

 private:
  RestClient(std::string host, uint16_t port, std::string bearer_token, StreamFactory factory);

  [[nodiscard]] Result<HttpResponse> perform_request(
      std::string_view method, std::string_view path_and_query, bool require_auth,
      std::optional<std::string_view> json_body = std::nullopt) const;

  std::string host_;
  uint16_t port_{443};
  std::string bearer_token_;
  StreamFactory stream_factory_;
};

}  // namespace xynthex

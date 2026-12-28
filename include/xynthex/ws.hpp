// SPDX-License-Identifier: MIT

#pragma once

#include "xynthex/rest.hpp"
#include "xynthex/tls.hpp"
#include "xynthex/types.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace xynthex {

/// RFC 6455 WebSocket opcodes.
enum class WsOpcode : uint8_t {
  Continuation = 0x0,
  Text = 0x1,
  Binary = 0x2,
  Close = 0x8,
  Ping = 0x9,
  Pong = 0xA,
};

/// Decoded RFC 6455 WebSocket frame.
struct WsFrame {
  bool fin{true};
  WsOpcode opcode{WsOpcode::Text};
  std::vector<uint8_t> payload;
};

/// Decoded RFC 6455 WebSocket Close frame status code and UTF-8 reason.
struct WsCloseInfo {
  uint16_t code{};
  std::string reason{};
};

/// Compute RFC 6455 Sec-WebSocket-Accept from Sec-WebSocket-Key using SHA-1 + Base64.
[[nodiscard]] std::string compute_ws_accept_key(std::string_view client_key);

/// Encode a single RFC 6455 WebSocket frame (client frames must be masked).
[[nodiscard]] std::vector<uint8_t> encode_ws_frame(WsOpcode opcode,
                                                   std::span<const uint8_t> payload,
                                                   bool mask = true,
                                                   std::array<uint8_t, 4> mask_key = {0, 0, 0, 0});

/// Read and decode a single RFC 6455 WebSocket frame from a ByteStream.
[[nodiscard]] Result<WsFrame> read_ws_frame(ByteStream& stream, size_t max_payload = 4U * 1024U * 1024U);

/// Client `newOrder` payload.
struct WsNewOrder {
  uint64_t req_id{0};
  uint64_t cl_ord_id{0};
  uint32_t instrument{0};
  Side side{Side::Buy};
  uint64_t qty{0};
  OrdType ord_type{OrdType::Limit};
  Uint128 price{};
  TimeInForce tif{TimeInForce::Gtc};
  bool post_only{false};
  bool reduce_only{false};
  std::optional<PositionSide> position_side{};
  std::optional<uint64_t> display_qty{};
};

/// Client `cancelOrder` payload.
struct WsCancelOrder {
  uint64_t req_id{0};
  CancelBy by{CancelBy::OrderId};
  uint64_t order_id{0};
  uint64_t cl_ord_id{0};
};

/// Client `replaceOrder` payload.
struct WsReplaceOrder {
  uint64_t req_id{0};
  CancelBy by{CancelBy::OrderId};
  uint64_t order_id{0};
  uint64_t cl_ord_id{0};
  Uint128 price{};
  uint64_t qty{0};
};

/// Client `placeTrigger` payload.
struct WsPlaceTrigger {
  uint64_t req_id{0};
  uint64_t cl_ord_id{0};
  uint32_t instrument{0};
  Side side{Side::Buy};
  uint64_t qty{0};
  TriggerSource source{TriggerSource::Last};
  TriggerOp op{TriggerOp::AtOrAbove};
  Uint128 level{};
  OrdType ord_type{OrdType::Limit};
  Uint128 price{};
  /// Time in force for the child order. Defaults to `TimeInForce::None`, which
  /// serializes as `""` for `OrdType::Market` and `"gtc"` for `OrdType::Limit`.
  TimeInForce tif{TimeInForce::None};
  bool reduce_only{false};
  /// Shared OCO group identifier across sibling legs (0 if none).
  /// Manually cancelling one leg does not cancel the other.
  uint64_t oco{0};
  std::optional<PositionSide> position_side{};
};

/// Typed server frame kind discriminator.
enum class WsServerFrameKind : uint8_t {
  Unknown = 0,
  Welcome,
  Error,
  Subscribed,
  DefinitionsEnd,
  InstrumentDefinition,
  InstrumentStatus,
  BookSnapshot,
  BookDelta,
  Trade,
  Mark,
  FundingRate,
  IndexValue,
  OptionForward,
  Fixing,
  Settlement,
  RefSnapshot,
  ReleaseEnd,
  Heartbeat,
  RunStatus,
  RunEnded,
  SessionInfo,
  OrderAccepted,
  OrderRejected,
  Fill,
  OrderDone,
  OrderReplaced,
  ReplaceRejected,
  CancelRejected,
  EdgeReject,
  ReplayGap,
  ReplayComplete,
  SessionClosed,
  TriggerAccepted,
  TriggerRejected,
  TriggerFired,
  TriggerCancelled,
  TriggerDeferred,
  AdlClose,
  LiquidationStatus,
  AccountSnapshot,
  OpenOrder,
  OpenTrigger,
  Position,
  Settled,
  Collateral,
  MassCancelReport,
  MassCancelRejected,
  PositionModeChanged,
  PositionModeRejected,
};

[[nodiscard]] WsServerFrameKind ws_server_frame_kind(std::string_view type_name) noexcept;

/// Optional subscription flags for `WsClient::subscribe` (Xynthex 1.2.80+ / 1.2.83+).
struct WsSubscribeOptions {
  bool greeks{false};
  bool orders{false};
};

/// One level in a WebSocket `bookSnapshot` or `bookDelta` frame.
struct WsBookLevel {
  Side side{Side::Buy};
  Uint128 price{};
  uint64_t qty{0};
  /// Resting order queue at this level when subscribed with `orders: true` (ADR 0032).
  std::optional<std::vector<LevelOrder>> orders{};
};

/// Decoded WebSocket `bookSnapshot` or `bookDelta` frame (Xynthex 1.2.83+).
struct WsBookMessage {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint32_t instrument{0};
  uint64_t inst_seq{0};
  uint32_t part{0};
  bool last_part{true};
  std::vector<WsBookLevel> levels{};
};

/// Decoded `collateral` frame (and `accountSnapshot.collateral`) with optional
/// per-position and portfolio-level Greeks (Xynthex 1.2.80+).
struct WsCollateral {
  CollateralTotals totals{};
  std::vector<PositionView> positions{};
  std::vector<UnderlyingGreeks> greeks{};
};

/// Decoded Xynthex WebSocket server message.
struct WsServerFrame {
  WsServerFrameKind kind{WsServerFrameKind::Unknown};
  std::string type{};
  nlohmann::json payload{};
  /// Optional request identifier echoed on server error frames (Xynthex 1.2.62+).
  std::optional<std::string> req_id{};
  /// Optional client order identifier echoed on server error frames (Xynthex 1.2.62+).
  std::optional<std::string> cl_ord_id{};
  /// Optional position mode carried on `accountSnapshot` (`positionMode`) and
  /// `positionModeChanged` (`mode`) frames (Xynthex 1.2.76+).
  std::optional<PositionMode> position_mode{};
  /// Optional position leg carried on hedged order, fill, trigger, position, ADL,
  /// and settled frames (Xynthex 1.2.76+).
  std::optional<PositionSide> position_side{};
  /// Optional reject reason carried on `positionModeRejected` frames (Xynthex 1.2.76+).
  std::optional<PositionModeRejectReason> position_mode_reject_reason{};
  /// Optional option Greeks carried on `mark` frames when subscribed with `greeks: true`
  /// (Xynthex 1.2.80+).
  std::optional<MarkGreeks> mark_greeks{};
  /// Optional decoded collateral snapshot carried on `collateral` and `accountSnapshot`
  /// frames, including per-position and portfolio-level Greeks when subscribed with
  /// `greeks: true` (Xynthex 1.2.80+).
  std::optional<WsCollateral> collateral{};
  /// Optional iceberg display quantity carried on `orderAccepted` and `openOrder` frames
  /// (Xynthex 1.2.83+ / ADR 0031).
  std::optional<uint64_t> display_qty{};
  /// Optional decoded open order carried on `openOrder` frames (Xynthex 1.2.83+).
  std::optional<OpenOrder> open_order{};
  /// Decoded open orders carried on `accountSnapshot` frames (Xynthex 1.2.83+).
  std::vector<OpenOrder> account_orders{};
  /// Optional decoded book snapshot or delta carried on `bookSnapshot` and `bookDelta`
  /// frames, including per-level order queues when subscribed with `orders: true` (ADR 0032).
  std::optional<WsBookMessage> book{};
};

/// Default maximum number of unread server frames buffered by the background reader.
inline constexpr size_t kDefaultWsMaxQueue = 4096U;

/// RFC 6455 WebSocket + Xynthex JSON client over TLS (or injectable ByteStream).
/// When backed by a pollable socket (such as TlsStream), WsClient runs a background
/// reader thread that answers server Ping frames automatically, queues incoming server
/// messages for read_server_frame() up to max_queue (closing the connection with
/// ErrorCode::SlowConsumer if exceeded), and marks the connection closed on Close or EOF.
class WsClient {
 public:
  static constexpr size_t kMaxClientFrameBytes = 65536U;

  ~WsClient();
  WsClient(const WsClient&) = delete;
  WsClient& operator=(const WsClient&) = delete;
  WsClient(WsClient&& other) noexcept;
  WsClient& operator=(WsClient&& other) noexcept;

  /// Connect over TLS and perform RFC 6455 WebSocket upgrade handshake.
  [[nodiscard]] static Result<WsClient> connect(std::string_view host, uint16_t port = 443,
                                                std::string_view path = "/ws",
                                                const TlsConfig& tls_config = {},
                                                size_t max_queue = kDefaultWsMaxQueue);

  /// Perform RFC 6455 handshake over an already-connected ByteStream (for unit tests).
  [[nodiscard]] static Result<WsClient> upgrade(std::unique_ptr<ByteStream> stream,
                                                std::string_view host,
                                                std::string_view path = "/ws",
                                                size_t max_queue = kDefaultWsMaxQueue);

  /// Wrap an already-upgraded ByteStream directly (for unit tests).
  [[nodiscard]] static WsClient from_stream(std::unique_ptr<ByteStream> stream,
                                            size_t max_queue = kDefaultWsMaxQueue);

  /// Send `hello` and wait for `welcome` (fails if server returns `error`).
  [[nodiscard]] Result<WsServerFrame> hello(std::string_view token);

  [[nodiscard]] Result<void> subscribe(uint32_t id, SubScope scope,
                                       std::span<const uint32_t> instruments = {},
                                       bool greeks = false, bool orders = false);
  [[nodiscard]] Result<void> subscribe(uint32_t id, SubScope scope, bool greeks,
                                       bool orders = false);
  [[nodiscard]] Result<void> subscribe(uint32_t id, SubScope scope,
                                       std::span<const uint32_t> instruments,
                                       WsSubscribeOptions options);
  [[nodiscard]] Result<void> subscribe(uint32_t id, SubScope scope, WsSubscribeOptions options);
  [[nodiscard]] Result<void> unsubscribe(uint32_t id, SubScope scope,
                                         std::span<const uint32_t> instruments = {});
  [[nodiscard]] Result<void> open_session(
      uint32_t id, CancelOnDisconnect cod = CancelOnDisconnect::AccountDefault,
      bool takeover = false);
  [[nodiscard]] Result<void> close_session();
  [[nodiscard]] Result<void> new_order(const WsNewOrder& req);
  [[nodiscard]] Result<void> cancel_order(const WsCancelOrder& req);
  [[nodiscard]] Result<void> replace_order(const WsReplaceOrder& req);
  [[nodiscard]] Result<void> report_replay_request(uint64_t req_id, uint64_t from);
  [[nodiscard]] Result<void> place_trigger(const WsPlaceTrigger& req);
  /// Cancel a resting trigger by client order ID. A trigger can only be cancelled
  /// from the same session that placed it. Manually cancelling one OCO leg does
  /// not cancel the other leg.
  [[nodiscard]] Result<void> cancel_trigger(uint64_t req_id, uint64_t cl_ord_id);
  [[nodiscard]] Result<void> mass_cancel(uint64_t req_id,
                                         std::optional<uint32_t> instrument = std::nullopt,
                                         std::optional<Side> side = std::nullopt,
                                         bool triggers = false);
  [[nodiscard]] Result<void> set_position_mode(uint64_t req_id, PositionMode mode);

  /// Send a raw JSON frame (enforces 64 KiB max client frame size).
  [[nodiscard]] Result<void> send_json(const nlohmann::json& msg);

  /// Read the next Xynthex JSON server frame (automatically responds to Ping with Pong).
  [[nodiscard]] Result<WsServerFrame> read_server_frame();

  /// Return the RFC 6455 close code and reason sent by the server, if a Close frame
  /// carrying a 2-byte status code was received. Returns std::nullopt if the connection
  /// is still open, was closed with an empty Close frame, or was dropped without a Close frame.
  [[nodiscard]] std::optional<WsCloseInfo> close_info() const;

  /// Send a WebSocket close frame and close the underlying stream.
  void close() noexcept;

 private:
  struct Impl;
  explicit WsClient(std::unique_ptr<ByteStream> stream, size_t max_queue = kDefaultWsMaxQueue);

  std::unique_ptr<Impl> impl_;
};

}  // namespace xynthex

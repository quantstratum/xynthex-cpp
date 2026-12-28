// SPDX-License-Identifier: MIT

#pragma once

#include "xynthex/tls.hpp"
#include "xynthex/types.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace xynthex {

inline constexpr uint16_t kSofhEncodingSbeLe = 0xEB50U;
inline constexpr size_t kSofhHeaderSize = 6U;
inline constexpr size_t kSbeHeaderSize = 8U;
inline constexpr size_t kSbeOeMaxFrameBytes = 4096U;
inline constexpr size_t kSbeMdMaxFrameBytes = 65536U;

inline constexpr uint16_t kFixpSchemaId = 2748U;
inline constexpr uint16_t kFixpVersion = 0U;
inline constexpr uint16_t kXynthexSchemaId = 22617U;
inline constexpr uint16_t kXynthexVersion = 6U;
inline constexpr uint16_t kSbeSchemaVersion = kXynthexVersion;

/// 8-byte little-endian SBE message header.
struct SbeHeader {
  uint16_t block_length{0};
  uint16_t template_id{0};
  uint16_t schema_id{0};
  uint16_t version{0};
};

// ============================================================================
// Framing & Header Helpers
// ============================================================================

[[nodiscard]] std::vector<uint8_t> encode_sofh_frame(std::span<const uint8_t> sbe_payload);
[[nodiscard]] Result<std::vector<uint8_t>> read_sofh_frame(ByteStream& stream);

[[nodiscard]] std::vector<uint8_t> encode_le4_frame(std::span<const uint8_t> sbe_payload);
[[nodiscard]] Result<std::vector<uint8_t>> read_le4_frame(ByteStream& stream);

[[nodiscard]] Result<SbeHeader> decode_sbe_header(std::span<const uint8_t> buf);

// ============================================================================
// FIXP Session Templates (Schema 2748, Version 0)
// ============================================================================

using SessionUuid = std::array<uint8_t, 16>;

enum class FixpFlowType : uint8_t {
  Idempotent = 1,
  Unsequenced = 2,
};

struct FixpNegotiate {
  SessionUuid session_id{};
  uint64_t timestamp{0};
  uint8_t client_flow{static_cast<uint8_t>(FixpFlowType::Idempotent)};
  std::vector<uint8_t> credentials;
};

struct FixpNegotiationResponse {
  SessionUuid session_id{};
  uint64_t request_timestamp{0};
  uint8_t server_flow{0};
  std::vector<uint8_t> credentials;
};

struct FixpNegotiationReject {
  SessionUuid session_id{};
  uint64_t request_timestamp{0};
  uint8_t code{0};
  std::string reason;
};

struct FixpEstablish {
  SessionUuid session_id{};
  uint64_t timestamp{0};
  uint32_t keepalive_interval{30000};
  uint64_t next_seq_no{1};
  std::vector<uint8_t> credentials;
};

struct FixpEstablishmentAck {
  SessionUuid session_id{};
  uint64_t request_timestamp{0};
  uint32_t keepalive_interval{0};
  uint64_t next_seq_no{0};
};

struct FixpEstablishmentReject {
  SessionUuid session_id{};
  uint64_t request_timestamp{0};
  uint8_t code{0};
  std::string reason;
};

struct FixpSequence {
  uint64_t next_seq_no{0};
};

struct FixpContext {
  SessionUuid session_id{};
  uint64_t next_seq_no{0};
};

struct FixpUnsequencedHeartbeat {};

struct FixpRetransmitRequest {
  SessionUuid session_id{};
  uint64_t timestamp{0};
  uint64_t from_seq_no{0};
  uint32_t count{0};
};

struct FixpRetransmission {
  SessionUuid session_id{};
  uint64_t request_timestamp{0};
  uint64_t next_seq_no{0};
  uint32_t count{0};
};

struct FixpRetransmitReject {
  SessionUuid session_id{};
  uint64_t request_timestamp{0};
  uint8_t code{0};
  std::string reason;
};

struct FixpTerminate {
  SessionUuid session_id{};
  uint8_t code{0};
  std::string reason;
};

struct FixpFinishedSending {
  SessionUuid session_id{};
  uint64_t last_seq_no{0};
};

struct FixpFinishedReceiving {
  SessionUuid session_id{};
};

struct FixpApplied {
  uint64_t from_seq_no{0};
  uint32_t count{0};
};

struct FixpNotApplied {
  uint64_t from_seq_no{0};
  uint32_t count{0};
};

using FixpMessage =
    std::variant<FixpNegotiate, FixpNegotiationResponse, FixpNegotiationReject, FixpEstablish,
                 FixpEstablishmentAck, FixpEstablishmentReject, FixpSequence, FixpContext,
                 FixpUnsequencedHeartbeat, FixpRetransmitRequest, FixpRetransmission,
                 FixpRetransmitReject, FixpTerminate, FixpFinishedSending, FixpFinishedReceiving,
                 FixpApplied, FixpNotApplied>;

[[nodiscard]] std::vector<uint8_t> encode_fixp_negotiate(const FixpNegotiate& msg);
[[nodiscard]] std::vector<uint8_t> encode_fixp_establish(const FixpEstablish& msg);
[[nodiscard]] std::vector<uint8_t> encode_fixp_sequence(const FixpSequence& msg);
[[nodiscard]] std::vector<uint8_t> encode_fixp_context(const FixpContext& msg);
[[nodiscard]] std::vector<uint8_t> encode_fixp_unsequenced_heartbeat();
[[nodiscard]] std::vector<uint8_t> encode_fixp_retransmit_request(const FixpRetransmitRequest& msg);
[[nodiscard]] std::vector<uint8_t> encode_fixp_terminate(const FixpTerminate& msg);
[[nodiscard]] std::vector<uint8_t> encode_fixp_finished_sending(const FixpFinishedSending& msg);
[[nodiscard]] std::vector<uint8_t> encode_fixp_finished_receiving(const FixpFinishedReceiving& msg);
[[nodiscard]] Result<FixpMessage> decode_fixp_message(std::span<const uint8_t> sbe_bytes);

/// Human-readable name for a FIXP NegotiationReject code (schema 2748), or the
/// decimal code string when the code is unknown.
[[nodiscard]] std::string fixp_negotiation_reject_name(uint8_t code);

/// Human-readable name for a FIXP EstablishmentReject code (schema 2748), or the
/// decimal code string when the code is unknown.
[[nodiscard]] std::string fixp_establishment_reject_name(uint8_t code);

// ============================================================================
// SBE-MD Templates (Schema 22617, Version 6, IDs 1..25)
// ============================================================================

struct SbeMdLogon {
  std::string token;
};

struct SbeMdLogonAck {
  uint32_t feed{0};
  uint32_t protocol_version{0};
  uint32_t heartbeat_ms{0};
  uint32_t snapshot_part_levels{0};
  uint32_t cash_decimals{0};
  Dec128 xyz_quantum{};
};

struct SbeMdLogonReject {
  uint16_t reason{0};
};

struct SbeMdSubscribe {
  uint32_t request_id{0};
  SubScope scope{SubScope::All};
  std::vector<uint32_t> instruments{};
  bool orders{false};
};

struct SbeMdSubscribeAck {
  uint32_t request_id{0};
};

struct SbeMdSubscribeReject {
  uint32_t request_id{0};
  uint16_t reason{0};
  uint32_t instrument{0};
};

struct SbeInstrumentDefinition {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint64_t def_seq{0};
  uint64_t event_t{0};
  uint32_t instrument{0};
  std::string symbol;
  uint8_t kind{0};
  std::string underlying;
  std::string quote;
  std::string settlement;
  Dec128 contract_size{};
  Dec128 tick{};
  Dec128 lot{};
  uint64_t min_qty{0};
  uint64_t max_qty{0};
  uint32_t fee_schedule{0};
  uint64_t expiry{0};
  uint64_t listing_time{0};
  Dec128 strike{};
  uint8_t put_call{0};
  uint8_t status{0};
};

struct SbeInstrumentStatus {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint64_t def_seq{0};
  uint64_t event_t{0};
  uint32_t instrument{0};
  uint8_t status{0};
};

struct SbeBookLevel {
  uint8_t side{0};
  Uint128 price{};
  uint64_t qty{0};
};

struct SbeBookSnapshot {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint32_t instrument{0};
  uint64_t inst_seq{0};
  uint32_t part{0};
  bool last_part{false};
  std::vector<SbeBookLevel> levels;
};

struct SbeBookDelta {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint32_t instrument{0};
  uint64_t inst_seq{0};
  uint32_t part{0};
  bool last_part{false};
  std::vector<SbeBookLevel> levels;
};

struct SbeTrade {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint32_t instrument{0};
  uint64_t inst_seq{0};
  uint64_t event_t{0};
  uint64_t trade_id{0};
  Uint128 price{};
  uint64_t qty{0};
  uint8_t taker_side{0};
};

struct SbeMark {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint32_t instrument{0};
  uint64_t inst_seq{0};
  uint64_t event_t{0};
  Dec128 value{};
  bool has_open_interest{false};
  uint64_t open_interest{0};
};

struct SbeFundingRate {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint32_t instrument{0};
  uint64_t inst_seq{0};
  uint64_t event_t{0};
  Dec128 rate{};
  Dec128 premium{};
  Dec128 interest{};
  Dec128 mark{};
};

struct SbeIndexValue {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint64_t ref_seq{0};
  uint64_t event_t{0};
  Dec128 value{};
  bool stale{false};
};

struct SbeOptionForward {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint64_t ref_seq{0};
  uint64_t event_t{0};
  uint64_t expiry{0};
  Dec128 value{};
};

struct SbeFixing {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint64_t ref_seq{0};
  uint64_t event_t{0};
  uint64_t expiry{0};
  uint64_t k{0};
  Dec128 value{};
};

struct SbeSettlement {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint64_t ref_seq{0};
  uint64_t event_t{0};
  uint64_t expiry{0};
  Dec128 price{};
};

struct SbeRefForward {
  uint64_t expiry{0};
  uint64_t event_t{0};
  Dec128 value{};
};

struct SbeRefFixing {
  uint64_t expiry{0};
  uint64_t k{0};
  Dec128 value{};
};

struct SbeRefSnapshot {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint64_t ref_seq{0};
  uint64_t index_event_t{0};
  Dec128 index_value{};
  bool index_stale{false};
  bool has_index{false};
  std::vector<SbeRefForward> forwards;
  std::vector<SbeRefFixing> fixings;
};

struct SbeReleaseEnd {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
};

struct SbeHeartbeat {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
};

struct SbeRunStatus {
  Dec128 k{};
  uint64_t lag_ns{0};
  uint64_t late_count{0};
  bool sealed{false};
};

struct SbeRunEnded {
  uint64_t feed_seq{0};
};

struct SbeBookOrder {
  uint8_t side{0};
  Uint128 price{};
  uint64_t order_id{0};
  uint64_t qty{0};
};

struct SbeBookOrders {
  uint64_t feed_seq{0};
  uint64_t release_t{0};
  uint32_t instrument{0};
  uint64_t inst_seq{0};
  uint32_t part{0};
  bool last_part{false};
  std::vector<SbeBookOrder> orders{};
};

struct SbeDefinitionsEnd {
  uint32_t request_id{0};
  uint64_t def_seq{0};
};

using SbeMdMessage =
    std::variant<SbeMdLogonAck, SbeMdLogonReject, SbeMdSubscribeAck, SbeMdSubscribeReject,
                 SbeInstrumentDefinition, SbeInstrumentStatus, SbeBookSnapshot, SbeBookDelta,
                 SbeTrade, SbeMark, SbeFundingRate, SbeIndexValue, SbeOptionForward, SbeFixing,
                 SbeSettlement, SbeRefSnapshot, SbeReleaseEnd, SbeHeartbeat, SbeRunStatus,
                 SbeRunEnded, SbeDefinitionsEnd, SbeBookOrders>;

[[nodiscard]] std::vector<uint8_t> encode_sbe_md_logon(std::string_view token);
[[nodiscard]] std::vector<uint8_t> encode_sbe_md_subscribe(const SbeMdSubscribe& msg);
[[nodiscard]] std::vector<uint8_t> encode_sbe_md_unsubscribe(const SbeMdSubscribe& msg);
[[nodiscard]] Result<SbeMdMessage> decode_sbe_md_message(std::span<const uint8_t> sbe_bytes);

// ============================================================================
// SBE-OE Templates (Schema 22617, Version 6, IDs 100..130)
// ============================================================================

/// Common 33-byte report header (`RPT_HDR`).
struct SbeReportHeader {
  uint64_t acct_seq{0};
  uint64_t seq{0};
  uint32_t index{0};
  uint64_t t{0};
  uint32_t session{0};
  bool replayed{false};
};

/// Common 87-byte order report header (`ORD_HDR`).
struct SbeOrderHeader {
  SbeReportHeader rpt;
  uint64_t order_id{0};
  uint64_t cl_ord_id{0};
  uint32_t instrument{0};
  uint8_t side{0};
  uint64_t cum_qty{0};
  Int128 cum_cash{};
  uint64_t leaves{0};
  uint8_t status{0};
};

struct SbeCredentials {
  uint32_t account{0};
  CancelOnDisconnect cod{CancelOnDisconnect::AccountDefault};
  std::string secret;
};

struct SbeNewOrder {
  uint64_t cl_ord_id{0};
  uint32_t instrument{0};
  Side side{Side::Buy};
  uint64_t qty{0};
  OrdType ord_type{OrdType::Limit};
  Uint128 price{};
  TimeInForce tif{TimeInForce::Gtc};
  uint8_t exec_inst{0};
  std::optional<PositionSide> position_side{};
  uint64_t display_qty{0};
};

struct SbeMassCancel {
  MassCancelScope scope{MassCancelScope::All};
  uint32_t instrument{0};
  MassCancelSide side{MassCancelSide::Both};
  bool triggers{false};
};

struct SbeCancelOrder {
  CancelBy by{CancelBy::OrderId};
  uint64_t order_id{0};
  uint64_t cl_ord_id{0};
};

struct SbeReplaceOrder {
  CancelBy by{CancelBy::OrderId};
  uint64_t order_id{0};
  uint64_t cl_ord_id{0};
  Uint128 price{};
  uint64_t qty{0};
};

struct SbePlaceTrigger {
  uint64_t cl_ord_id{0};
  uint32_t instrument{0};
  Side side{Side::Buy};
  uint64_t qty{0};
  TriggerSource source{TriggerSource::Last};
  TriggerOp op{TriggerOp::AtOrAbove};
  Uint128 level{};
  OrdType ord_type{OrdType::Limit};
  Uint128 price{};
  TimeInForce tif{TimeInForce::Gtc};
  bool reduce_only{false};
  /// Shared OCO group identifier across sibling legs (0 if none).
  uint64_t oco{0};
  std::optional<PositionSide> position_side{};
};

struct SbeSessionInfo {
  uint32_t session{0};
  uint32_t account{0};
  uint8_t cod{0};
  uint32_t cash_decimals{0};
  Dec128 xyz_quantum{};
};

struct SbeOrderAccepted {
  SbeOrderHeader ord{};
  uint64_t req_ref{0};
  uint32_t req_session{0};
  Uint128 limit{};
  std::optional<PositionSide> position_side{};
  uint64_t display_qty{0};
};

struct SbeOrderRejected {
  SbeOrderHeader ord;
  uint64_t req_ref{0};
  uint32_t req_session{0};
  uint16_t reason{0};
  uint16_t sub_code{0};
  std::string text;
  std::optional<PositionSide> position_side{};
};

struct SbeFill {
  SbeOrderHeader ord;
  uint64_t trade_id{0};
  uint8_t liquidity{0};
  Uint128 price{};
  uint64_t qty{0};
  Int128 fee{};
  std::optional<PositionSide> position_side{};
};

struct SbeOrderDone {
  SbeOrderHeader ord;
  uint8_t terminal{0};
  uint8_t cancel_reason{0};
  uint64_t req_ref{0};
  uint32_t req_session{0};
  std::optional<PositionSide> position_side{};
};

struct SbeOrderReplaced {
  SbeOrderHeader ord;
  uint64_t req_ref{0};
  uint32_t req_session{0};
  Uint128 price{};
  uint64_t qty{0};
  std::optional<PositionSide> position_side{};
};

struct SbeReplaceRejected {
  SbeOrderHeader ord;
  uint64_t req_ref{0};
  uint32_t req_session{0};
  uint16_t reason{0};
  uint16_t sub_code{0};
  std::optional<PositionSide> position_side{};
};

struct SbeCancelRejected {
  SbeOrderHeader ord;
  uint64_t req_ref{0};
  uint32_t req_session{0};
  uint16_t reason{0};
  std::optional<PositionSide> position_side{};
};

struct SbeEdgeReject {
  uint16_t ref_template{0};
  uint64_t req_ref{0};
  uint64_t cl_ord_id{0};
  uint64_t order_id{0};
  uint16_t reason{0};
  std::string text;
};

struct SbeReplayGap {
  uint64_t oldest{0};
};

struct SbeReplayComplete {
  uint64_t through{0};
  uint64_t latest{0};
};

struct SbeSessionClosed {
  SbeReportHeader rpt;
  uint8_t close_reason{0};
  uint32_t cancelled{0};
};

struct SbeAdlClose {
  SbeReportHeader rpt;
  uint32_t instrument{0};
  uint8_t side{0};
  uint64_t lots{0};
  int64_t position{0};
  Int128 cash{};
  bool at_mark{false};
  std::optional<PositionSide> position_side{};
};

struct SbeLiquidationStatus {
  SbeReportHeader rpt;
  uint8_t state{0};
  uint8_t outcome{0};
};

struct SbeOrderRunEnded {
  uint64_t feed_seq{0};
};

struct SbeTriggerAccepted {
  SbeReportHeader rpt;
  uint64_t req_ref{0};
  uint32_t req_session{0};
  uint64_t trigger_id{0};
  uint64_t cl_ord_id{0};
  uint32_t instrument{0};
  uint8_t side{0};
  uint64_t qty{0};
  uint8_t source{0};
  uint8_t op{0};
  Uint128 level{};
  uint8_t ord_type{0};
  Uint128 price{};
  uint8_t tif{0};
  bool reduce_only{false};
  /// Shared OCO group identifier across sibling legs (0 if none).
  uint64_t oco{0};
  std::optional<PositionSide> position_side{};
};

struct SbeTriggerRejected {
  SbeReportHeader rpt;
  uint64_t req_ref{0};
  uint32_t req_session{0};
  uint64_t cl_ord_id{0};
  uint8_t reason{0};
};

struct SbeTriggerFired {
  SbeReportHeader rpt;
  uint64_t trigger_id{0};
  uint64_t cl_ord_id{0};
  uint64_t qty{0};
};

struct SbeTriggerCancelled {
  SbeReportHeader rpt;
  uint64_t req_ref{0};
  uint32_t req_session{0};
  uint64_t trigger_id{0};
  uint8_t reason{0};
};

struct SbeTriggerDeferred {
  SbeReportHeader rpt;
  uint64_t trigger_id{0};
};

struct SbeMassCancelReport {
  SbeReportHeader rpt;
  uint64_t req_ref{0};
  uint32_t req_session{0};
  MassCancelScope scope{MassCancelScope::All};
  uint32_t instrument{0};
  MassCancelSide side{MassCancelSide::Both};
  bool triggers{false};
  MassCancelOutcome outcome{MassCancelOutcome::Applied};
  uint32_t orders{0};
  uint32_t triggers_cancelled{0};
  uint16_t reason{0};
};

using SbeOeMessage =
    std::variant<FixpMessage, SbeSessionInfo, SbeOrderAccepted, SbeOrderRejected, SbeFill,
                 SbeOrderDone, SbeOrderReplaced, SbeReplaceRejected, SbeCancelRejected,
                 SbeEdgeReject, SbeReplayGap, SbeReplayComplete, SbeSessionClosed, SbeAdlClose,
                 SbeLiquidationStatus, SbeOrderRunEnded, SbeTriggerAccepted, SbeTriggerRejected,
                 SbeTriggerFired, SbeTriggerCancelled, SbeTriggerDeferred, SbeMassCancelReport>;

[[nodiscard]] std::vector<uint8_t> encode_sbe_credentials(const SbeCredentials& msg);
[[nodiscard]] std::vector<uint8_t> encode_sbe_new_order(const SbeNewOrder& msg);
[[nodiscard]] Result<SbeNewOrder> decode_sbe_new_order(std::span<const uint8_t> sbe_bytes);
[[nodiscard]] std::vector<uint8_t> encode_sbe_cancel_order(const SbeCancelOrder& msg);
[[nodiscard]] std::vector<uint8_t> encode_sbe_replace_order(const SbeReplaceOrder& msg);
[[nodiscard]] std::vector<uint8_t> encode_sbe_report_replay_request(uint64_t from);
[[nodiscard]] std::vector<uint8_t> encode_sbe_place_trigger(const SbePlaceTrigger& msg);
[[nodiscard]] std::vector<uint8_t> encode_sbe_cancel_trigger(uint64_t cl_ord_id);
[[nodiscard]] std::vector<uint8_t> encode_sbe_mass_cancel(const SbeMassCancel& msg);
[[nodiscard]] Result<SbeOeMessage> decode_sbe_oe_message(std::span<const uint8_t> sbe_bytes);

// ============================================================================
// SBE-MD & SBE-OE Clients
// ============================================================================

/// SBE Market Data client (4-byte LE framing over TLS, port 9880).
class SbeMdClient {
 public:
  [[nodiscard]] static Result<SbeMdClient> connect(std::string_view host, uint16_t port = 9880,
                                                   const TlsConfig& tls_config = {});
  [[nodiscard]] static SbeMdClient from_stream(std::unique_ptr<ByteStream> stream);

  [[nodiscard]] Result<SbeMdLogonAck> logon(std::string_view token);
  [[nodiscard]] Result<void> subscribe(uint32_t request_id, SubScope scope,
                                       std::span<const uint32_t> instruments = {},
                                       bool orders = false);
  [[nodiscard]] Result<void> subscribe(uint32_t request_id, SubScope scope, bool orders);
  [[nodiscard]] Result<void> unsubscribe(uint32_t request_id, SubScope scope,
                                         std::span<const uint32_t> instruments = {});
  [[nodiscard]] Result<SbeMdMessage> read_message();

  void close() noexcept;

 private:
  explicit SbeMdClient(std::unique_ptr<ByteStream> stream) noexcept;
  [[nodiscard]] Result<void> send_raw(std::span<const uint8_t> sbe_payload);

  std::unique_ptr<ByteStream> stream_;
  std::vector<uint8_t> rx_buffer_;
  bool closed_{false};
};

/// SBE Order Entry / FIXP client (SOFH framing over TLS, port 9879).
class SbeOeClient {
 public:
  [[nodiscard]] static Result<SbeOeClient> connect(std::string_view host, uint16_t port = 9879,
                                                   const TlsConfig& tls_config = {});
  [[nodiscard]] static SbeOeClient from_stream(std::unique_ptr<ByteStream> stream);

  /// Run full FIXP Negotiate -> NegotiationResponse -> Establish -> EstablishmentAck handshake.
  [[nodiscard]] Result<FixpEstablishmentAck> handshake(
      uint32_t account_id, std::string_view token,
      CancelOnDisconnect cod = CancelOnDisconnect::AccountDefault,
      uint32_t keepalive_ms = 30000,
      FixpFlowType flow = FixpFlowType::Idempotent);

  [[nodiscard]] Result<void> new_order(const SbeNewOrder& req);
  [[nodiscard]] Result<void> cancel_order(const SbeCancelOrder& req);
  [[nodiscard]] Result<void> replace_order(const SbeReplaceOrder& req);
  [[nodiscard]] Result<void> report_replay_request(uint64_t from);
  [[nodiscard]] Result<void> place_trigger(const SbePlaceTrigger& req);
  [[nodiscard]] Result<void> cancel_trigger(uint64_t cl_ord_id);
  [[nodiscard]] Result<void> mass_cancel(const SbeMassCancel& req);
  [[nodiscard]] Result<void> send_sequence(uint64_t next_seq_no);
  /// Keep the session alive while it sends nothing else: FIXP Sequence (8) with the next
  /// sequence number on an idempotent flow (the default), UnsequencedHeartbeat (10) on an
  /// unsequenced one. The venue ends a sequenced session that sends the unsequenced heartbeat.
  [[nodiscard]] Result<void> send_heartbeat();
  [[nodiscard]] Result<void> terminate(uint8_t code = 0, std::string_view reason = {});

  [[nodiscard]] Result<SbeOeMessage> read_message();
  [[nodiscard]] SessionUuid session_id() const noexcept { return session_id_; }
  /// FIXP sequence number of the next application message.
  [[nodiscard]] uint64_t next_seq_no() const noexcept { return next_seq_no_; }

  void close() noexcept;

 private:
  explicit SbeOeClient(std::unique_ptr<ByteStream> stream) noexcept;
  [[nodiscard]] Result<void> send_app(std::span<const uint8_t> sbe_payload);
  [[nodiscard]] Result<void> send_raw(std::span<const uint8_t> sbe_payload);

  std::unique_ptr<ByteStream> stream_;
  std::vector<uint8_t> rx_buffer_;
  SessionUuid session_id_{};
  FixpFlowType flow_{FixpFlowType::Idempotent};
  uint64_t next_seq_no_{1ULL};
  bool closed_{false};
};

}  // namespace xynthex

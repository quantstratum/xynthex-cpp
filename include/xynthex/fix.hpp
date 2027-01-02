// SPDX-License-Identifier: MIT

#pragma once

#include "xynthex/tls.hpp"
#include "xynthex/types.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xynthex {

inline constexpr char kFixSoh = '\x01';
inline constexpr std::string_view kFixBeginString = "FIX.4.4";
inline constexpr std::string_view kFixTargetCompId = "XYNTHEX";

/// Single FIX tag=value field.
struct FixField {
  uint32_t tag{0};
  std::string value;
};

/// FIX 4.4 message type discriminator.
enum class FixMsgKind : uint8_t {
  Unknown = 0,
  Heartbeat,              // 0
  TestRequest,            // 1
  ResendRequest,          // 2
  Reject,                 // 3
  SequenceReset,          // 4
  Logout,                 // 5
  Logon,                  // A
  ExecutionReport,        // 8
  OrderCancelReject,      // 9
  BusinessMessageReject,  // j
  SecurityList,           // y
  SecurityStatus,         // f
  OrderMassCancelReport,  // r
  AccountReportStatus,    // U2
  LiquidationReport,      // U3
};

[[nodiscard]] FixMsgKind fix_msg_kind(std::string_view msg_type) noexcept;

/// Decoded FIX 4.4 message preserving field order and repeating groups.
struct FixMessage {
  std::string msg_type;
  FixMsgKind kind{FixMsgKind::Unknown};
  uint64_t seq_num{0};
  std::vector<FixField> fields;

  [[nodiscard]] std::optional<std::string_view> get(uint32_t tag) const noexcept;
  [[nodiscard]] std::vector<std::string_view> get_all(uint32_t tag) const;
};

/// Typed server Logon (35=A) response fields.
struct FixLogonAck {
  uint32_t heartbeat_int{0};
  uint32_t cash_decimals{0};
  std::string xyz_quantum;
  FixMessage raw;
};

/// Typed ExecutionReport (35=8).
struct FixExecutionReport {
  std::string order_id;       // 37
  std::string cl_ord_id;      // 11
  std::string exec_id;        // 17
  std::string exec_type;      // 150
  std::string ord_status;     // 39
  std::string symbol;         // 55
  std::string security_id;    // 48
  std::string side;           // 54
  std::string cum_qty;        // 14
  std::string leaves_qty;     // 151
  std::string last_qty;       // 32
  std::string last_px;        // 31
  std::string price;          // 44
  std::string text;           // 58
  std::string oco_group;      // 20021
  FixMessage raw;
  std::optional<char> position_effect{};        // 77: 'O' or 'C'
  std::optional<PositionSide> position_side{};  // derived from side (54) + position_effect (77)
  std::optional<uint64_t> max_floor{};          // 111: iceberg display quantity
  std::optional<uint64_t> adl_lots{};           // 20010: AdlLots (lots deleveraged)
  std::optional<int64_t> adl_position{};        // 20011: AdlPosition (signed position after ADL)
  std::optional<std::string> adl_cash{};        // 20012: AdlCash (signed integer text, cash quanta)
  std::optional<bool> adl_at_mark{};            // 20013: AdlAtMark ('Y' = true, 'N' = false)
};

/// Typed OrderCancelReject (35=9).
struct FixOrderCancelReject {
  std::string order_id;         // 37
  std::string cl_ord_id;        // 11
  std::string orig_cl_ord_id;   // 41
  std::string ord_status;       // 39
  std::string cxl_rej_response; // 434
  std::string cxl_rej_reason;   // 102
  std::string text;             // 58
  FixMessage raw;
};

/// Typed BusinessMessageReject (35=j).
struct FixBusinessMessageReject {
  std::string ref_seq_num;     // 45
  std::string ref_msg_type;    // 372
  std::string reject_reason;   // 380
  std::string text;            // 58
  FixMessage raw;
};

/// Typed AccountReportStatus (35=U2).
struct FixAccountReportStatus {
  std::string req_id;    // 20003 (AccountReportReqID)
  std::string status;    // 20005 (AccountReportStatusType: "1" end, "0" gap)
  std::string through;   // 20002 (AccountSeq: through when 20005=1, oldest kept when 20005=0)
  std::string latest;    // 20007 (LatestAccountSeq)
  std::string text;      // 58
  FixMessage raw;
};

/// Typed LiquidationReport (35=U3).
struct FixLiquidationReport {
  std::string state;           // 20008 (LiquidationStatus: "0" started/ongoing, "1" ended)
  std::string outcome;         // 20009 (LiquidationOutcome: e.g. "Open", "Uncovered", or empty)
  std::string text;            // 58
  FixMessage raw;
  std::string account_seq{};   // 20002 (AccountSeq)
};

/// Typed OrderMassCancelReport (35=r).
struct FixMassCancelReport {
  std::string cl_ord_id;              // 11
  std::string order_id;               // 37 ("NONE")
  std::string request_type;           // 530 ("1" or "7")
  std::string response;               // 531 ("1"/"7" on success, "0" on reject)
  std::string reject_reason;          // 532 (on reject)
  std::string total_affected_orders;  // 533 (on success)
  std::string symbol;                 // 55
  std::string security_id;            // 48
  std::string security_id_source;     // 22
  std::string side;                   // 54
  std::string transact_time;          // 60
  std::string text;                   // 58
  std::string account_seq;            // 20002
  std::string account_report_req_id;  // 20003
  std::string owner_session;          // 20006
  FixMessage raw;
};

/// Parameters for NewOrderSingle (35=D).
struct FixNewOrderSingle {
  uint64_t cl_ord_id{0};
  std::string symbol{};                     // 55
  std::optional<uint32_t> security_id{};    // 48 (sets 22=8)
  Side side{Side::Buy};                     // 54
  uint64_t order_qty{0};                    // 38
  char ord_type{'2'};                       // 40: 1=Mkt, 2=Lmt, 3=Stop, 4=StopLmt, J=MarketIfTouched
  std::optional<std::string> price{};       // 44
  std::optional<std::string> stop_px{};     // 99
  std::optional<char> time_in_force{};      // 59: 1=GTC, 3=IOC, 4=FOK
  std::optional<std::string> exec_inst{};   // 18: "6" (PostOnly), "E" (ReduceOnly), "6 E" (both)
  std::optional<uint8_t> trigger_source{};  // 20019: 1=Last, 2=Mark, 3=Index
  std::optional<uint64_t> oco_group{};      // 20021: OCO group id (absent/0 for none)
  std::optional<std::string> account{};     // 1
  std::string transact_time{};              // 60 (auto-filled UTC if empty)
  std::optional<PositionSide> position_side{};  // 77: O/C derived from side + position_side
  std::optional<uint64_t> max_floor{};          // 111: MaxFloor (iceberg display qty; omitted if nullopt/0)
};

/// Parameters for OrderMassCancelRequest (35=q).
struct FixMassCancelRequest {
  uint64_t cl_ord_id{0};                  // 11
  char request_type{'7'};                 // 530: '1' = instrument, '7' = all
  std::string symbol{};                   // 55 (conditional on 530=1)
  std::optional<uint32_t> security_id{};  // 48 (sets 22=8; conditional on 530=1)
  std::optional<Side> side{};             // 54: optional '1'/'2'
  std::string transact_time{};            // 60 (auto-filled UTC if empty)
};

/// Parameters for OrderCancelRequest (35=F).
struct FixCancelOrder {
  uint64_t cl_ord_id{0};                  // 11
  uint64_t orig_cl_ord_id{0};             // 41
  Side side{Side::Buy};                   // 54
  std::optional<uint64_t> order_id{};     // 37
  std::optional<std::string> account{};   // 1
  std::string symbol{};                   // 55
  std::optional<uint32_t> security_id{};  // 48 (sets 22=8)
  std::optional<uint64_t> order_qty{};    // 38
  std::string transact_time{};            // 60 (auto-filled UTC if empty)
};

/// Parameters for OrderCancelReplaceRequest (35=G).
struct FixReplaceOrder {
  uint64_t cl_ord_id{0};                  // 11
  uint64_t orig_cl_ord_id{0};             // 41
  std::string symbol{};                   // 55
  std::optional<uint32_t> security_id{};  // 48 (sets 22=8)
  Side side{Side::Buy};                   // 54
  uint64_t order_qty{0};                  // 38
  std::string price{};                    // 44
  std::optional<uint64_t> order_id{};     // 37
  std::optional<std::string> account{};   // 1
  std::optional<char> time_in_force{};    // 59 (e.g. '1')
  std::string transact_time{};            // 60 (auto-filled UTC if empty)
  std::optional<uint64_t> max_floor{};    // 111: optional restatement of iceberg display qty
};

/// Format current UTC timestamp as FIX SendingTime/TransactTime (`YYYYMMDD-HH:MM:SS.sss`).
[[nodiscard]] std::string format_fix_utc_now();

/// Compute 3-digit FIX CheckSum (`sum(bytes) % 256`).
[[nodiscard]] std::string compute_fix_checksum(std::string_view data);

/// Encode a complete FIX 4.4 frame with `8=FIX.4.4`, `9=BodyLength`, standard header, body, `10=CheckSum`.
[[nodiscard]] std::string encode_fix_message(std::string_view msg_type, uint64_t seq_num,
                                             std::string_view sender_comp_id,
                                             std::string_view target_comp_id,
                                             std::string_view sending_time,
                                             std::span<const FixField> body_fields);

/// Decode and validate a single FIX 4.4 message (verifies BeginString, BodyLength, CheckSum).
[[nodiscard]] Result<FixMessage> decode_fix_message(std::string_view raw);

/// Typed decoders for Xynthex server application messages.
[[nodiscard]] Result<FixExecutionReport> parse_execution_report(const FixMessage& msg);
[[nodiscard]] Result<FixOrderCancelReject> parse_order_cancel_reject(const FixMessage& msg);
[[nodiscard]] Result<FixBusinessMessageReject> parse_business_message_reject(const FixMessage& msg);
[[nodiscard]] Result<FixAccountReportStatus> parse_account_report_status(const FixMessage& msg);
[[nodiscard]] Result<FixLiquidationReport> parse_liquidation_report(const FixMessage& msg);
[[nodiscard]] Result<FixMassCancelReport> parse_mass_cancel_report(const FixMessage& msg);

/// FIX 4.4 client over TLS (or injectable ByteStream).
class FixClient {
 public:
  /// Connect to a Xynthex FIX 4.4 TLS gateway (`xynthex.quantstratum.com:9878`).
  [[nodiscard]] static Result<FixClient> connect(std::string_view host, uint16_t port,
                                                 uint32_t account_id,
                                                 const TlsConfig& tls_config = {});

  /// Wrap an existing ByteStream (for unit tests).
  [[nodiscard]] static FixClient from_stream(std::unique_ptr<ByteStream> stream,
                                             uint32_t account_id);

  /// Send Logon (35=A) and await server Logon (35=A) response.
  [[nodiscard]] Result<FixLogonAck> logon(std::string_view token, uint32_t heartbeat_sec = 30,
                                          bool reset_seq_num = true,
                                          std::optional<bool> cancel_on_disconnect = std::nullopt);

  [[nodiscard]] Result<void> logout(std::string_view text = {});
  [[nodiscard]] Result<void> heartbeat(std::string_view test_req_id = {});
  [[nodiscard]] Result<void> test_request(std::string_view test_req_id);

  [[nodiscard]] Result<void> new_order_single(const FixNewOrderSingle& req);
  [[nodiscard]] Result<void> cancel_order(const FixCancelOrder& req);
  [[nodiscard]] Result<void> replace_order(const FixReplaceOrder& req);
  [[nodiscard]] Result<void> mass_cancel_request(const FixMassCancelRequest& req);
  [[nodiscard]] Result<void> security_list_request(
      std::string_view req_id, std::optional<char> subscription_request_type = std::nullopt);
  [[nodiscard]] Result<void> account_report_request(std::string_view req_id,
                                                    uint64_t from_account_seq);

  /// Send an arbitrary FIX 4.4 message, incrementing the outbound sequence number.
  [[nodiscard]] Result<void> send_message(std::string_view msg_type,
                                          std::span<const FixField> body_fields);

  /// Read and validate the next FIX 4.4 message from the stream.
  [[nodiscard]] Result<FixMessage> read_message();

  [[nodiscard]] uint64_t next_out_seq() const noexcept { return next_out_seq_; }
  [[nodiscard]] std::string_view sender_comp_id() const noexcept { return sender_comp_id_; }

  void close() noexcept;

 private:
  FixClient(std::unique_ptr<ByteStream> stream, uint32_t account_id);

  std::unique_ptr<ByteStream> stream_;
  uint32_t account_id_{0};
  std::string sender_comp_id_;
  uint64_t next_out_seq_{1};
  std::string rx_buffer_;
  bool closed_{false};
};

}  // namespace xynthex

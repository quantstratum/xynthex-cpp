// SPDX-License-Identifier: MIT

#include "xynthex/fix.hpp"

#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>

namespace xynthex {
namespace {

constexpr size_t kMaxFixMessageBytes = 4U * 1024U * 1024U;

void append_tag(std::string& out, uint32_t tag, std::string_view val) {
  out.append(std::to_string(tag));
  out.push_back('=');
  out.append(val);
  out.push_back(kFixSoh);
}

std::string get_or_empty(const FixMessage& msg, uint32_t tag) {
  auto v = msg.get(tag);
  return v ? std::string(*v) : std::string{};
}

}  // namespace

FixMsgKind fix_msg_kind(std::string_view msg_type) noexcept {
  if (msg_type == "0") return FixMsgKind::Heartbeat;
  if (msg_type == "1") return FixMsgKind::TestRequest;
  if (msg_type == "2") return FixMsgKind::ResendRequest;
  if (msg_type == "3") return FixMsgKind::Reject;
  if (msg_type == "4") return FixMsgKind::SequenceReset;
  if (msg_type == "5") return FixMsgKind::Logout;
  if (msg_type == "A") return FixMsgKind::Logon;
  if (msg_type == "8") return FixMsgKind::ExecutionReport;
  if (msg_type == "9") return FixMsgKind::OrderCancelReject;
  if (msg_type == "j") return FixMsgKind::BusinessMessageReject;
  if (msg_type == "y") return FixMsgKind::SecurityList;
  if (msg_type == "f") return FixMsgKind::SecurityStatus;
  if (msg_type == "r") return FixMsgKind::OrderMassCancelReport;
  if (msg_type == "U2") return FixMsgKind::AccountReportStatus;
  if (msg_type == "U3") return FixMsgKind::LiquidationReport;
  return FixMsgKind::Unknown;
}

std::optional<std::string_view> FixMessage::get(uint32_t tag) const noexcept {
  for (const auto& f : fields) {
    if (f.tag == tag) {
      return f.value;
    }
  }
  return std::nullopt;
}

std::vector<std::string_view> FixMessage::get_all(uint32_t tag) const {
  std::vector<std::string_view> out;
  for (const auto& f : fields) {
    if (f.tag == tag) {
      out.emplace_back(f.value);
    }
  }
  return out;
}

std::string format_fix_utc_now() {
  using namespace std::chrono;
  const auto now = system_clock::now();
  const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
  const std::time_t tt = system_clock::to_time_t(now);
  std::tm utc_tm{};
  (void)gmtime_r(&tt, &utc_tm);

  char buf[80];
  (void)std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d:%02d:%02d.%03d",
                      utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday, utc_tm.tm_hour,
                      utc_tm.tm_min, utc_tm.tm_sec, static_cast<int>(ms.count()));
  return std::string(buf);
}

std::string compute_fix_checksum(std::string_view data) {
  uint32_t sum = 0;
  for (unsigned char ch : data) {
    sum += ch;
  }
  char buf[4];
  (void)std::snprintf(buf, sizeof(buf), "%03u", sum & 0xFFU);
  return std::string(buf);
}

std::string encode_fix_message(std::string_view msg_type, uint64_t seq_num,
                               std::string_view sender_comp_id, std::string_view target_comp_id,
                               std::string_view sending_time,
                               std::span<const FixField> body_fields) {
  std::string body;
  body.reserve(128U + body_fields.size() * 16U);
  append_tag(body, 35U, msg_type);
  append_tag(body, 34U, std::to_string(seq_num));
  append_tag(body, 49U, sender_comp_id);
  append_tag(body, 52U, sending_time);
  append_tag(body, 56U, target_comp_id);
  for (const auto& f : body_fields) {
    append_tag(body, f.tag, f.value);
  }

  std::string frame;
  frame.reserve(body.size() + 32U);
  append_tag(frame, 8U, kFixBeginString);
  append_tag(frame, 9U, std::to_string(body.size()));
  frame.append(body);
  const std::string cksum = compute_fix_checksum(frame);
  append_tag(frame, 10U, cksum);
  return frame;
}

Result<FixMessage> decode_fix_message(std::string_view raw) {
  if (!raw.starts_with("8=FIX.4.4\x01")) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "invalid FIX BeginString"));
  }
  const size_t body_len_pos = 10U;
  if (raw.size() < body_len_pos + 10U || raw.substr(body_len_pos, 2U) != "9=") {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "missing FIX BodyLength tag 9"));
  }
  const size_t body_len_soh = raw.find(kFixSoh, body_len_pos);
  if (body_len_soh == std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::BufferTooShort, "incomplete FIX BodyLength"));
  }
  auto body_len = parse_u64(raw.substr(body_len_pos + 2U, body_len_soh - (body_len_pos + 2U)));
  if (!body_len || *body_len > kMaxFixMessageBytes) {
    return std::unexpected(Error::make(ErrorCode::FrameTooLarge, "invalid FIX BodyLength"));
  }

  const size_t body_start = body_len_soh + 1U;
  const size_t trailer_start = body_start + static_cast<size_t>(*body_len);
  const size_t expected_total = trailer_start + 7U;  // "10=XXX\x01"
  if (raw.size() != expected_total) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "FIX frame length mismatch"));
  }

  const std::string_view trailer = raw.substr(trailer_start, 7U);
  if (!trailer.starts_with("10=") || trailer[6] != kFixSoh) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "malformed FIX CheckSum trailer"));
  }

  const std::string expected_cksum = compute_fix_checksum(raw.substr(0, trailer_start));
  if (trailer.substr(3U, 3U) != expected_cksum) {
    return std::unexpected(Error::make(ErrorCode::ChecksumMismatch, "FIX checksum mismatch"));
  }

  FixMessage msg;
  size_t pos = 0;
  while (pos < raw.size()) {
    const size_t soh = raw.find(kFixSoh, pos);
    if (soh == std::string_view::npos) {
      return std::unexpected(Error::make(ErrorCode::ProtocolError, "missing SOH delimiter"));
    }
    const std::string_view token = raw.substr(pos, soh - pos);
    pos = soh + 1U;

    const size_t eq = token.find('=');
    if (eq == std::string_view::npos || eq == 0U) {
      return std::unexpected(Error::make(ErrorCode::ParseError, "malformed FIX tag=value pair"));
    }
    auto tag_u64 = parse_u64(token.substr(0, eq));
    if (!tag_u64 || *tag_u64 > 0xFFFFFFFFULL) {
      return std::unexpected(Error::make(ErrorCode::ParseError, "invalid FIX tag number"));
    }
    const auto tag = static_cast<uint32_t>(*tag_u64);
    const std::string_view val = token.substr(eq + 1U);
    if (tag == 35U) {
      msg.msg_type = std::string(val);
      msg.kind = fix_msg_kind(val);
    } else if (tag == 34U) {
      auto seq = parse_u64(val);
      if (!seq) {
        return std::unexpected(Error::make(ErrorCode::ParseError, "invalid FIX MsgSeqNum"));
      }
      msg.seq_num = *seq;
    }
    msg.fields.push_back(FixField{tag, std::string(val)});
  }

  if (msg.msg_type.empty()) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "FIX message missing MsgType 35"));
  }
  return msg;
}

Result<FixExecutionReport> parse_execution_report(const FixMessage& msg) {
  if (msg.kind != FixMsgKind::ExecutionReport) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "expected ExecutionReport (8)"));
  }
  FixExecutionReport r;
  r.order_id = get_or_empty(msg, 37U);
  r.cl_ord_id = get_or_empty(msg, 11U);
  r.exec_id = get_or_empty(msg, 17U);
  r.exec_type = get_or_empty(msg, 150U);
  r.ord_status = get_or_empty(msg, 39U);
  r.symbol = get_or_empty(msg, 55U);
  r.security_id = get_or_empty(msg, 48U);
  r.side = get_or_empty(msg, 54U);
  r.cum_qty = get_or_empty(msg, 14U);
  r.leaves_qty = get_or_empty(msg, 151U);
  r.last_qty = get_or_empty(msg, 32U);
  r.last_px = get_or_empty(msg, 31U);
  r.price = get_or_empty(msg, 44U);
  r.text = get_or_empty(msg, 58U);
  r.oco_group = get_or_empty(msg, 20021U);
  if (auto pe = msg.get(77U); pe.has_value() && pe->size() == 1U) {
    r.position_effect = (*pe)[0];
    if (r.side == "1" || r.side == "2") {
      const Side s = (r.side == "1") ? Side::Buy : Side::Sell;
      if (auto ps = position_side_from_fix(s, *r.position_effect)) {
        r.position_side = *ps;
      }
    }
  }
  if (auto mf = msg.get(111U); mf.has_value() && !mf->empty()) {
    if (auto parsed = parse_u64(*mf)) {
      r.max_floor = *parsed;
    }
  }
  if (auto al = msg.get(20010U); al.has_value() && !al->empty()) {
    if (auto parsed = parse_u64(*al)) {
      r.adl_lots = *parsed;
    }
  }
  if (auto ap = msg.get(20011U); ap.has_value() && !ap->empty()) {
    if (auto parsed = parse_i64(*ap)) {
      r.adl_position = *parsed;
    }
  }
  if (auto ac = msg.get(20012U); ac.has_value() && !ac->empty()) {
    r.adl_cash = std::string(*ac);
  }
  if (auto am = msg.get(20013U); am.has_value()) {
    if (*am == "Y") {
      r.adl_at_mark = true;
    } else if (*am == "N") {
      r.adl_at_mark = false;
    }
  }
  r.raw = msg;
  return r;
}

Result<FixOrderCancelReject> parse_order_cancel_reject(const FixMessage& msg) {
  if (msg.kind != FixMsgKind::OrderCancelReject) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "expected OrderCancelReject (9)"));
  }
  FixOrderCancelReject r;
  r.order_id = get_or_empty(msg, 37U);
  r.cl_ord_id = get_or_empty(msg, 11U);
  r.orig_cl_ord_id = get_or_empty(msg, 41U);
  r.ord_status = get_or_empty(msg, 39U);
  r.cxl_rej_response = get_or_empty(msg, 434U);
  r.cxl_rej_reason = get_or_empty(msg, 102U);
  r.text = get_or_empty(msg, 58U);
  r.raw = msg;
  return r;
}

Result<FixBusinessMessageReject> parse_business_message_reject(const FixMessage& msg) {
  if (msg.kind != FixMsgKind::BusinessMessageReject) {
    return std::unexpected(
        Error::make(ErrorCode::ProtocolError, "expected BusinessMessageReject (j)"));
  }
  FixBusinessMessageReject r;
  r.ref_seq_num = get_or_empty(msg, 45U);
  r.ref_msg_type = get_or_empty(msg, 372U);
  r.reject_reason = get_or_empty(msg, 380U);
  r.text = get_or_empty(msg, 58U);
  r.raw = msg;
  return r;
}

Result<FixAccountReportStatus> parse_account_report_status(const FixMessage& msg) {
  if (msg.kind != FixMsgKind::AccountReportStatus) {
    return std::unexpected(
        Error::make(ErrorCode::ProtocolError, "expected AccountReportStatus (U2)"));
  }
  FixAccountReportStatus r;
  r.req_id = get_or_empty(msg, 20003U);
  r.status = get_or_empty(msg, 20005U);
  r.through = get_or_empty(msg, 20002U);
  r.latest = get_or_empty(msg, 20007U);
  r.text = get_or_empty(msg, 58U);
  r.raw = msg;
  return r;
}

Result<FixLiquidationReport> parse_liquidation_report(const FixMessage& msg) {
  if (msg.kind != FixMsgKind::LiquidationReport) {
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "expected LiquidationReport (U3)"));
  }
  FixLiquidationReport r;
  r.state = get_or_empty(msg, 20008U);
  r.outcome = get_or_empty(msg, 20009U);
  r.text = get_or_empty(msg, 58U);
  r.account_seq = get_or_empty(msg, 20002U);
  r.raw = msg;
  return r;
}

Result<FixMassCancelReport> parse_mass_cancel_report(const FixMessage& msg) {
  if (msg.kind != FixMsgKind::OrderMassCancelReport) {
    return std::unexpected(
        Error::make(ErrorCode::ProtocolError, "expected OrderMassCancelReport (r)"));
  }
  FixMassCancelReport r;
  r.cl_ord_id = get_or_empty(msg, 11U);
  r.order_id = get_or_empty(msg, 37U);
  r.request_type = get_or_empty(msg, 530U);
  r.response = get_or_empty(msg, 531U);
  r.reject_reason = get_or_empty(msg, 532U);
  r.total_affected_orders = get_or_empty(msg, 533U);
  r.symbol = get_or_empty(msg, 55U);
  r.security_id = get_or_empty(msg, 48U);
  r.security_id_source = get_or_empty(msg, 22U);
  r.side = get_or_empty(msg, 54U);
  r.transact_time = get_or_empty(msg, 60U);
  r.text = get_or_empty(msg, 58U);
  r.account_seq = get_or_empty(msg, 20002U);
  r.account_report_req_id = get_or_empty(msg, 20003U);
  r.owner_session = get_or_empty(msg, 20006U);
  r.raw = msg;
  return r;
}

FixClient::FixClient(std::unique_ptr<ByteStream> stream, uint32_t account_id)
    : stream_(std::move(stream)),
      account_id_(account_id),
      sender_comp_id_("ACC" + std::to_string(account_id)) {}

Result<FixClient> FixClient::connect(std::string_view host, uint16_t port, uint32_t account_id,
                                     const TlsConfig& tls_config) {
  auto tls = TlsStream::connect(host, port, tls_config);
  if (!tls) {
    return std::unexpected(tls.error());
  }
  return FixClient(std::unique_ptr<ByteStream>(std::move(*tls)), account_id);
}

FixClient FixClient::from_stream(std::unique_ptr<ByteStream> stream, uint32_t account_id) {
  return FixClient(std::move(stream), account_id);
}

Result<void> FixClient::send_message(std::string_view msg_type,
                                     std::span<const FixField> body_fields) {
  if (stream_ == nullptr || closed_) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "fix stream is closed"));
  }
  const std::string wire = encode_fix_message(msg_type, next_out_seq_, sender_comp_id_,
                                              kFixTargetCompId, format_fix_utc_now(), body_fields);
  auto wr = stream_->write_all(
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(wire.data()), wire.size()));
  if (!wr) {
    if (wr.error().code != ErrorCode::Timeout) {
      closed_ = true;
    }
    return std::unexpected(wr.error());
  }
  next_out_seq_ += 1ULL;
  return {};
}

Result<FixMessage> FixClient::read_message() {
  if (stream_ == nullptr || closed_) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "fix stream is closed"));
  }

  std::array<uint8_t, 4096U> buf{};
  for (;;) {
    // Attempt to locate a complete FIX frame in rx_buffer_.
    if (rx_buffer_.size() >= 18U) {
      if (!rx_buffer_.starts_with("8=FIX.4.4\x01")) {
        return std::unexpected(Error::make(ErrorCode::ProtocolError, "desynchronized FIX stream"));
      }
      const size_t soh2 = rx_buffer_.find(kFixSoh, 10U);
      if (soh2 != std::string::npos) {
        if (rx_buffer_.substr(10U, 2U) != "9=") {
          return std::unexpected(Error::make(ErrorCode::ProtocolError, "missing FIX tag 9"));
        }
        auto body_len = parse_u64(std::string_view(rx_buffer_).substr(12U, soh2 - 12U));
        if (!body_len || *body_len > kMaxFixMessageBytes) {
          return std::unexpected(Error::make(ErrorCode::FrameTooLarge, "invalid FIX BodyLength"));
        }
        const size_t total = (soh2 + 1U) + static_cast<size_t>(*body_len) + 7U;
        if (rx_buffer_.size() >= total) {
          const std::string frame = rx_buffer_.substr(0, total);
          rx_buffer_.erase(0, total);
          auto msg = decode_fix_message(frame);
          if (msg && msg->kind == FixMsgKind::Logout) {
            closed_ = true;
          }
          return msg;
        }
      }
    }

    auto n = stream_->read_some(buf);
    if (!n) {
      if (n.error().code != ErrorCode::Timeout) {
        closed_ = true;
      }
      return std::unexpected(n.error());
    }
    if (*n == 0U) {
      closed_ = true;
      return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "eof on FIX stream"));
    }
    rx_buffer_.append(reinterpret_cast<const char*>(buf.data()), *n);
    if (rx_buffer_.size() > kMaxFixMessageBytes * 2U) {
      return std::unexpected(Error::make(ErrorCode::FrameTooLarge, "FIX rx buffer overflow"));
    }
  }
}

Result<FixLogonAck> FixClient::logon(std::string_view token, uint32_t heartbeat_sec,
                                     bool reset_seq_num,
                                     std::optional<bool> cancel_on_disconnect) {
  if (heartbeat_sec < 1U || heartbeat_sec > 120U) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "FIX HeartBtInt must be in 1..120"));
  }
  if (reset_seq_num) {
    next_out_seq_ = 1ULL;
  }

  std::vector<FixField> fields;
  fields.push_back(FixField{98U, "0"});
  fields.push_back(FixField{108U, std::to_string(heartbeat_sec)});
  if (reset_seq_num) {
    fields.push_back(FixField{141U, "Y"});
  }
  fields.push_back(FixField{553U, std::to_string(account_id_)});
  fields.push_back(FixField{554U, std::string(token)});
  if (cancel_on_disconnect.has_value()) {
    fields.push_back(FixField{20001U, *cancel_on_disconnect ? "Y" : "N"});
  }

  auto wr = send_message("A", fields);
  if (!wr) {
    return std::unexpected(wr.error());
  }

  auto reply = read_message();
  if (!reply) {
    return std::unexpected(reply.error());
  }
  if (reply->kind == FixMsgKind::Logout) {
    return std::unexpected(Error::make(ErrorCode::AuthRejected, get_or_empty(*reply, 58U)));
  }
  if (reply->kind != FixMsgKind::Logon) {
    return std::unexpected(
        Error::make(ErrorCode::ProtocolError, "expected FIX Logon (A), got " + reply->msg_type));
  }

  FixLogonAck ack;
  if (auto hb = reply->get(108U)) {
    if (auto parsed = parse_u64(*hb)) {
      ack.heartbeat_int = static_cast<uint32_t>(*parsed);
    }
  }
  if (auto cd = reply->get(20017U)) {
    if (auto parsed = parse_u64(*cd)) {
      ack.cash_decimals = static_cast<uint32_t>(*parsed);
    }
  }
  ack.xyz_quantum = get_or_empty(*reply, 20018U);
  ack.raw = std::move(*reply);
  return ack;
}

Result<void> FixClient::logout(std::string_view text) {
  std::vector<FixField> fields;
  if (!text.empty()) {
    fields.push_back(FixField{58U, std::string(text)});
  }
  return send_message("5", fields);
}

Result<void> FixClient::heartbeat(std::string_view test_req_id) {
  std::vector<FixField> fields;
  if (!test_req_id.empty()) {
    fields.push_back(FixField{112U, std::string(test_req_id)});
  }
  return send_message("0", fields);
}

Result<void> FixClient::test_request(std::string_view test_req_id) {
  std::array<FixField, 1> fields = {FixField{112U, std::string(test_req_id)}};
  return send_message("1", fields);
}

Result<void> FixClient::new_order_single(const FixNewOrderSingle& req) {
  if (req.cl_ord_id == 0ULL) {
    return std::unexpected(Error::make(ErrorCode::InvalidArgument, "FIX ClOrdID must be >= 1"));
  }
  std::vector<FixField> fields;
  fields.push_back(FixField{11U, std::to_string(req.cl_ord_id)});
  if (req.account.has_value()) {
    fields.push_back(FixField{1U, *req.account});
  }
  if (!req.symbol.empty()) {
    fields.push_back(FixField{55U, req.symbol});
  }
  if (req.security_id.has_value()) {
    fields.push_back(FixField{48U, std::to_string(*req.security_id)});
    fields.push_back(FixField{22U, "8"});
  }
  fields.push_back(FixField{54U, std::string(1U, side_to_fix(req.side))});
  fields.push_back(
      FixField{60U, req.transact_time.empty() ? format_fix_utc_now() : req.transact_time});
  fields.push_back(FixField{38U, std::to_string(req.order_qty)});
  fields.push_back(FixField{40U, std::string(1U, req.ord_type)});
  if (req.price.has_value()) {
    fields.push_back(FixField{44U, *req.price});
  }
  if (req.stop_px.has_value()) {
    fields.push_back(FixField{99U, *req.stop_px});
  }
  if (req.time_in_force.has_value()) {
    fields.push_back(FixField{59U, std::string(1U, *req.time_in_force)});
  }
  if (req.exec_inst.has_value() && !req.exec_inst->empty()) {
    fields.push_back(FixField{18U, *req.exec_inst});
  }
  if (req.trigger_source.has_value()) {
    fields.push_back(FixField{20019U, std::to_string(*req.trigger_source)});
  }
  if (req.oco_group.has_value() && *req.oco_group != 0ULL) {
    fields.push_back(FixField{20021U, std::to_string(*req.oco_group)});
  }
  if (req.position_side.has_value()) {
    fields.push_back(
        FixField{77U, std::string(1U, position_effect_to_fix(req.side, *req.position_side))});
  }
  if (req.max_floor.has_value() && *req.max_floor != 0ULL) {
    fields.push_back(FixField{111U, std::to_string(*req.max_floor)});
  }
  return send_message("D", fields);
}

Result<void> FixClient::cancel_order(const FixCancelOrder& req) {
  std::vector<FixField> fields;
  fields.push_back(FixField{11U, std::to_string(req.cl_ord_id)});
  fields.push_back(FixField{41U, std::to_string(req.orig_cl_ord_id)});
  if (req.order_id.has_value()) {
    fields.push_back(FixField{37U, std::to_string(*req.order_id)});
  }
  if (req.account.has_value()) {
    fields.push_back(FixField{1U, *req.account});
  }
  if (!req.symbol.empty()) {
    fields.push_back(FixField{55U, req.symbol});
  }
  if (req.security_id.has_value()) {
    fields.push_back(FixField{48U, std::to_string(*req.security_id)});
    fields.push_back(FixField{22U, "8"});
  }
  fields.push_back(FixField{54U, std::string(1U, side_to_fix(req.side))});
  fields.push_back(
      FixField{60U, req.transact_time.empty() ? format_fix_utc_now() : req.transact_time});
  if (req.order_qty.has_value()) {
    fields.push_back(FixField{38U, std::to_string(*req.order_qty)});
  }
  return send_message("F", fields);
}

Result<void> FixClient::replace_order(const FixReplaceOrder& req) {
  std::vector<FixField> fields;
  fields.push_back(FixField{11U, std::to_string(req.cl_ord_id)});
  fields.push_back(FixField{41U, std::to_string(req.orig_cl_ord_id)});
  if (req.order_id.has_value()) {
    fields.push_back(FixField{37U, std::to_string(*req.order_id)});
  }
  if (req.account.has_value()) {
    fields.push_back(FixField{1U, *req.account});
  }
  if (!req.symbol.empty()) {
    fields.push_back(FixField{55U, req.symbol});
  }
  if (req.security_id.has_value()) {
    fields.push_back(FixField{48U, std::to_string(*req.security_id)});
    fields.push_back(FixField{22U, "8"});
  }
  fields.push_back(FixField{54U, std::string(1U, side_to_fix(req.side))});
  fields.push_back(
      FixField{60U, req.transact_time.empty() ? format_fix_utc_now() : req.transact_time});
  fields.push_back(FixField{38U, std::to_string(req.order_qty)});
  fields.push_back(FixField{40U, "2"});
  fields.push_back(FixField{44U, req.price});
  if (req.time_in_force.has_value()) {
    fields.push_back(FixField{59U, std::string(1U, *req.time_in_force)});
  }
  if (req.max_floor.has_value() && *req.max_floor != 0ULL) {
    fields.push_back(FixField{111U, std::to_string(*req.max_floor)});
  }
  return send_message("G", fields);
}

Result<void> FixClient::mass_cancel_request(const FixMassCancelRequest& req) {
  if (req.cl_ord_id == 0ULL) {
    return std::unexpected(Error::make(ErrorCode::InvalidArgument, "FIX ClOrdID must be >= 1"));
  }
  if (req.request_type != '1' && req.request_type != '7') {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "FIX MassCancelRequestType must be '1' or '7'"));
  }
  if (req.request_type == '1' && req.symbol.empty() && !req.security_id.has_value()) {
    return std::unexpected(Error::make(
        ErrorCode::InvalidArgument, "FIX instrument mass cancel requires symbol or security_id"));
  }
  std::vector<FixField> fields;
  fields.push_back(FixField{11U, std::to_string(req.cl_ord_id)});
  fields.push_back(FixField{530U, std::string(1U, req.request_type)});
  if (!req.symbol.empty()) {
    fields.push_back(FixField{55U, req.symbol});
  }
  if (req.security_id.has_value()) {
    fields.push_back(FixField{48U, std::to_string(*req.security_id)});
    fields.push_back(FixField{22U, "8"});
  }
  if (req.side.has_value()) {
    fields.push_back(FixField{54U, std::string(1U, side_to_fix(*req.side))});
  }
  fields.push_back(
      FixField{60U, req.transact_time.empty() ? format_fix_utc_now() : req.transact_time});
  return send_message("q", fields);
}

Result<void> FixClient::security_list_request(std::string_view req_id,
                                              std::optional<char> subscription_request_type) {
  std::vector<FixField> fields;
  fields.push_back(FixField{320U, std::string(req_id)});
  fields.push_back(FixField{559U, "4"});
  if (subscription_request_type.has_value()) {
    fields.push_back(FixField{263U, std::string(1U, *subscription_request_type)});
  }
  return send_message("x", fields);
}

Result<void> FixClient::account_report_request(std::string_view req_id, uint64_t from_account_seq) {
  std::array<FixField, 2> fields = {
      FixField{20003U, std::string(req_id)},
      FixField{20004U, std::to_string(from_account_seq)},
  };
  return send_message("U1", fields);
}

void FixClient::close() noexcept {
  closed_ = true;
  if (stream_ != nullptr) {
    stream_->close();
    stream_.reset();
  }
}

}  // namespace xynthex

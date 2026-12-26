// SPDX-License-Identifier: MIT

#include "xynthex/ws.hpp"

#include "xynthex/rest.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <string>

namespace xynthex {
namespace {

constexpr std::string_view kWsGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

std::string base64_encode(std::span<const uint8_t> data) {
  const size_t out_len = 4U * ((data.size() + 2U) / 3U);
  std::string out(out_len + 1U, '\0');
  const int written =
      EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()), data.data(),
                      static_cast<int>(data.size()));
  if (written < 0) {
    return {};
  }
  out.resize(static_cast<size_t>(written));
  return out;
}

std::array<uint8_t, 4> random_mask_key() {
  std::array<uint8_t, 4> key{0x12, 0x34, 0x56, 0x78};
  (void)RAND_bytes(key.data(), static_cast<int>(key.size()));
  return key;
}

std::string to_lower_ascii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (char ch : sv) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

}  // namespace

std::string compute_ws_accept_key(std::string_view client_key) {
  std::string input;
  input.reserve(client_key.size() + kWsGuid.size());
  input.append(client_key);
  input.append(kWsGuid);

  std::array<uint8_t, SHA_DIGEST_LENGTH> digest{};
  SHA1(reinterpret_cast<const unsigned char*>(input.data()), input.size(), digest.data());
  return base64_encode(digest);
}

std::vector<uint8_t> encode_ws_frame(WsOpcode opcode, std::span<const uint8_t> payload, bool mask,
                                     std::array<uint8_t, 4> mask_key) {
  std::vector<uint8_t> out;
  out.reserve(payload.size() + 14U);

  const uint8_t b0 = static_cast<uint8_t>(0x80U | (static_cast<uint8_t>(opcode) & 0x0FU));
  out.push_back(b0);

  const uint8_t mask_bit = mask ? 0x80U : 0x00U;
  if (payload.size() <= 125U) {
    out.push_back(static_cast<uint8_t>(mask_bit | payload.size()));
  } else if (payload.size() <= 65535U) {
    out.push_back(static_cast<uint8_t>(mask_bit | 126U));
    out.push_back(static_cast<uint8_t>((payload.size() >> 8U) & 0xFFU));
    out.push_back(static_cast<uint8_t>(payload.size() & 0xFFU));
  } else {
    out.push_back(static_cast<uint8_t>(mask_bit | 127U));
    const uint64_t len = static_cast<uint64_t>(payload.size());
    for (int shift = 56; shift >= 0; shift -= 8) {
      out.push_back(static_cast<uint8_t>((len >> static_cast<unsigned>(shift)) & 0xFFU));
    }
  }

  if (mask) {
    out.insert(out.end(), mask_key.begin(), mask_key.end());
    for (size_t i = 0; i < payload.size(); ++i) {
      out.push_back(static_cast<uint8_t>(payload[i] ^ mask_key[i & 3U]));
    }
  } else {
    out.insert(out.end(), payload.begin(), payload.end());
  }

  return out;
}

Result<WsFrame> read_ws_frame(ByteStream& stream, size_t max_payload) {
  std::array<uint8_t, 2> hdr{};
  auto ok = stream.read_exact(hdr);
  if (!ok) {
    return std::unexpected(ok.error());
  }

  WsFrame frame;
  frame.fin = (hdr[0] & 0x80U) != 0U;
  frame.opcode = static_cast<WsOpcode>(hdr[0] & 0x0FU);
  const bool masked = (hdr[1] & 0x80U) != 0U;
  uint64_t payload_len = static_cast<uint64_t>(hdr[1] & 0x7FU);

  if (payload_len == 126U) {
    std::array<uint8_t, 2> ext{};
    auto r = stream.read_exact(ext);
    if (!r) {
      return std::unexpected(r.error());
    }
    payload_len = (static_cast<uint64_t>(ext[0]) << 8U) | static_cast<uint64_t>(ext[1]);
  } else if (payload_len == 127U) {
    std::array<uint8_t, 8> ext{};
    auto r = stream.read_exact(ext);
    if (!r) {
      return std::unexpected(r.error());
    }
    payload_len = 0;
    for (uint8_t b : ext) {
      payload_len = (payload_len << 8U) | static_cast<uint64_t>(b);
    }
  }

  if (payload_len > max_payload) {
    return std::unexpected(
        Error::make(ErrorCode::FrameTooLarge, "websocket frame payload exceeds limit"));
  }

  std::array<uint8_t, 4> mask_key{};
  if (masked) {
    auto r = stream.read_exact(mask_key);
    if (!r) {
      return std::unexpected(r.error());
    }
  }

  frame.payload.resize(static_cast<size_t>(payload_len));
  if (payload_len > 0U) {
    auto r = stream.read_exact(frame.payload);
    if (!r) {
      return std::unexpected(r.error());
    }
    if (masked) {
      for (size_t i = 0; i < frame.payload.size(); ++i) {
        frame.payload[i] = static_cast<uint8_t>(frame.payload[i] ^ mask_key[i & 3U]);
      }
    }
  }

  return frame;
}

WsServerFrameKind ws_server_frame_kind(std::string_view type_name) noexcept {
  if (type_name == "welcome") return WsServerFrameKind::Welcome;
  if (type_name == "error") return WsServerFrameKind::Error;
  if (type_name == "subscribed") return WsServerFrameKind::Subscribed;
  if (type_name == "definitionsEnd") return WsServerFrameKind::DefinitionsEnd;
  if (type_name == "instrumentDefinition") return WsServerFrameKind::InstrumentDefinition;
  if (type_name == "instrumentStatus") return WsServerFrameKind::InstrumentStatus;
  if (type_name == "bookSnapshot") return WsServerFrameKind::BookSnapshot;
  if (type_name == "bookDelta") return WsServerFrameKind::BookDelta;
  if (type_name == "trade") return WsServerFrameKind::Trade;
  if (type_name == "mark") return WsServerFrameKind::Mark;
  if (type_name == "fundingRate") return WsServerFrameKind::FundingRate;
  if (type_name == "indexValue") return WsServerFrameKind::IndexValue;
  if (type_name == "optionForward") return WsServerFrameKind::OptionForward;
  if (type_name == "fixing") return WsServerFrameKind::Fixing;
  if (type_name == "settlement") return WsServerFrameKind::Settlement;
  if (type_name == "refSnapshot") return WsServerFrameKind::RefSnapshot;
  if (type_name == "releaseEnd") return WsServerFrameKind::ReleaseEnd;
  if (type_name == "heartbeat") return WsServerFrameKind::Heartbeat;
  if (type_name == "runStatus") return WsServerFrameKind::RunStatus;
  if (type_name == "runEnded") return WsServerFrameKind::RunEnded;
  if (type_name == "sessionInfo") return WsServerFrameKind::SessionInfo;
  if (type_name == "orderAccepted") return WsServerFrameKind::OrderAccepted;
  if (type_name == "orderRejected") return WsServerFrameKind::OrderRejected;
  if (type_name == "fill") return WsServerFrameKind::Fill;
  if (type_name == "orderDone") return WsServerFrameKind::OrderDone;
  if (type_name == "orderReplaced") return WsServerFrameKind::OrderReplaced;
  if (type_name == "replaceRejected") return WsServerFrameKind::ReplaceRejected;
  if (type_name == "cancelRejected") return WsServerFrameKind::CancelRejected;
  if (type_name == "edgeReject") return WsServerFrameKind::EdgeReject;
  if (type_name == "replayGap") return WsServerFrameKind::ReplayGap;
  if (type_name == "replayComplete") return WsServerFrameKind::ReplayComplete;
  if (type_name == "sessionClosed") return WsServerFrameKind::SessionClosed;
  if (type_name == "triggerAccepted") return WsServerFrameKind::TriggerAccepted;
  if (type_name == "triggerRejected") return WsServerFrameKind::TriggerRejected;
  if (type_name == "triggerFired") return WsServerFrameKind::TriggerFired;
  if (type_name == "triggerCancelled") return WsServerFrameKind::TriggerCancelled;
  if (type_name == "triggerDeferred") return WsServerFrameKind::TriggerDeferred;
  if (type_name == "adlClose") return WsServerFrameKind::AdlClose;
  if (type_name == "liquidationStatus") return WsServerFrameKind::LiquidationStatus;
  if (type_name == "accountSnapshot") return WsServerFrameKind::AccountSnapshot;
  if (type_name == "openOrder") return WsServerFrameKind::OpenOrder;
  if (type_name == "openTrigger") return WsServerFrameKind::OpenTrigger;
  if (type_name == "position") return WsServerFrameKind::Position;
  if (type_name == "settled") return WsServerFrameKind::Settled;
  if (type_name == "collateral") return WsServerFrameKind::Collateral;
  if (type_name == "massCancelReport") return WsServerFrameKind::MassCancelReport;
  if (type_name == "massCancelRejected") return WsServerFrameKind::MassCancelRejected;
  return WsServerFrameKind::Unknown;
}

WsClient::WsClient(std::unique_ptr<ByteStream> stream) noexcept : stream_(std::move(stream)) {}

Result<WsClient> WsClient::connect(std::string_view host, uint16_t port, std::string_view path,
                                   const TlsConfig& tls_config) {
  auto tls = TlsStream::connect(host, port, tls_config);
  if (!tls) {
    return std::unexpected(tls.error());
  }
  return upgrade(std::unique_ptr<ByteStream>(std::move(*tls)), host, path);
}

Result<WsClient> WsClient::upgrade(std::unique_ptr<ByteStream> stream, std::string_view host,
                                   std::string_view path) {
  if (stream == nullptr) {
    return std::unexpected(Error::make(ErrorCode::InvalidArgument, "null stream for ws upgrade"));
  }

  std::array<uint8_t, 16> nonce{};
  if (RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) != 1) {
    return std::unexpected(Error::make(ErrorCode::TlsError, "RAND_bytes failed for ws key"));
  }
  const std::string key = base64_encode(nonce);
  const std::string expected_accept = compute_ws_accept_key(key);

  std::string req;
  req.reserve(256U);
  req.append("GET ");
  req.append(path);
  req.append(" HTTP/1.1\r\nHost: ");
  req.append(host);
  req.append("\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: ");
  req.append(key);
  req.append("\r\nSec-WebSocket-Version: 13\r\n\r\n");

  auto wr = stream->write_all(
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(req.data()), req.size()));
  if (!wr) {
    return std::unexpected(wr.error());
  }

  // Read response headers directly (HTTP 101 has no body).
  std::string raw;
  raw.reserve(1024U);
  std::array<uint8_t, 1> byte{};
  while (raw.find("\r\n\r\n") == std::string::npos) {
    auto r = stream->read_exact(byte);
    if (!r) {
      return std::unexpected(r.error());
    }
    raw.push_back(static_cast<char>(byte[0]));
    if (raw.size() > 16384U) {
      return std::unexpected(
          Error::make(ErrorCode::FrameTooLarge, "ws handshake response headers too large"));
    }
  }

  const size_t first_crlf = raw.find("\r\n");
  const std::string_view status_line(raw.data(), first_crlf);
  if (status_line.find(" 101 ") == std::string_view::npos && !status_line.ends_with(" 101")) {
    return std::unexpected(
        Error::make(ErrorCode::ProtocolError, "websocket upgrade rejected (expected 101)"));
  }

  bool accept_ok = false;
  size_t pos = first_crlf + 2U;
  while (pos < raw.size()) {
    const size_t next = raw.find("\r\n", pos);
    if (next == std::string::npos || next == pos) {
      break;
    }
    const std::string_view line(raw.data() + pos, next - pos);
    pos = next + 2U;
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) {
      continue;
    }
    const std::string name = to_lower_ascii(line.substr(0, colon));
    std::string_view val = line.substr(colon + 1U);
    while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) {
      val.remove_prefix(1);
    }
    if (name == "sec-websocket-accept" && val == expected_accept) {
      accept_ok = true;
    }
  }

  if (!accept_ok) {
    return std::unexpected(
        Error::make(ErrorCode::ProtocolError, "sec-websocket-accept mismatch in handshake"));
  }

  return WsClient(std::move(stream));
}

WsClient WsClient::from_stream(std::unique_ptr<ByteStream> stream) {
  return WsClient(std::move(stream));
}

Result<void> WsClient::send_json(const nlohmann::json& msg) {
  if (stream_ == nullptr) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "websocket stream is closed"));
  }
  const std::string serialized = msg.dump();
  if (serialized.size() > kMaxClientFrameBytes) {
    return std::unexpected(
        Error::make(ErrorCode::FrameTooLarge, "client ws json frame exceeds 64 KiB limit"));
  }
  const auto frame = encode_ws_frame(
      WsOpcode::Text,
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(serialized.data()),
                               serialized.size()),
      true, random_mask_key());
  return stream_->write_all(frame);
}

Result<WsServerFrame> WsClient::read_server_frame() {
  if (stream_ == nullptr) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "websocket stream is closed"));
  }

  std::string assembled;
  for (;;) {
    auto frame = read_ws_frame(*stream_);
    if (!frame) {
      return std::unexpected(frame.error());
    }
    if (frame->opcode == WsOpcode::Ping) {
      const auto pong = encode_ws_frame(WsOpcode::Pong, frame->payload, true, random_mask_key());
      auto wr = stream_->write_all(pong);
      if (!wr) {
        return std::unexpected(wr.error());
      }
      continue;
    }
    if (frame->opcode == WsOpcode::Pong) {
      continue;
    }
    if (frame->opcode == WsOpcode::Close) {
      return std::unexpected(
          Error::make(ErrorCode::ConnectionClosed, "server sent websocket close frame"));
    }
    if (frame->opcode == WsOpcode::Text || frame->opcode == WsOpcode::Continuation) {
      assembled.append(reinterpret_cast<const char*>(frame->payload.data()), frame->payload.size());
      if (frame->fin) {
        break;
      }
      continue;
    }
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "unexpected websocket opcode"));
  }

  try {
    nlohmann::json parsed = nlohmann::json::parse(assembled);
    if (!parsed.is_object() || !parsed.contains("type") || !parsed["type"].is_string()) {
      return std::unexpected(
          Error::make(ErrorCode::ParseError, "server ws json frame missing string type"));
    }
    WsServerFrame out;
    out.type = parsed["type"].get<std::string>();
    out.kind = ws_server_frame_kind(out.type);
    out.payload = std::move(parsed);
    return out;
  } catch (const std::exception& ex) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, std::string("ws json parse error: ") + ex.what()));
  }
}

Result<WsServerFrame> WsClient::hello(std::string_view token) {
  const nlohmann::json req = {
      {"type", "hello"},
      {"protocol", 1},
      {"token", token},
  };
  auto wr = send_json(req);
  if (!wr) {
    return std::unexpected(wr.error());
  }
  auto resp = read_server_frame();
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->kind == WsServerFrameKind::Error) {
    std::string reason = "ws hello rejected";
    if (resp->payload.contains("reason") && resp->payload["reason"].is_string()) {
      reason = resp->payload["reason"].get<std::string>();
    }
    return std::unexpected(Error::make(ErrorCode::AuthRejected, std::move(reason)));
  }
  if (resp->kind != WsServerFrameKind::Welcome) {
    return std::unexpected(
        Error::make(ErrorCode::ProtocolError, "expected welcome frame, got " + resp->type));
  }
  return resp;
}

Result<void> WsClient::subscribe(uint32_t id, SubScope scope,
                                 std::span<const uint32_t> instruments) {
  nlohmann::json req = {
      {"type", "subscribe"},
      {"id", id},
      {"scope", sub_scope_to_ws(scope)},
  };
  if (scope == SubScope::Instruments) {
    req["instruments"] = std::vector<uint32_t>(instruments.begin(), instruments.end());
  }
  return send_json(req);
}

Result<void> WsClient::unsubscribe(uint32_t id, SubScope scope,
                                   std::span<const uint32_t> instruments) {
  nlohmann::json req = {
      {"type", "unsubscribe"},
      {"id", id},
      {"scope", sub_scope_to_ws(scope)},
  };
  if (scope == SubScope::Instruments) {
    req["instruments"] = std::vector<uint32_t>(instruments.begin(), instruments.end());
  }
  return send_json(req);
}

Result<void> WsClient::open_session(uint32_t id, CancelOnDisconnect cod, bool takeover) {
  nlohmann::json req = {
      {"type", "openSession"},
      {"id", id},
      {"cod", cod_to_ws(cod)},
  };
  if (takeover) {
    req["takeover"] = true;
  }
  return send_json(req);
}

Result<void> WsClient::close_session() {
  return send_json(nlohmann::json{{"type", "closeSession"}});
}

Result<void> WsClient::new_order(const WsNewOrder& req) {
  nlohmann::json msg = {
      {"type", "newOrder"},
      {"reqId", std::to_string(req.req_id)},
      {"clOrdId", std::to_string(req.cl_ord_id)},
      {"instrument", req.instrument},
      {"side", side_to_ws(req.side)},
      {"qty", std::to_string(req.qty)},
      {"ordType", ord_type_to_ws(req.ord_type)},
      {"price", req.price.to_string()},
      {"tif", tif_to_ws(req.tif)},
  };
  if (req.post_only) {
    msg["postOnly"] = true;
  }
  if (req.reduce_only) {
    msg["reduceOnly"] = true;
  }
  return send_json(msg);
}

Result<void> WsClient::cancel_order(const WsCancelOrder& req) {
  const nlohmann::json msg = {
      {"type", "cancelOrder"},
      {"reqId", std::to_string(req.req_id)},
      {"by", cancel_by_to_ws(req.by)},
      {"orderId", std::to_string(req.order_id)},
      {"clOrdId", std::to_string(req.cl_ord_id)},
  };
  return send_json(msg);
}

Result<void> WsClient::replace_order(const WsReplaceOrder& req) {
  const nlohmann::json msg = {
      {"type", "replaceOrder"},
      {"reqId", std::to_string(req.req_id)},
      {"by", cancel_by_to_ws(req.by)},
      {"orderId", std::to_string(req.order_id)},
      {"clOrdId", std::to_string(req.cl_ord_id)},
      {"price", req.price.to_string()},
      {"qty", std::to_string(req.qty)},
  };
  return send_json(msg);
}

Result<void> WsClient::report_replay_request(uint64_t req_id, uint64_t from) {
  const nlohmann::json msg = {
      {"type", "reportReplayRequest"},
      {"reqId", std::to_string(req_id)},
      {"from", std::to_string(from)},
  };
  return send_json(msg);
}

Result<void> WsClient::place_trigger(const WsPlaceTrigger& req) {
  TimeInForce effective_tif = req.tif;
  if (req.ord_type == OrdType::Limit && effective_tif == TimeInForce::None) {
    effective_tif = TimeInForce::Gtc;
  }
  const nlohmann::json msg = {
      {"type", "placeTrigger"},
      {"reqId", std::to_string(req.req_id)},
      {"clOrdId", std::to_string(req.cl_ord_id)},
      {"instrument", req.instrument},
      {"side", side_to_ws(req.side)},
      {"qty", std::to_string(req.qty)},
      {"source", trigger_source_to_ws(req.source)},
      {"op", trigger_op_to_ws(req.op)},
      {"level", req.level.to_string()},
      {"ordType", ord_type_to_ws(req.ord_type)},
      {"price", req.price.to_string()},
      {"tif", tif_to_ws(effective_tif)},
      {"reduceOnly", req.reduce_only},
      {"oco", std::to_string(req.oco)},
  };
  return send_json(msg);
}

Result<void> WsClient::cancel_trigger(uint64_t req_id, uint64_t cl_ord_id) {
  const nlohmann::json msg = {
      {"type", "cancelTrigger"},
      {"reqId", std::to_string(req_id)},
      {"clOrdId", std::to_string(cl_ord_id)},
  };
  return send_json(msg);
}

Result<void> WsClient::mass_cancel(uint64_t req_id, std::optional<uint32_t> instrument,
                                   std::optional<Side> side, bool triggers) {
  nlohmann::json msg = {
      {"type", "massCancel"},
      {"reqId", std::to_string(req_id)},
  };
  if (instrument.has_value()) {
    msg["instrument"] = *instrument;
  }
  if (side.has_value()) {
    msg["side"] = side_to_ws(*side);
  }
  if (triggers) {
    msg["triggers"] = true;
  }
  return send_json(msg);
}

void WsClient::close() noexcept {
  if (stream_ != nullptr) {
    const auto close_frame = encode_ws_frame(WsOpcode::Close, {}, true, random_mask_key());
    (void)stream_->write_all(close_frame);
    stream_->close();
    stream_.reset();
  }
}

}  // namespace xynthex

// SPDX-License-Identifier: MIT

#include "xynthex/ws.hpp"

#include "xynthex/rest.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <poll.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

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

Result<void> fill_ws_rx_buffer(ByteStream& stream, std::vector<uint8_t>& rx_buf, size_t needed) {
  std::array<uint8_t, 4096U> tmp{};
  while (rx_buf.size() < needed) {
    const size_t remaining = needed - rx_buf.size();
    const size_t want = std::min(remaining, tmp.size());
    auto n = stream.read_some(std::span<uint8_t>(tmp.data(), want));
    if (!n) {
      return std::unexpected(n.error());
    }
    if (*n == 0U) {
      return std::unexpected(
          Error::make(ErrorCode::ConnectionClosed, "unexpected eof while reading websocket stream"));
    }
    rx_buf.insert(rx_buf.end(), tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(*n));
  }
  return {};
}

Result<WsFrame> read_ws_frame_buffered(ByteStream& stream, std::vector<uint8_t>& rx_buf,
                                       size_t max_payload = 4U * 1024U * 1024U) {
  if (auto ok = fill_ws_rx_buffer(stream, rx_buf, 2U); !ok) {
    return std::unexpected(ok.error());
  }

  const uint8_t b0 = rx_buf[0];
  const uint8_t b1 = rx_buf[1];
  const bool fin = (b0 & 0x80U) != 0U;
  const auto opcode = static_cast<WsOpcode>(b0 & 0x0FU);
  const bool masked = (b1 & 0x80U) != 0U;
  uint64_t payload_len = static_cast<uint64_t>(b1 & 0x7FU);
  size_t header_len = 2U;

  if (payload_len == 126U) {
    header_len += 2U;
    if (auto ok = fill_ws_rx_buffer(stream, rx_buf, header_len); !ok) {
      return std::unexpected(ok.error());
    }
    payload_len = (static_cast<uint64_t>(rx_buf[2]) << 8U) | static_cast<uint64_t>(rx_buf[3]);
  } else if (payload_len == 127U) {
    header_len += 8U;
    if (auto ok = fill_ws_rx_buffer(stream, rx_buf, header_len); !ok) {
      return std::unexpected(ok.error());
    }
    payload_len = 0U;
    for (size_t i = 0U; i < 8U; ++i) {
      payload_len = (payload_len << 8U) | static_cast<uint64_t>(rx_buf[2U + i]);
    }
  }

  if (payload_len > max_payload) {
    return std::unexpected(
        Error::make(ErrorCode::FrameTooLarge, "websocket frame payload exceeds limit"));
  }

  const size_t mask_offset = header_len;
  if (masked) {
    header_len += 4U;
  }
  const size_t total_len = header_len + static_cast<size_t>(payload_len);
  if (auto ok = fill_ws_rx_buffer(stream, rx_buf, total_len); !ok) {
    return std::unexpected(ok.error());
  }

  WsFrame frame;
  frame.fin = fin;
  frame.opcode = opcode;
  frame.payload.assign(rx_buf.begin() + static_cast<std::ptrdiff_t>(header_len),
                       rx_buf.begin() + static_cast<std::ptrdiff_t>(total_len));
  if (masked) {
    std::array<uint8_t, 4> mask_key = {rx_buf[mask_offset], rx_buf[mask_offset + 1U],
                                       rx_buf[mask_offset + 2U], rx_buf[mask_offset + 3U]};
    for (size_t i = 0U; i < frame.payload.size(); ++i) {
      frame.payload[i] = static_cast<uint8_t>(frame.payload[i] ^ mask_key[i & 3U]);
    }
  }

  rx_buf.erase(rx_buf.begin(), rx_buf.begin() + static_cast<std::ptrdiff_t>(total_len));
  return frame;
}

std::optional<std::string> extract_optional_id(const nlohmann::json& obj, const char* key) {
  auto it = obj.find(key);
  if (it == obj.end() || it->is_null()) {
    return std::nullopt;
  }
  if (it->is_string()) {
    return it->get<std::string>();
  }
  if (it->is_number_unsigned()) {
    return std::to_string(it->get<uint64_t>());
  }
  if (it->is_number_integer()) {
    return std::to_string(it->get<int64_t>());
  }
  return std::nullopt;
}

std::optional<WsCloseInfo> parse_ws_close_payload(std::span<const uint8_t> payload) {
  if (payload.size() < 2U) {
    return std::nullopt;
  }
  WsCloseInfo info{};
  info.code = static_cast<uint16_t>((static_cast<uint16_t>(payload[0]) << 8U) |
                                    static_cast<uint16_t>(payload[1]));
  if (payload.size() > 2U) {
    info.reason.assign(reinterpret_cast<const char*>(payload.data() + 2U), payload.size() - 2U);
  }
  return info;
}

std::string format_ws_close_error_message(const std::optional<WsCloseInfo>& info) {
  if (!info.has_value()) {
    return "server sent websocket close frame";
  }
  if (info->reason.empty()) {
    return "server sent websocket close frame (" + std::to_string(info->code) + ")";
  }
  return "server sent websocket close frame (" + std::to_string(info->code) + ": " + info->reason +
         ")";
}

Result<WsCollateral> parse_ws_collateral(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "collateral must be a json object"));
  }
  auto totals = parse_collateral_totals(j);
  if (!totals) {
    return std::unexpected(totals.error());
  }
  WsCollateral col{};
  col.totals = std::move(*totals);
  if (const auto it = j.find("positions"); it != j.end() && it->is_array()) {
    col.positions.reserve(it->size());
    for (const auto& elem : *it) {
      auto pv = parse_position_view(elem);
      if (!pv) {
        return std::unexpected(pv.error());
      }
      col.positions.push_back(std::move(*pv));
    }
  }
  if (const auto it = j.find("greeks"); it != j.end() && it->is_array()) {
    col.greeks.reserve(it->size());
    for (const auto& elem : *it) {
      auto ug = parse_underlying_greeks(elem);
      if (!ug) {
        return std::unexpected(ug.error());
      }
      col.greeks.push_back(std::move(*ug));
    }
  }
  return col;
}

Result<std::optional<uint64_t>> ws_opt_u64(const nlohmann::json& obj, const char* key) {
  const auto it = obj.find(key);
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
      Error::make(ErrorCode::ParseError, std::string("expected u64 for ") + key));
}

Result<WsBookMessage> parse_ws_book_message(const nlohmann::json& obj) {
  auto feed_seq = ws_opt_u64(obj, "feedSeq");
  auto release_t = ws_opt_u64(obj, "releaseT");
  auto inst_seq = ws_opt_u64(obj, "instSeq");
  if (!feed_seq || !release_t || !inst_seq) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed ws book header"));
  }
  WsBookMessage msg{};
  msg.feed_seq = feed_seq->value_or(0ULL);
  msg.release_t = release_t->value_or(0ULL);
  msg.inst_seq = inst_seq->value_or(0ULL);
  if (const auto it = obj.find("instrument"); it != obj.end() && it->is_number_unsigned()) {
    msg.instrument = static_cast<uint32_t>(it->get<uint64_t>());
  }
  if (const auto it = obj.find("part"); it != obj.end() && it->is_number_unsigned()) {
    msg.part = static_cast<uint32_t>(it->get<uint64_t>());
  }
  if (const auto it = obj.find("lastPart"); it != obj.end() && it->is_boolean()) {
    msg.last_part = it->get<bool>();
  }
  const auto levels_it = obj.find("levels");
  if (levels_it != obj.end() && levels_it->is_array()) {
    msg.levels.reserve(levels_it->size());
    for (const auto& item : *levels_it) {
      if (!item.is_object()) {
        return std::unexpected(Error::make(ErrorCode::ParseError, "ws book level must be an object"));
      }
      const auto side_it = item.find("side");
      if (side_it == item.end() || !side_it->is_string()) {
        return std::unexpected(Error::make(ErrorCode::ParseError, "ws book level missing side"));
      }
      const std::string side_str = to_lower_ascii(side_it->get_ref<const std::string&>());
      Side side = Side::Buy;
      if (side_str == "bid" || side_str == "buy") {
        side = Side::Buy;
      } else if (side_str == "ask" || side_str == "sell") {
        side = Side::Sell;
      } else {
        return std::unexpected(Error::make(ErrorCode::ParseError, "unknown ws book level side"));
      }
      const auto px_it = item.find("price");
      if (px_it == item.end() || !px_it->is_string()) {
        return std::unexpected(Error::make(ErrorCode::ParseError, "ws book level missing price"));
      }
      auto px = Uint128::from_string(px_it->get_ref<const std::string&>());
      auto qty = ws_opt_u64(item, "qty");
      if (!px || !qty || !qty->has_value()) {
        return std::unexpected(Error::make(ErrorCode::ParseError, "malformed ws book level"));
      }
      WsBookLevel lvl{};
      lvl.side = side;
      lvl.price = *px;
      lvl.qty = **qty;
      if (const auto oit = item.find("orders"); oit != item.end() && !oit->is_null()) {
        auto parsed_orders = parse_level_orders(*oit);
        if (!parsed_orders) {
          return std::unexpected(parsed_orders.error());
        }
        lvl.orders = std::move(*parsed_orders);
      }
      msg.levels.push_back(std::move(lvl));
    }
  }
  return msg;
}

Result<WsServerFrame> parse_ws_server_frame(std::string_view assembled) {
  try {
    nlohmann::json parsed = nlohmann::json::parse(assembled);
    if (!parsed.is_object() || !parsed.contains("type") || !parsed["type"].is_string()) {
      return std::unexpected(
          Error::make(ErrorCode::ParseError, "server ws json frame missing string type"));
    }
    WsServerFrame out;
    out.type = parsed["type"].get<std::string>();
    out.kind = ws_server_frame_kind(out.type);
    out.req_id = extract_optional_id(parsed, "reqId");
    out.cl_ord_id = extract_optional_id(parsed, "clOrdId");
    if (const auto it = parsed.find("positionSide"); it != parsed.end() && it->is_string()) {
      if (auto ps = parse_position_side(it->get_ref<const std::string&>())) {
        out.position_side = *ps;
      }
    }
    if (const auto it = parsed.find("positionMode"); it != parsed.end() && it->is_string()) {
      if (auto pm = parse_position_mode(it->get_ref<const std::string&>())) {
        out.position_mode = *pm;
      }
    } else if (out.kind == WsServerFrameKind::PositionModeChanged) {
      if (const auto it = parsed.find("mode"); it != parsed.end() && it->is_string()) {
        if (auto pm = parse_position_mode(it->get_ref<const std::string&>())) {
          out.position_mode = *pm;
        }
      }
    }
    if (out.kind == WsServerFrameKind::PositionModeRejected) {
      if (const auto it = parsed.find("reason"); it != parsed.end() && it->is_string()) {
        out.position_mode_reject_reason =
            parse_position_mode_reject_reason(it->get_ref<const std::string&>());
      }
    }
    if (out.kind == WsServerFrameKind::Mark) {
      if (const auto it = parsed.find("greeks"); it != parsed.end() && !it->is_null()) {
        auto mg = parse_mark_greeks(*it);
        if (!mg) {
          return std::unexpected(mg.error());
        }
        out.mark_greeks = std::move(*mg);
      }
    } else if (out.kind == WsServerFrameKind::Collateral) {
      auto col = parse_ws_collateral(parsed);
      if (!col) {
        return std::unexpected(col.error());
      }
      out.collateral = std::move(*col);
    } else if (out.kind == WsServerFrameKind::AccountSnapshot) {
      if (const auto it = parsed.find("collateral"); it != parsed.end() && !it->is_null()) {
        auto col = parse_ws_collateral(*it);
        if (!col) {
          return std::unexpected(col.error());
        }
        out.collateral = std::move(*col);
      }
      if (const auto it = parsed.find("orders"); it != parsed.end() && it->is_array()) {
        out.account_orders.reserve(it->size());
        for (const auto& elem : *it) {
          auto ord = parse_open_order(elem);
          if (!ord) {
            return std::unexpected(ord.error());
          }
          out.account_orders.push_back(std::move(*ord));
        }
      }
    } else if (out.kind == WsServerFrameKind::OrderAccepted) {
      auto dq = ws_opt_u64(parsed, "displayQty");
      if (!dq) {
        return std::unexpected(dq.error());
      }
      out.display_qty = *dq;
    } else if (out.kind == WsServerFrameKind::OpenOrder) {
      auto dq = ws_opt_u64(parsed, "displayQty");
      if (!dq) {
        return std::unexpected(dq.error());
      }
      out.display_qty = *dq;
      if (auto ord = parse_open_order(parsed)) {
        out.open_order = std::move(*ord);
      }
    } else if (out.kind == WsServerFrameKind::BookSnapshot ||
               out.kind == WsServerFrameKind::BookDelta) {
      if (const auto it = parsed.find("levels"); it != parsed.end() && it->is_array()) {
        auto bk = parse_ws_book_message(parsed);
        if (!bk) {
          return std::unexpected(bk.error());
        }
        out.book = std::move(*bk);
      }
    }
    out.payload = std::move(parsed);
    return out;
  } catch (const std::exception& ex) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, std::string("ws json parse error: ") + ex.what()));
  }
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
  const size_t len_bytes = (payload.size() <= 125U) ? 0U : ((payload.size() <= 65535U) ? 2U : 8U);
  const size_t mask_bytes = mask ? 4U : 0U;
  std::vector<uint8_t> out(2U + len_bytes + mask_bytes + payload.size());
  size_t pos = 0U;

  out[pos++] = static_cast<uint8_t>(0x80U | (static_cast<uint8_t>(opcode) & 0x0FU));

  const uint8_t mask_bit = mask ? 0x80U : 0x00U;
  if (payload.size() <= 125U) {
    out[pos++] = static_cast<uint8_t>(mask_bit | payload.size());
  } else if (payload.size() <= 65535U) {
    out[pos++] = static_cast<uint8_t>(mask_bit | 126U);
    out[pos++] = static_cast<uint8_t>((payload.size() >> 8U) & 0xFFU);
    out[pos++] = static_cast<uint8_t>(payload.size() & 0xFFU);
  } else {
    out[pos++] = static_cast<uint8_t>(mask_bit | 127U);
    const uint64_t len = static_cast<uint64_t>(payload.size());
    for (int shift = 56; shift >= 0; shift -= 8) {
      out[pos++] = static_cast<uint8_t>((len >> static_cast<unsigned>(shift)) & 0xFFU);
    }
  }

  if (mask) {
    for (uint8_t b : mask_key) {
      out[pos++] = b;
    }
    for (size_t i = 0; i < payload.size(); ++i) {
      out[pos++] = static_cast<uint8_t>(payload[i] ^ mask_key[i & 3U]);
    }
  } else if (!payload.empty()) {
    std::memcpy(out.data() + pos, payload.data(), payload.size());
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
  if (type_name == "positionModeChanged") return WsServerFrameKind::PositionModeChanged;
  if (type_name == "positionModeRejected") return WsServerFrameKind::PositionModeRejected;
  return WsServerFrameKind::Unknown;
}

struct WsClient::Impl {
  std::unique_ptr<ByteStream> stream;
  std::vector<uint8_t> rx_buf;
  std::string assembled;
  uint32_t read_timeout_ms{0};
  size_t max_queue{kDefaultWsMaxQueue};
  std::mutex io_mutex;
  std::mutex queue_mutex;
  std::condition_variable queue_cv;
  std::deque<Result<WsServerFrame>> queue;
  std::optional<Error> terminal_error;
  std::optional<WsCloseInfo> close_info;
  std::atomic<bool> closed{false};
  std::atomic<bool> slow_consumer{false};
  std::atomic<bool> stop{false};
  bool background_active{false};
  std::thread reader_thread;

  explicit Impl(std::unique_ptr<ByteStream> s, size_t max_q)
      : stream(std::move(s)), max_queue(max_q == 0U ? kDefaultWsMaxQueue : max_q) {
    if (stream != nullptr) {
      read_timeout_ms = stream->read_timeout_ms();
      if (stream->poll_fd() >= 0) {
        background_active = true;
        reader_thread = std::thread([this]() { reader_loop(); });
      }
    } else {
      closed.store(true, std::memory_order_release);
    }
  }

  ~Impl() { close(); }

  void record_terminal_error(Error err) {
    closed.store(true, std::memory_order_release);
    {
      std::lock_guard<std::mutex> qlock(queue_mutex);
      if (!terminal_error.has_value()) {
        terminal_error = std::move(err);
      }
    }
    queue_cv.notify_all();
  }

  void record_close_frame(std::optional<WsCloseInfo> info) {
    std::string msg = format_ws_close_error_message(info);
    closed.store(true, std::memory_order_release);
    {
      std::lock_guard<std::mutex> qlock(queue_mutex);
      if (info.has_value() && !close_info.has_value()) {
        close_info = std::move(info);
      }
      if (!terminal_error.has_value()) {
        terminal_error = Error::make(ErrorCode::ConnectionClosed, std::move(msg));
      }
    }
    queue_cv.notify_all();
  }

  [[nodiscard]] Error closed_error() {
    if (slow_consumer.load(std::memory_order_acquire)) {
      std::lock_guard<std::mutex> qlock(queue_mutex);
      if (terminal_error.has_value()) {
        return *terminal_error;
      }
      return Error::make(
          ErrorCode::SlowConsumer,
          "websocket slow consumer: unread queue exceeded limit " + std::to_string(max_queue));
    }
    return Error::make(ErrorCode::ConnectionClosed, "websocket stream is closed");
  }

  [[nodiscard]] bool enqueue_frame(Result<WsServerFrame> item) {
    bool overflowed = false;
    {
      std::lock_guard<std::mutex> qlock(queue_mutex);
      if (queue.size() >= max_queue) {
        queue.clear();
        terminal_error = Error::make(
            ErrorCode::SlowConsumer,
            "websocket slow consumer: unread queue exceeded limit " + std::to_string(max_queue));
        slow_consumer.store(true, std::memory_order_release);
        closed.store(true, std::memory_order_release);
        overflowed = true;
      } else {
        queue.push_back(std::move(item));
      }
    }
    if (overflowed) {
      {
        std::lock_guard<std::mutex> io_lock(io_mutex);
        if (stream != nullptr) {
          stream->close();
        }
      }
      queue_cv.notify_all();
      return false;
    }
    queue_cv.notify_one();
    return true;
  }

  void reader_loop() {
    while (!stop.load(std::memory_order_acquire)) {
      bool ready = false;
      int fd = -1;
      {
        std::lock_guard<std::mutex> io_lock(io_mutex);
        if (stream == nullptr || closed.load(std::memory_order_acquire)) {
          break;
        }
        if (!rx_buf.empty() || stream->has_pending_read()) {
          ready = true;
        } else {
          fd = stream->poll_fd();
        }
      }

      if (!ready) {
        if (fd < 0) {
          break;
        }
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        const int prc = ::poll(&pfd, 1, 25);
        if (prc == 0) {
          continue;
        }
        if (prc < 0) {
          if (errno == EINTR) {
            continue;
          }
          record_terminal_error(Error::make(
              ErrorCode::IoError, std::string("ws poll failed: ") + std::strerror(errno)));
          break;
        }
        if ((pfd.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) == 0) {
          continue;
        }
      }

      std::optional<std::string> completed_text;
      bool unexpected_opcode = false;
      {
        std::lock_guard<std::mutex> io_lock(io_mutex);
        if (stop.load(std::memory_order_acquire) || stream == nullptr ||
            closed.load(std::memory_order_acquire)) {
          break;
        }
        auto frame = read_ws_frame_buffered(*stream, rx_buf);
        if (!frame) {
          if (frame.error().code == ErrorCode::Timeout) {
            continue;
          }
          record_terminal_error(frame.error());
          break;
        }
        if (frame->opcode == WsOpcode::Ping) {
          const auto pong = encode_ws_frame(WsOpcode::Pong, frame->payload, true, random_mask_key());
          auto wr = stream->write_all(pong);
          if (!wr) {
            record_terminal_error(wr.error());
            break;
          }
          continue;
        }
        if (frame->opcode == WsOpcode::Pong) {
          continue;
        }
        if (frame->opcode == WsOpcode::Close) {
          record_close_frame(parse_ws_close_payload(frame->payload));
          break;
        }
        if (frame->opcode == WsOpcode::Text || frame->opcode == WsOpcode::Continuation) {
          assembled.append(reinterpret_cast<const char*>(frame->payload.data()),
                           frame->payload.size());
          if (frame->fin) {
            completed_text = std::move(assembled);
            assembled.clear();
          }
          // Release io_mutex before JSON parse + queue push.
        } else {
          unexpected_opcode = true;
        }
      }

      if (unexpected_opcode) {
        if (!enqueue_frame(std::unexpected(
                Error::make(ErrorCode::ProtocolError, "unexpected websocket opcode")))) {
          break;
        }
        continue;
      }

      if (completed_text.has_value()) {
        auto parsed = parse_ws_server_frame(*completed_text);
        if (!enqueue_frame(std::move(parsed))) {
          break;
        }
      }
    }
  }

  void close() noexcept {
    stop.store(true, std::memory_order_release);
    queue_cv.notify_all();
    if (reader_thread.joinable()) {
      reader_thread.join();
    }
    std::lock_guard<std::mutex> io_lock(io_mutex);
    if (stream != nullptr) {
      if (!closed.load(std::memory_order_acquire)) {
        const auto close_frame = encode_ws_frame(WsOpcode::Close, {}, true, random_mask_key());
        (void)stream->write_all(close_frame);
      }
      closed.store(true, std::memory_order_release);
      stream->close();
      stream.reset();
    }
  }
};

WsClient::WsClient(std::unique_ptr<ByteStream> stream, size_t max_queue)
    : impl_(std::make_unique<Impl>(std::move(stream), max_queue)) {}

WsClient::~WsClient() { close(); }

WsClient::WsClient(WsClient&& other) noexcept = default;
WsClient& WsClient::operator=(WsClient&& other) noexcept = default;

Result<WsClient> WsClient::connect(std::string_view host, uint16_t port, std::string_view path,
                                   const TlsConfig& tls_config, size_t max_queue) {
  auto tls = TlsStream::connect(host, port, tls_config);
  if (!tls) {
    return std::unexpected(tls.error());
  }
  return upgrade(std::unique_ptr<ByteStream>(std::move(*tls)), host, path, max_queue);
}

Result<WsClient> WsClient::upgrade(std::unique_ptr<ByteStream> stream, std::string_view host,
                                   std::string_view path, size_t max_queue) {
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

  return WsClient(std::move(stream), max_queue);
}

WsClient WsClient::from_stream(std::unique_ptr<ByteStream> stream, size_t max_queue) {
  return WsClient(std::move(stream), max_queue);
}

Result<void> WsClient::send_json(const nlohmann::json& msg) {
  if (impl_ == nullptr) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "websocket stream is closed"));
  }
  if (impl_->closed.load(std::memory_order_acquire)) {
    return std::unexpected(impl_->closed_error());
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

  std::lock_guard<std::mutex> io_lock(impl_->io_mutex);
  if (impl_->stream == nullptr || impl_->closed.load(std::memory_order_acquire)) {
    return std::unexpected(impl_->closed_error());
  }
  if (impl_->background_active) {
    const int fd = impl_->stream->poll_fd();
    if (fd >= 0) {
      pollfd pfd{};
      pfd.fd = fd;
      pfd.events = POLLIN;
      if (::poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        auto err = Error::make(ErrorCode::ConnectionClosed, "websocket peer closed connection");
        impl_->record_terminal_error(err);
        return std::unexpected(std::move(err));
      }
    }
  }
  auto wr = impl_->stream->write_all(frame);
  if (!wr && wr.error().code != ErrorCode::Timeout) {
    if (impl_->slow_consumer.load(std::memory_order_acquire)) {
      return std::unexpected(impl_->closed_error());
    }
    impl_->record_terminal_error(wr.error());
  }
  return wr;
}

Result<WsServerFrame> WsClient::read_server_frame() {
  if (impl_ == nullptr) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "websocket stream is closed"));
  }

  if (impl_->background_active) {
    std::unique_lock<std::mutex> qlock(impl_->queue_mutex);
    if (impl_->slow_consumer.load(std::memory_order_acquire) && impl_->terminal_error.has_value()) {
      return std::unexpected(*impl_->terminal_error);
    }
    auto ready_pred = [this]() {
      return !impl_->queue.empty() || impl_->terminal_error.has_value() ||
             impl_->stop.load(std::memory_order_acquire);
    };
    if (!ready_pred()) {
      if (impl_->read_timeout_ms > 0U) {
        if (!impl_->queue_cv.wait_for(qlock, std::chrono::milliseconds(impl_->read_timeout_ms),
                                      ready_pred)) {
          return std::unexpected(Error::make(ErrorCode::Timeout, "websocket read timed out"));
        }
      } else {
        impl_->queue_cv.wait(qlock, ready_pred);
      }
    }
    if (impl_->slow_consumer.load(std::memory_order_acquire) && impl_->terminal_error.has_value()) {
      return std::unexpected(*impl_->terminal_error);
    }
    if (!impl_->queue.empty()) {
      auto item = std::move(impl_->queue.front());
      impl_->queue.pop_front();
      return item;
    }
    if (impl_->terminal_error.has_value()) {
      return std::unexpected(*impl_->terminal_error);
    }
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "websocket stream is closed"));
  }

  if (impl_->stream == nullptr || impl_->closed.load(std::memory_order_acquire)) {
    return std::unexpected(Error::make(ErrorCode::ConnectionClosed, "websocket stream is closed"));
  }

  for (;;) {
    auto frame = read_ws_frame_buffered(*impl_->stream, impl_->rx_buf);
    if (!frame) {
      if (frame.error().code != ErrorCode::Timeout) {
        impl_->closed.store(true, std::memory_order_release);
      }
      return std::unexpected(frame.error());
    }
    if (frame->opcode == WsOpcode::Ping) {
      const auto pong = encode_ws_frame(WsOpcode::Pong, frame->payload, true, random_mask_key());
      auto wr = impl_->stream->write_all(pong);
      if (!wr) {
        if (wr.error().code != ErrorCode::Timeout) {
          impl_->closed.store(true, std::memory_order_release);
        }
        return std::unexpected(wr.error());
      }
      continue;
    }
    if (frame->opcode == WsOpcode::Pong) {
      continue;
    }
    if (frame->opcode == WsOpcode::Close) {
      auto info = parse_ws_close_payload(frame->payload);
      std::string msg = format_ws_close_error_message(info);
      {
        std::lock_guard<std::mutex> qlock(impl_->queue_mutex);
        if (info.has_value() && !impl_->close_info.has_value()) {
          impl_->close_info = std::move(info);
        }
      }
      impl_->closed.store(true, std::memory_order_release);
      return std::unexpected(Error::make(ErrorCode::ConnectionClosed, std::move(msg)));
    }
    if (frame->opcode == WsOpcode::Text || frame->opcode == WsOpcode::Continuation) {
      impl_->assembled.append(reinterpret_cast<const char*>(frame->payload.data()),
                              frame->payload.size());
      if (frame->fin) {
        std::string completed = std::move(impl_->assembled);
        impl_->assembled.clear();
        return parse_ws_server_frame(completed);
      }
      continue;
    }
    return std::unexpected(Error::make(ErrorCode::ProtocolError, "unexpected websocket opcode"));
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
                                 std::span<const uint32_t> instruments, bool greeks, bool orders) {
  nlohmann::json req = {
      {"type", "subscribe"},
      {"id", id},
      {"scope", sub_scope_to_ws(scope)},
  };
  if (scope == SubScope::Instruments) {
    req["instruments"] = std::vector<uint32_t>(instruments.begin(), instruments.end());
  }
  if (greeks) {
    req["greeks"] = true;
  }
  if (orders) {
    req["orders"] = true;
  }
  return send_json(req);
}

Result<void> WsClient::subscribe(uint32_t id, SubScope scope, bool greeks, bool orders) {
  return subscribe(id, scope, {}, greeks, orders);
}

Result<void> WsClient::subscribe(uint32_t id, SubScope scope,
                                 std::span<const uint32_t> instruments,
                                 WsSubscribeOptions options) {
  return subscribe(id, scope, instruments, options.greeks, options.orders);
}

Result<void> WsClient::subscribe(uint32_t id, SubScope scope, WsSubscribeOptions options) {
  return subscribe(id, scope, {}, options.greeks, options.orders);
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
  if (req.position_side.has_value()) {
    msg["positionSide"] = to_string(*req.position_side);
  }
  if (req.display_qty.has_value()) {
    msg["displayQty"] = std::to_string(*req.display_qty);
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
  nlohmann::json msg = {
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
  if (req.position_side.has_value()) {
    msg["positionSide"] = to_string(*req.position_side);
  }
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

Result<void> WsClient::set_position_mode(uint64_t req_id, PositionMode mode) {
  const nlohmann::json msg = {
      {"type", "setPositionMode"},
      {"reqId", std::to_string(req_id)},
      {"mode", to_string(mode)},
  };
  return send_json(msg);
}

std::optional<WsCloseInfo> WsClient::close_info() const {
  if (impl_ == nullptr) {
    return std::nullopt;
  }
  std::lock_guard<std::mutex> qlock(impl_->queue_mutex);
  return impl_->close_info;
}

void WsClient::close() noexcept {
  if (impl_ != nullptr) {
    impl_->close();
    impl_.reset();
  }
}

}  // namespace xynthex

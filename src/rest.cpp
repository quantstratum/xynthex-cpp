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

}  // namespace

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

Result<HttpResponse> RestClient::perform_get(std::string_view path_and_query,
                                             bool require_auth) const {
  if (require_auth && bearer_token_.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "bearer token is required for authenticated route"));
  }
  auto stream = stream_factory_();
  if (!stream) {
    return std::unexpected(stream.error());
  }

  std::string req;
  req.reserve(256U + path_and_query.size() + bearer_token_.size());
  req.append("GET ");
  req.append(path_and_query);
  req.append(" HTTP/1.1\r\nHost: ");
  req.append(host_);
  if (port_ != 443U && port_ != 80U) {
    req.push_back(':');
    req.append(std::to_string(port_));
  }
  req.append("\r\nAccept: application/json\r\nUser-Agent: xynthex-cpp/0.1.0\r\nConnection: close\r\n");
  if (require_auth) {
    req.append("Authorization: Bearer ");
    req.append(bearer_token_);
    req.append("\r\n");
  }
  req.append("\r\n");

  const auto bytes = std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(req.data()), req.size());
  auto wr = (*stream)->write_all(bytes);
  if (!wr) {
    return std::unexpected(wr.error());
  }
  return read_http_response(**stream);
}

Result<nlohmann::json> RestClient::get_json(std::string_view path_and_query,
                                            bool require_auth) const {
  auto resp = perform_get(path_and_query, require_auth);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    std::string reason = "http status " + std::to_string(resp->status_code);
    try {
      const auto err_json = nlohmann::json::parse(resp->body);
      if (err_json.is_object() && err_json.contains("reason") && err_json["reason"].is_string()) {
        reason = err_json["reason"].get<std::string>();
      }
    } catch (...) {
      // Preserve generic HTTP status reason when body is not JSON.
    }
    return std::unexpected(Error::make(ErrorCode::HttpError, std::move(reason), resp->status_code));
  }

  try {
    return nlohmann::json::parse(resp->body);
  } catch (const std::exception& ex) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, std::string("json parse error: ") + ex.what()));
  }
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
  StatusAnswer ans;
  ans.run_id = json_string_or_empty(*j, "runId");
  ans.phase = json_string_or_empty(*j, "phase");
  ans.sealed = json_bool_or_false(*j, "sealed");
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

Result<nlohmann::json> RestClient::marks() const { return get_json("/api/v1/marks", true); }

Result<nlohmann::json> RestClient::funding(uint32_t id) const {
  return get_json("/api/v1/funding/" + std::to_string(id), true);
}

Result<BookAnswer> RestClient::book(uint32_t id) const {
  auto j = get_json("/api/v1/book/" + std::to_string(id), true);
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
        out.push_back(BookLevel{*px, *qty});
      } else if (item.is_array() && item.size() >= 2U && item[0].is_string() && item[1].is_string()) {
        auto px = Uint128::from_string(item[0].get_ref<const std::string&>());
        auto qty = parse_u64(item[1].get_ref<const std::string&>());
        if (!px || !qty) {
          return std::unexpected(Error::make(ErrorCode::ParseError, "malformed book level tuple"));
        }
        out.push_back(BookLevel{*px, *qty});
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
      const std::string side = to_lower_ascii(json_string_or_empty(item, "side"));
      if (side == "bid" || side == "buy") {
        ans.bids.push_back(BookLevel{*px, *qty});
      } else if (side == "ask" || side == "sell") {
        ans.asks.push_back(BookLevel{*px, *qty});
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

}  // namespace xynthex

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

/// Response from `GET /api/v1/status`.
struct StatusAnswer {
  std::string run_id;
  std::string phase;
  bool sealed{false};
  nlohmann::json raw;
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
  std::string status;
  nlohmann::json raw;
};

struct InstrumentsAnswer {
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

struct BookLevel {
  Uint128 price;
  uint64_t qty{0};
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

/// URL-encode a query parameter or path segment (RFC 3986 unreserved characters).
[[nodiscard]] std::string url_encode(std::string_view input);

/// Parse a raw HTTP/1.1 response from a ByteStream (supports Content-Length and chunked encoding).
[[nodiscard]] Result<HttpResponse> read_http_response(ByteStream& stream);

/// Synchronous HTTP/1.1 + TLS REST client for Xynthex `/api/v1/*` and `/auth/config`.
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

  // Public endpoints
  [[nodiscard]] Result<AuthConfig> auth_config() const;
  [[nodiscard]] Result<StatusAnswer> status() const;
  [[nodiscard]] Result<nlohmann::json> openapi() const;

  // Authenticated Bearer endpoints
  [[nodiscard]] Result<RunAnswer> run() const;
  [[nodiscard]] Result<InstrumentsAnswer> instruments(
      std::optional<std::string_view> status_filter = std::nullopt) const;
  [[nodiscard]] Result<InstrumentAnswer> instrument(uint32_t id) const;
  [[nodiscard]] Result<nlohmann::json> reference() const;
  [[nodiscard]] Result<nlohmann::json> marks() const;
  [[nodiscard]] Result<nlohmann::json> funding(uint32_t id) const;
  [[nodiscard]] Result<BookAnswer> book(uint32_t id) const;
  [[nodiscard]] Result<nlohmann::json> trades(uint32_t id,
                                              std::optional<uint32_t> limit = std::nullopt) const;
  [[nodiscard]] Result<nlohmann::json> candles(std::string_view key,
                                               const CandleQuery& query = {}) const;
  [[nodiscard]] Result<nlohmann::json> index(const CandleQuery& query = {}) const;
  [[nodiscard]] Result<nlohmann::json> triggers() const;
  [[nodiscard]] Result<nlohmann::json> equity() const;

 private:
  RestClient(std::string host, uint16_t port, std::string bearer_token, StreamFactory factory);

  [[nodiscard]] Result<HttpResponse> perform_get(std::string_view path_and_query,
                                                 bool require_auth) const;

  std::string host_;
  uint16_t port_{443};
  std::string bearer_token_;
  StreamFactory stream_factory_;
};

}  // namespace xynthex

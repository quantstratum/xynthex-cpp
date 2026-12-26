// SPDX-License-Identifier: MIT

#pragma once

#include "xynthex/rest.hpp"
#include "xynthex/tls.hpp"
#include "xynthex/types.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xynthex {

/// Maximum deposit amount per asset in quanta (10^15).
inline constexpr int64_t kMaxDepositQuanta = 1'000'000'000'000'000LL;

/// Trading role on an account or API key.
enum class AccountRole : uint8_t {
  Retail = 1,
  MarketMaker = 2,
  Admin = 3,
};

[[nodiscard]] std::string_view account_role_to_wire(AccountRole role) noexcept;
[[nodiscard]] Result<AccountRole> account_role_from_wire(std::string_view text);

/// Permission scope encoded on an API key.
enum class KeyScope : uint8_t {
  Trade = 1,
  Account = 2,
};

[[nodiscard]] std::string_view key_scope_to_wire(KeyScope scope) noexcept;
[[nodiscard]] Result<KeyScope> key_scope_from_wire(std::string_view text);

/// Kind of Xynthex user account.
enum class UserKind : uint8_t {
  Google = 1,
  Guest = 2,
};

[[nodiscard]] std::string_view user_kind_to_wire(UserKind kind) noexcept;
[[nodiscard]] Result<UserKind> user_kind_from_wire(std::string_view text);

/// Response from `GET /auth/health`.
struct AuthHealth {
  std::string status;
  nlohmann::json raw;
};

/// Public trading gateway endpoints returned inside `CreatedApiKey` (`snake_case` on wire).
struct PublicEndpoints {
  std::string api_origin;
  std::string fix_endpoint;
  std::string sbe_oe_endpoint;
  std::string sbe_md_endpoint;
  nlohmann::json raw;
};

/// Signed-in account profile (`camelCase` on wire).
struct UserView {
  std::string id;
  uint32_t account_id{0};
  std::string sender_comp_id;
  UserKind kind{UserKind::Guest};
  std::optional<std::string> email;
  std::optional<std::string> display_name;
  AccountRole role{AccountRole::Retail};
  bool cancel_on_disconnect{false};
  bool is_admin{false};
  std::optional<uint64_t> expires_at;
  nlohmann::json raw;
};

/// Stored API key metadata (`snake_case` on wire; never contains the secret token).
struct ApiKeyRecord {
  std::string id;
  std::string user_id;
  std::string label;
  std::string prefix;
  std::string suffix;
  AccountRole role{AccountRole::Retail};
  std::vector<KeyScope> scopes;
  uint64_t expires_at{0};
  std::optional<uint64_t> revoked_at;
  uint64_t created_at{0};
  nlohmann::json raw;
};

/// Response from `GET /auth/api-keys`.
struct ApiKeyList {
  std::vector<ApiKeyRecord> keys;
  nlohmann::json raw;
};

/// Response from `POST /auth/api-keys` (top-level `camelCase`; nested `key` and `endpoints`
/// `snake_case`). `token` is returned once and redacted in `to_debug_string()`.
struct CreatedApiKey {
  ApiKeyRecord key;
  std::string token;
  std::string sender_comp_id;
  PublicEndpoints endpoints;
  bool capped{false};

  /// Return a safe diagnostic string with `token` redacted.
  [[nodiscard]] std::string to_debug_string() const;
};

/// Response from `POST /auth/gateway-token` (`camelCase` on wire). `token` is redacted in
/// `to_debug_string()`.
struct GatewayToken {
  std::string token;
  uint32_t account_id{0};
  std::string sender_comp_id;
  uint64_t expires_at{0};

  /// Return a safe diagnostic string with `token` redacted.
  [[nodiscard]] std::string to_debug_string() const;
};

/// Response from `POST /auth/deposit` (`camelCase` on wire).
struct DepositAccepted {
  bool accepted{false};
  uint32_t account_id{0};
  int64_t cash{0};
  int64_t base{0};
  nlohmann::json raw;
};

/// Response from `POST /auth/logout`.
struct LoggedOut {
  bool ok{false};
  nlohmann::json raw;
};

/// Response from `DELETE /auth/api-keys/{id}`.
struct Revoked {
  bool revoked{false};
  nlohmann::json raw;
};

/// Request body for `PATCH /auth/account` (`snake_case` on wire; unset fields omitted).
struct UpdateAccountBody {
  std::optional<AccountRole> role;
  std::optional<bool> cancel_on_disconnect;
};

/// Request body for `POST /auth/api-keys` (`snake_case` on wire; unset fields omitted).
struct CreateApiKeyBody {
  std::string label;
  std::optional<AccountRole> role;
  std::optional<uint64_t> ttl_days;
  std::optional<std::vector<KeyScope>> scopes;
};

/// Request body for `POST /auth/deposit` (`snake_case` on wire; unset fields omitted).
struct DepositBody {
  std::optional<int64_t> cash;
  std::optional<int64_t> base;
};

/// Synchronous HTTP/1.1 + TLS client for Xynthex `/auth/*` account and API key routes.
///
/// Supports two authentication modes:
/// - Session mode: captures the `xynthex_session` HttpOnly cookie in memory on `create_guest()`,
///   refreshes it on `gateway_token()`, and clears it on `logout()`.
/// - API key mode: sends `Authorization: Bearer <api_key>` for an `account`-scoped key (supports
///   all account and API key routes except `gateway_token()`, which is session-only).
///
/// Non-2xx HTTP responses return `ErrorCode::AuthRejected` for 401/403 and `ErrorCode::HttpError`
/// for all other statuses, with the HTTP status code in `Error::detail_code` and `Retry-After`
/// seconds in `Error::retry_after` on 429 responses. Secrets are never included in errors.
class AuthClient {
 public:
  using StreamFactory = RestClient::StreamFactory;

  /// Create a production HTTPS client targeting `host:port` (default 443) in session mode.
  [[nodiscard]] static AuthClient https(std::string host = "xynthex.quantstratum.com",
                                        uint16_t port = 443, TlsConfig tls_config = {});

  /// Create a production HTTPS client authenticated with an `account`-scoped API key.
  [[nodiscard]] static AuthClient with_api_key(std::string host, uint16_t port,
                                               std::string api_key, TlsConfig tls_config = {});

  /// Create a client backed by a custom ByteStream factory (useful for unit tests).
  [[nodiscard]] static AuthClient with_stream_factory(std::string host, uint16_t port,
                                                      StreamFactory factory,
                                                      std::string api_key = {});

  /// True when an in-memory `xynthex_session` cookie is currently held.
  [[nodiscard]] bool has_session_cookie() const noexcept { return !session_cookie_.empty(); }

  /// True when a Bearer API key is configured.
  [[nodiscard]] bool has_api_key() const noexcept { return !bearer_token_.empty(); }

  /// Clear any in-memory session cookie without contacting the server.
  void clear_session_cookie() noexcept { session_cookie_.clear(); }

  /// Configure or replace the Bearer API key.
  void set_api_key(std::string api_key) { bearer_token_ = std::move(api_key); }

  [[nodiscard]] const std::string& host() const noexcept { return host_; }
  [[nodiscard]] uint16_t port() const noexcept { return port_; }

  // Public metadata endpoints
  [[nodiscard]] Result<AuthHealth> health() const;
  [[nodiscard]] Result<AuthConfig> config() const;
  [[nodiscard]] Result<nlohmann::json> openapi() const;

  // Session lifecycle
  /// Create a temporary 24-hour guest account and capture `xynthex_session` from `Set-Cookie`.
  [[nodiscard]] Result<UserView> create_guest();

  /// Sign out and clear the in-memory session cookie.
  ///
  /// Warning: calling `logout()` on a guest session permanently deletes the guest account and
  /// immediately revokes all API keys minted for it.
  [[nodiscard]] Result<LoggedOut> logout();

  // Account management (session or `account`-scoped API key)
  [[nodiscard]] Result<UserView> me() const;
  [[nodiscard]] Result<UserView> update_account(const UpdateAccountBody& body) const;

  /// Deposit test funds (cash and/or base quanta). Validates `0 <= v <= kMaxDepositQuanta` and
  /// at least one positive amount before sending.
  [[nodiscard]] Result<DepositAccepted> deposit(const DepositBody& body) const;

  // API key management (session or `account`-scoped API key)
  [[nodiscard]] Result<ApiKeyList> list_api_keys() const;
  [[nodiscard]] Result<CreatedApiKey> create_api_key(const CreateApiKeyBody& body) const;
  [[nodiscard]] Result<Revoked> revoke_api_key(std::string_view key_id,
                                               bool allow_self = false) const;

  // Short-lived web gateway token (session-only; refreshes `xynthex_session` if returned)
  [[nodiscard]] Result<GatewayToken> gateway_token();

 private:
  enum class AuthMode : uint8_t {
    None = 0,
    OptionalSession = 1,
    SessionOrApiKey = 2,
    SessionOnly = 3,
  };

  AuthClient(std::string host, uint16_t port, std::string bearer_token, StreamFactory factory);

  [[nodiscard]] Result<HttpResponse> perform_request(
      std::string_view method, std::string_view path_and_query, AuthMode auth_mode,
      std::optional<std::string_view> json_body = std::nullopt) const;

  void capture_session_cookie(const HttpResponse& resp);

  std::string host_;
  uint16_t port_{443};
  std::string bearer_token_;
  std::string session_cookie_;
  StreamFactory stream_factory_;
};

/// Options for `bootstrap_guest()`.
struct GuestBootstrapOptions {
  std::optional<AccountRole> role;
  std::optional<bool> cancel_on_disconnect;
  std::optional<int64_t> deposit_cash;
  std::optional<int64_t> deposit_base;
  std::string key_label{"client-bootstrap"};
  std::optional<uint64_t> key_ttl_days;
  std::vector<KeyScope> key_scopes{KeyScope::Trade, KeyScope::Account};
  TlsConfig tls_config{};
};

/// Bundle returned by `bootstrap_guest()` with an active guest session, minted API key, and
/// ready-to-use `RestClient`.
///
/// Call `auth.logout()` when done to delete the temporary guest account and revoke its keys.
struct GuestSession {
  AuthClient auth;
  UserView user;
  CreatedApiKey api_key;
  RestClient rest;
};

/// Create a temporary guest account, optionally update preferences and deposit test funds, mint
/// an Ed25519 API key, and construct a ready-to-use `RestClient`.
[[nodiscard]] Result<GuestSession> bootstrap_guest(
    std::string host = "xynthex.quantstratum.com", uint16_t port = 443,
    const GuestBootstrapOptions& opts = {}, AuthClient::StreamFactory factory = {});

}  // namespace xynthex

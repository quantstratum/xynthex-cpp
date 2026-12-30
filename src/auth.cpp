// SPDX-License-Identifier: MIT

#include "xynthex/auth.hpp"

#include <algorithm>
#include <cctype>

namespace xynthex {
namespace {

constexpr size_t kMaxErrorSnippetBytes = 200U;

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

std::string sanitize_snippet(std::string_view body) {
  std::string out;
  const size_t limit = std::min(body.size(), kMaxErrorSnippetBytes);
  out.reserve(limit);
  for (size_t i = 0; i < limit; ++i) {
    const unsigned char c = static_cast<unsigned char>(body[i]);
    if (c == '\r' || c == '\n' || c == '\t') {
      out.push_back(' ');
    } else if (c >= 0x20U && c < 0x7FU) {
      out.push_back(static_cast<char>(c));
    }
  }
  const std::string_view trimmed = trim_ows(out);
  return std::string(trimmed);
}

std::optional<uint64_t> parse_retry_after(const HttpResponse& resp) {
  for (const auto& [name, value] : resp.headers) {
    if (to_lower_ascii(name) == "retry-after") {
      auto parsed = parse_u64(trim_ows(value));
      if (parsed) {
        return *parsed;
      }
    }
  }
  return std::nullopt;
}

std::optional<std::string> extract_session_cookie(const HttpResponse& resp) {
  std::optional<std::string> found;
  for (const auto& [name, value] : resp.headers) {
    if (to_lower_ascii(name) != "set-cookie") {
      continue;
    }
    const std::string_view sv(value);
    const size_t semi = sv.find(';');
    const std::string_view pair = (semi == std::string_view::npos) ? sv : sv.substr(0, semi);
    const size_t eq = pair.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    const std::string_view cookie_name = trim_ows(pair.substr(0, eq));
    const std::string_view cookie_val = trim_ows(pair.substr(eq + 1U));
    if (cookie_name == "xynthex_session") {
      found = std::string(cookie_val);
    }
  }
  return found;
}

Error make_http_error(const HttpResponse& resp) {
  const ErrorCode code = (resp.status_code == 401U || resp.status_code == 403U)
                             ? ErrorCode::AuthRejected
                             : ErrorCode::HttpError;
  std::string message = "http status " + std::to_string(resp.status_code);
  std::optional<std::string> detail;
  std::optional<uint64_t> retry_after;
  if (resp.status_code == 429U) {
    retry_after = parse_retry_after(resp);
  }

  bool parsed_error_field = false;
  if (!resp.body.empty()) {
    try {
      const auto err_json = nlohmann::json::parse(resp.body);
      if (err_json.is_object()) {
        const auto it = err_json.find("error");
        if (it != err_json.end() && it->is_string() && !it->get_ref<const std::string&>().empty()) {
          message = it->get_ref<const std::string&>();
          parsed_error_field = true;
        }
      }
    } catch (...) {
      // Non-JSON response body (for example nginx 502/503 HTML); handled below.
    }
    if (!parsed_error_field) {
      auto snippet = sanitize_snippet(resp.body);
      if (!snippet.empty()) {
        detail = std::move(snippet);
      }
    }
  }

  return Error::make(code, std::move(message), resp.status_code, std::nullopt, std::move(detail),
                     retry_after);
}

Result<nlohmann::json> parse_json_body(const HttpResponse& resp) {
  try {
    return nlohmann::json::parse(resp.body);
  } catch (const std::exception& ex) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, std::string("json parse error: ") + ex.what()));
  }
}

Result<std::string> req_string(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || !it->is_string()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "missing or invalid string field: " + std::string(key)));
  }
  return it->get<std::string>();
}

std::string opt_string_or_empty(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it != obj.end() && it->is_string()) {
    return it->get_ref<const std::string&>();
  }
  return {};
}

Result<std::optional<std::string>> opt_nullable_string(const nlohmann::json& obj,
                                                       std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return std::nullopt;
  }
  if (it->is_string()) {
    return it->get<std::string>();
  }
  return std::unexpected(
      Error::make(ErrorCode::ParseError, "expected string or null for " + std::string(key)));
}

Result<bool> req_bool(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || !it->is_boolean()) {
    return std::unexpected(Error::make(ErrorCode::ParseError,
                                       "missing or invalid boolean field: " + std::string(key)));
  }
  return it->get<bool>();
}

Result<uint32_t> req_u32(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || !it->is_number_unsigned()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "missing or invalid u32 field: " + std::string(key)));
  }
  const uint64_t val = it->get<uint64_t>();
  if (val > 0xFFFFFFFFULL) {
    return std::unexpected(Error::make(ErrorCode::Overflow, "u32 overflow for " + std::string(key)));
  }
  return static_cast<uint32_t>(val);
}

Result<uint64_t> req_u64(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || !it->is_number_unsigned()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "missing or invalid u64 field: " + std::string(key)));
  }
  return it->get<uint64_t>();
}

Result<std::optional<uint64_t>> opt_nullable_u64(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || it->is_null()) {
    return std::nullopt;
  }
  if (it->is_number_unsigned()) {
    return it->get<uint64_t>();
  }
  return std::unexpected(
      Error::make(ErrorCode::ParseError, "expected u64 or null for " + std::string(key)));
}

Result<int64_t> req_i64(const nlohmann::json& obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  if (it == obj.end() || !it->is_number_integer()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "missing or invalid i64 field: " + std::string(key)));
  }
  return it->get<int64_t>();
}

Result<PublicEndpoints> parse_public_endpoints(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "PublicEndpoints must be a json object"));
  }
  PublicEndpoints ep;
  ep.api_origin = opt_string_or_empty(j, "api_origin");
  ep.fix_endpoint = opt_string_or_empty(j, "fix_endpoint");
  ep.sbe_oe_endpoint = opt_string_or_empty(j, "sbe_oe_endpoint");
  ep.sbe_md_endpoint = opt_string_or_empty(j, "sbe_md_endpoint");
  ep.raw = j;
  return ep;
}

Result<UserView> parse_user_view(nlohmann::json&& j) {
  if (!j.is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "UserView must be a json object"));
  }
  auto id = req_string(j, "id");
  auto account_id = req_u32(j, "accountId");
  auto sender_comp_id = req_string(j, "senderCompId");
  auto kind_str = req_string(j, "kind");
  auto email = opt_nullable_string(j, "email");
  auto display_name = opt_nullable_string(j, "displayName");
  auto role_str = req_string(j, "role");
  auto cod = req_bool(j, "cancelOnDisconnect");
  auto is_admin = req_bool(j, "isAdmin");
  auto expires_at = opt_nullable_u64(j, "expiresAt");
  if (!id || !account_id || !sender_comp_id || !kind_str || !email || !display_name || !role_str ||
      !cod || !is_admin || !expires_at) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in UserView"));
  }
  auto kind = user_kind_from_wire(*kind_str);
  if (!kind) {
    return std::unexpected(kind.error());
  }
  auto role = account_role_from_wire(*role_str);
  if (!role) {
    return std::unexpected(role.error());
  }

  UserView out;
  out.id = std::move(*id);
  out.account_id = *account_id;
  out.sender_comp_id = std::move(*sender_comp_id);
  out.kind = *kind;
  out.email = std::move(*email);
  out.display_name = std::move(*display_name);
  out.role = *role;
  out.cancel_on_disconnect = *cod;
  out.is_admin = *is_admin;
  out.expires_at = *expires_at;
  out.raw = std::move(j);
  return out;
}

Result<ApiKeyRecord> parse_api_key_record(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "ApiKeyRecord must be a json object"));
  }
  auto id = req_string(j, "id");
  auto user_id = req_string(j, "user_id");
  auto label = req_string(j, "label");
  auto prefix = req_string(j, "prefix");
  auto suffix = req_string(j, "suffix");
  auto role_str = req_string(j, "role");
  auto expires_at = req_u64(j, "expires_at");
  auto revoked_at = opt_nullable_u64(j, "revoked_at");
  auto created_at = req_u64(j, "created_at");
  if (!id || !user_id || !label || !prefix || !suffix || !role_str || !expires_at || !revoked_at ||
      !created_at) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in ApiKeyRecord"));
  }
  auto role = account_role_from_wire(*role_str);
  if (!role) {
    return std::unexpected(role.error());
  }

  std::vector<KeyScope> scopes;
  const auto scopes_it = j.find("scopes");
  if (scopes_it == j.end() || scopes_it->is_null()) {
    scopes.push_back(KeyScope::Trade);
  } else if (scopes_it->is_array()) {
    scopes.reserve(scopes_it->size());
    for (const auto& elem : *scopes_it) {
      if (!elem.is_string()) {
        return std::unexpected(
            Error::make(ErrorCode::ParseError, "scope element in ApiKeyRecord must be a string"));
      }
      auto parsed = key_scope_from_wire(elem.get_ref<const std::string&>());
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      scopes.push_back(*parsed);
    }
  } else {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "scopes field in ApiKeyRecord must be an array"));
  }

  ApiKeyRecord rec;
  rec.id = std::move(*id);
  rec.user_id = std::move(*user_id);
  rec.label = std::move(*label);
  rec.prefix = std::move(*prefix);
  rec.suffix = std::move(*suffix);
  rec.role = *role;
  rec.scopes = std::move(scopes);
  rec.expires_at = *expires_at;
  rec.revoked_at = *revoked_at;
  rec.created_at = *created_at;
  rec.raw = j;
  return rec;
}

}  // namespace

std::string_view account_role_to_wire(AccountRole role) noexcept {
  switch (role) {
    case AccountRole::Retail:
      return "retail";
    case AccountRole::MarketMaker:
      return "market_maker";
    case AccountRole::Admin:
      return "admin";
  }
  return "retail";
}

Result<AccountRole> account_role_from_wire(std::string_view text) {
  if (text == "retail") {
    return AccountRole::Retail;
  }
  if (text == "market_maker") {
    return AccountRole::MarketMaker;
  }
  if (text == "admin") {
    return AccountRole::Admin;
  }
  return std::unexpected(Error::make(ErrorCode::ParseError, "unknown account role"));
}

std::string_view key_scope_to_wire(KeyScope scope) noexcept {
  switch (scope) {
    case KeyScope::Trade:
      return "trade";
    case KeyScope::Account:
      return "account";
  }
  return "trade";
}

Result<KeyScope> key_scope_from_wire(std::string_view text) {
  if (text == "trade") {
    return KeyScope::Trade;
  }
  if (text == "account") {
    return KeyScope::Account;
  }
  return std::unexpected(Error::make(ErrorCode::ParseError, "unknown key scope"));
}

std::string_view user_kind_to_wire(UserKind kind) noexcept {
  switch (kind) {
    case UserKind::Google:
      return "google";
    case UserKind::Guest:
      return "guest";
  }
  return "guest";
}

Result<UserKind> user_kind_from_wire(std::string_view text) {
  if (text == "google") {
    return UserKind::Google;
  }
  if (text == "guest") {
    return UserKind::Guest;
  }
  return std::unexpected(Error::make(ErrorCode::ParseError, "unknown user kind"));
}

std::string CreatedApiKey::to_debug_string() const {
  return "CreatedApiKey{id=" + key.id + ", label=" + key.label +
         ", sender_comp_id=" + sender_comp_id + ", capped=" + (capped ? "true" : "false") +
         ", token=[REDACTED]}";
}

std::string GatewayToken::to_debug_string() const {
  return "GatewayToken{account_id=" + std::to_string(account_id) +
         ", sender_comp_id=" + sender_comp_id + ", expires_at=" + std::to_string(expires_at) +
         ", token=[REDACTED]}";
}

AuthClient::AuthClient(std::string host, uint16_t port, std::string bearer_token,
                       StreamFactory factory)
    : host_(std::move(host)),
      port_(port),
      bearer_token_(std::move(bearer_token)),
      stream_factory_(std::move(factory)) {}

AuthClient AuthClient::https(std::string host, uint16_t port, TlsConfig tls_config) {
  const std::string host_copy = host;
  StreamFactory factory = [host_copy, port, tls_config]() -> Result<std::unique_ptr<ByteStream>> {
    auto tls = TlsStream::connect(host_copy, port, tls_config);
    if (!tls) {
      return std::unexpected(tls.error());
    }
    return std::unique_ptr<ByteStream>(std::move(*tls));
  };
  return AuthClient(std::move(host), port, {}, std::move(factory));
}

AuthClient AuthClient::with_api_key(std::string host, uint16_t port, std::string api_key,
                                    TlsConfig tls_config) {
  const std::string host_copy = host;
  StreamFactory factory = [host_copy, port, tls_config]() -> Result<std::unique_ptr<ByteStream>> {
    auto tls = TlsStream::connect(host_copy, port, tls_config);
    if (!tls) {
      return std::unexpected(tls.error());
    }
    return std::unique_ptr<ByteStream>(std::move(*tls));
  };
  return AuthClient(std::move(host), port, std::move(api_key), std::move(factory));
}

AuthClient AuthClient::with_stream_factory(std::string host, uint16_t port, StreamFactory factory,
                                           std::string api_key) {
  return AuthClient(std::move(host), port, std::move(api_key), std::move(factory));
}

Result<HttpResponse> AuthClient::perform_request(std::string_view method,
                                                 std::string_view path_and_query,
                                                 AuthMode auth_mode,
                                                 std::optional<std::string_view> json_body) const {
  bool send_bearer = false;
  bool send_cookie = false;

  switch (auth_mode) {
    case AuthMode::None:
      break;
    case AuthMode::OptionalSession:
      if (!session_cookie_.empty()) {
        send_cookie = true;
      }
      break;
    case AuthMode::SessionOrApiKey:
      if (!bearer_token_.empty()) {
        send_bearer = true;
      } else if (!session_cookie_.empty()) {
        send_cookie = true;
      } else {
        return std::unexpected(Error::make(
            ErrorCode::InvalidArgument,
            "authentication required: no session cookie or api key configured"));
      }
      break;
    case AuthMode::SessionOnly:
      if (session_cookie_.empty()) {
        return std::unexpected(Error::make(ErrorCode::InvalidArgument,
                                           "gateway_token requires an active session cookie"));
      }
      send_cookie = true;
      break;
  }

  auto stream = stream_factory_();
  if (!stream) {
    return std::unexpected(stream.error());
  }

  std::string req;
  req.reserve(256U + method.size() + path_and_query.size() +
              (send_bearer ? bearer_token_.size() : 0U) +
              (send_cookie ? session_cookie_.size() : 0U) +
              (json_body ? json_body->size() : 0U));
  req.append(method);
  req.push_back(' ');
  req.append(path_and_query);
  req.append(" HTTP/1.1\r\nHost: ");
  req.append(host_);
  if (port_ != 443U && port_ != 80U) {
    req.push_back(':');
    req.append(std::to_string(port_));
  }
  req.append("\r\nAccept: application/json\r\nUser-Agent: xynthex-cpp/0.11.2\r\nConnection: close\r\n");
  if (send_bearer) {
    req.append("Authorization: Bearer ");
    req.append(bearer_token_);
    req.append("\r\n");
  } else if (send_cookie) {
    req.append("Cookie: xynthex_session=");
    req.append(session_cookie_);
    req.append("\r\n");
  }
  if (json_body.has_value()) {
    req.append("Content-Type: application/json\r\nContent-Length: ");
    req.append(std::to_string(json_body->size()));
    req.append("\r\n");
  } else if (method == "POST" || method == "PATCH") {
    req.append("Content-Length: 0\r\n");
  }
  req.append("\r\n");
  if (json_body.has_value()) {
    req.append(*json_body);
  }

  const auto bytes =
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(req.data()), req.size());
  auto wr = (*stream)->write_all(bytes);
  if (!wr) {
    return std::unexpected(wr.error());
  }
  return read_http_response(**stream);
}

void AuthClient::capture_session_cookie(const HttpResponse& resp) {
  auto cookie = extract_session_cookie(resp);
  if (cookie.has_value() && !cookie->empty()) {
    session_cookie_ = std::move(*cookie);
  }
}

Result<AuthHealth> AuthClient::health() const {
  auto resp = perform_request("GET", "/auth/health", AuthMode::None);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  auto j = parse_json_body(*resp);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "Health must be a json object"));
  }
  auto status = req_string(*j, "status");
  if (!status) {
    return std::unexpected(status.error());
  }
  return AuthHealth{std::move(*status), std::move(*j)};
}

Result<AuthConfig> AuthClient::config() const {
  auto resp = perform_request("GET", "/auth/config", AuthMode::None);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  auto j = parse_json_body(*resp);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "PublicConfig must be a json object"));
  }
  auto google_enabled = req_bool(*j, "googleEnabled");
  auto guest_enabled = req_bool(*j, "guestEnabled");
  if (!google_enabled || !guest_enabled) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "malformed boolean fields in PublicConfig"));
  }
  AuthConfig cfg;
  cfg.api_origin = opt_string_or_empty(*j, "apiOrigin");
  cfg.fix_endpoint = opt_string_or_empty(*j, "fixEndpoint");
  cfg.google_enabled = *google_enabled;
  cfg.guest_enabled = *guest_enabled;
  cfg.sbe_md_endpoint = opt_string_or_empty(*j, "sbeMdEndpoint");
  cfg.sbe_oe_endpoint = opt_string_or_empty(*j, "sbeOeEndpoint");
  cfg.raw = std::move(*j);
  return cfg;
}

Result<nlohmann::json> AuthClient::openapi() const {
  auto resp = perform_request("GET", "/auth/openapi.json", AuthMode::None);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  return parse_json_body(*resp);
}

Result<UserView> AuthClient::create_guest() {
  auto resp = perform_request("POST", "/auth/guest", AuthMode::None);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  auto j = parse_json_body(*resp);
  if (!j) {
    return std::unexpected(j.error());
  }
  auto user = parse_user_view(std::move(*j));
  if (!user) {
    return std::unexpected(user.error());
  }
  capture_session_cookie(*resp);
  return user;
}

Result<LoggedOut> AuthClient::logout() {
  auto resp = perform_request("POST", "/auth/logout", AuthMode::OptionalSession);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  auto j = parse_json_body(*resp);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "LoggedOut must be a json object"));
  }
  auto ok = req_bool(*j, "ok");
  if (!ok) {
    return std::unexpected(ok.error());
  }
  session_cookie_.clear();
  return LoggedOut{*ok, std::move(*j)};
}

Result<UserView> AuthClient::me() const {
  auto resp = perform_request("GET", "/auth/me", AuthMode::SessionOrApiKey);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  auto j = parse_json_body(*resp);
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_user_view(std::move(*j));
}

Result<UserView> AuthClient::update_account(const UpdateAccountBody& body) const {
  nlohmann::json payload = nlohmann::json::object();
  if (body.role.has_value()) {
    payload["role"] = std::string(account_role_to_wire(*body.role));
  }
  if (body.cancel_on_disconnect.has_value()) {
    payload["cancel_on_disconnect"] = *body.cancel_on_disconnect;
  }
  const std::string dumped = payload.dump();
  auto resp = perform_request("PATCH", "/auth/account", AuthMode::SessionOrApiKey,
                              std::string_view(dumped));
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  auto j = parse_json_body(*resp);
  if (!j) {
    return std::unexpected(j.error());
  }
  return parse_user_view(std::move(*j));
}

Result<DepositAccepted> AuthClient::deposit(const DepositBody& body) const {
  const int64_t cash_val = body.cash.value_or(0LL);
  const int64_t base_val = body.base.value_or(0LL);
  if (cash_val < 0LL || base_val < 0LL) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "deposit amounts must be non-negative"));
  }
  if (cash_val > kMaxDepositQuanta || base_val > kMaxDepositQuanta) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "deposit amount exceeds maximum 10^15 quanta"));
  }
  if (cash_val == 0LL && base_val == 0LL) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "at least one of cash or base must be positive"));
  }

  nlohmann::json payload = nlohmann::json::object();
  if (body.cash.has_value()) {
    payload["cash"] = *body.cash;
  }
  if (body.base.has_value()) {
    payload["base"] = *body.base;
  }
  const std::string dumped = payload.dump();
  auto resp = perform_request("POST", "/auth/deposit", AuthMode::SessionOrApiKey,
                              std::string_view(dumped));
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  auto j = parse_json_body(*resp);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "DepositAccepted must be a json object"));
  }
  auto accepted = req_bool(*j, "accepted");
  auto account_id = req_u32(*j, "accountId");
  auto cash = req_i64(*j, "cash");
  auto base = req_i64(*j, "base");
  if (!accepted || !account_id || !cash || !base) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "malformed fields in DepositAccepted"));
  }
  return DepositAccepted{*accepted, *account_id, *cash, *base, std::move(*j)};
}

Result<ApiKeyList> AuthClient::list_api_keys() const {
  auto resp = perform_request("GET", "/auth/api-keys", AuthMode::SessionOrApiKey);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  auto j = parse_json_body(*resp);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "ApiKeyList must be a json object"));
  }
  const auto it = j->find("keys");
  if (it == j->end() || !it->is_array()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "ApiKeyList missing keys array"));
  }
  ApiKeyList out;
  out.keys.reserve(it->size());
  for (const auto& item : *it) {
    auto rec = parse_api_key_record(item);
    if (!rec) {
      return std::unexpected(rec.error());
    }
    out.keys.push_back(std::move(*rec));
  }
  out.raw = std::move(*j);
  return out;
}

Result<CreatedApiKey> AuthClient::create_api_key(const CreateApiKeyBody& body) const {
  if (body.label.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "api key label must not be empty"));
  }
  nlohmann::json payload = nlohmann::json::object();
  payload["label"] = body.label;
  if (body.role.has_value()) {
    payload["role"] = std::string(account_role_to_wire(*body.role));
  }
  if (body.ttl_days.has_value()) {
    payload["ttl_days"] = *body.ttl_days;
  }
  if (body.scopes.has_value()) {
    nlohmann::json arr = nlohmann::json::array();
    for (KeyScope scope : *body.scopes) {
      arr.push_back(std::string(key_scope_to_wire(scope)));
    }
    payload["scopes"] = std::move(arr);
  }
  const std::string dumped = payload.dump();
  auto resp = perform_request("POST", "/auth/api-keys", AuthMode::SessionOrApiKey,
                              std::string_view(dumped));
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  auto j = parse_json_body(*resp);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "CreatedApiKey must be a json object"));
  }
  const auto key_it = j->find("key");
  const auto ep_it = j->find("endpoints");
  if (key_it == j->end() || ep_it == j->end()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "CreatedApiKey missing key or endpoints"));
  }
  auto key = parse_api_key_record(*key_it);
  auto endpoints = parse_public_endpoints(*ep_it);
  auto token = req_string(*j, "token");
  auto sender_comp_id = req_string(*j, "senderCompId");
  auto capped = req_bool(*j, "capped");
  if (!key || !endpoints || !token || !sender_comp_id || !capped) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in CreatedApiKey"));
  }
  return CreatedApiKey{std::move(*key), std::move(*token), std::move(*sender_comp_id),
                       std::move(*endpoints), *capped};
}

Result<Revoked> AuthClient::revoke_api_key(std::string_view key_id, bool allow_self) const {
  if (key_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::InvalidArgument, "api key id must not be empty"));
  }
  std::string path = "/auth/api-keys/" + url_encode(key_id);
  if (allow_self) {
    path += "?allow_self=true";
  }
  auto resp = perform_request("DELETE", path, AuthMode::SessionOrApiKey);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  auto j = parse_json_body(*resp);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "Revoked must be a json object"));
  }
  auto revoked = req_bool(*j, "revoked");
  if (!revoked) {
    return std::unexpected(revoked.error());
  }
  return Revoked{*revoked, std::move(*j)};
}

Result<GatewayToken> AuthClient::gateway_token() {
  auto resp = perform_request("POST", "/auth/gateway-token", AuthMode::SessionOnly);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  if (resp->status_code < 200U || resp->status_code >= 300U) {
    return std::unexpected(make_http_error(*resp));
  }
  auto j = parse_json_body(*resp);
  if (!j) {
    return std::unexpected(j.error());
  }
  if (!j->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::ParseError, "GatewayToken must be a json object"));
  }
  auto token = req_string(*j, "token");
  auto account_id = req_u32(*j, "accountId");
  auto sender_comp_id = req_string(*j, "senderCompId");
  auto expires_at = req_u64(*j, "expiresAt");
  if (!token || !account_id || !sender_comp_id || !expires_at) {
    return std::unexpected(Error::make(ErrorCode::ParseError, "malformed fields in GatewayToken"));
  }
  capture_session_cookie(*resp);
  return GatewayToken{std::move(*token), *account_id, std::move(*sender_comp_id), *expires_at};
}

Result<GuestSession> bootstrap_guest(std::string host, uint16_t port,
                                     const GuestBootstrapOptions& opts,
                                     AuthClient::StreamFactory factory) {
  AuthClient auth = factory ? AuthClient::with_stream_factory(host, port, factory)
                            : AuthClient::https(host, port, opts.tls_config);

  auto user = auth.create_guest();
  if (!user) {
    return std::unexpected(user.error());
  }

  if (opts.role.has_value() || opts.cancel_on_disconnect.has_value()) {
    UpdateAccountBody update_body;
    update_body.role = opts.role;
    update_body.cancel_on_disconnect = opts.cancel_on_disconnect;
    auto updated = auth.update_account(update_body);
    if (!updated) {
      return std::unexpected(updated.error());
    }
    user = std::move(*updated);
  }

  if (opts.deposit_cash.value_or(0LL) != 0LL || opts.deposit_base.value_or(0LL) != 0LL) {
    DepositBody dep_body;
    dep_body.cash = opts.deposit_cash;
    dep_body.base = opts.deposit_base;
    auto dep = auth.deposit(dep_body);
    if (!dep) {
      return std::unexpected(dep.error());
    }
  }

  CreateApiKeyBody key_body;
  key_body.label = opts.key_label.empty() ? "client-bootstrap" : opts.key_label;
  key_body.role = opts.role;
  key_body.ttl_days = opts.key_ttl_days;
  if (!opts.key_scopes.empty()) {
    key_body.scopes = opts.key_scopes;
  }
  auto api_key = auth.create_api_key(key_body);
  if (!api_key) {
    return std::unexpected(api_key.error());
  }

  RestClient rest = factory ? RestClient::with_stream_factory(std::move(host), port, api_key->token,
                                                              std::move(factory))
                            : RestClient::https(std::move(host), port, api_key->token,
                                                opts.tls_config);

  return GuestSession{std::move(auth), std::move(*user), std::move(*api_key), std::move(rest)};
}

}  // namespace xynthex

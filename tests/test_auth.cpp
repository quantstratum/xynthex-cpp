// SPDX-License-Identifier: MIT

#include "mock_stream.hpp"
#include "test_assert.hpp"
#include "xynthex/auth.hpp"

#include <deque>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

std::string http_resp(uint16_t status, std::string_view reason, std::string_view body,
                      std::string_view extra_headers = {},
                      std::string_view content_type = "application/json") {
  std::string out = "HTTP/1.1 " + std::to_string(status) + " " + std::string(reason) + "\r\n";
  if (!content_type.empty()) {
    out += "Content-Type: " + std::string(content_type) + "\r\n";
  }
  out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  out += extra_headers;
  out += "\r\n";
  out += body;
  return out;
}

// RecordingStream captures transmitted bytes into a shared vector before destruction.
class RecordingStream final : public xynthex::ByteStream {
 public:
  RecordingStream(std::string rx_data, std::vector<std::string>& tx_log)
      : tx_log_(tx_log) {
    inner_.push_rx_str(rx_data);
  }

  ~RecordingStream() override { tx_log_.push_back(inner_.tx_str()); }

  xynthex::Result<void> read_exact(std::span<uint8_t> buf) override {
    return inner_.read_exact(buf);
  }
  xynthex::Result<size_t> read_some(std::span<uint8_t> buf) override {
    return inner_.read_some(buf);
  }
  xynthex::Result<void> write_all(std::span<const uint8_t> buf) override {
    return inner_.write_all(buf);
  }
  void close() noexcept override { inner_.close(); }

 private:
  xynthex::test::MockStream inner_;
  std::vector<std::string>& tx_log_;
};

class ScriptedServer {
 public:
  void enqueue(std::string response) { responses_.push_back(std::move(response)); }

  xynthex::AuthClient::StreamFactory factory() {
    return [this]() -> xynthex::Result<std::unique_ptr<xynthex::ByteStream>> {
      if (responses_.empty()) {
        return std::unexpected(
            xynthex::Error::make(xynthex::ErrorCode::ConnectionClosed, "no queued mock response"));
      }
      std::string next = std::move(responses_.front());
      responses_.pop_front();
      return std::make_unique<RecordingStream>(std::move(next), requests);
    };
  }

  std::vector<std::string> requests;

 private:
  std::deque<std::string> responses_;
};

std::string extract_body(std::string_view raw_http) {
  const size_t pos = raw_http.find("\r\n\r\n");
  if (pos == std::string_view::npos) {
    return {};
  }
  return std::string(raw_http.substr(pos + 4U));
}

constexpr std::string_view kGuestUserJson = R"({
  "id": "usr-001",
  "accountId": 100042,
  "senderCompId": "ACC100042",
  "kind": "guest",
  "email": null,
  "displayName": null,
  "role": "retail",
  "cancelOnDisconnect": false,
  "isAdmin": false,
  "expiresAt": 1770086400
})";

constexpr std::string_view kUpdatedUserJson = R"({
  "id": "usr-001",
  "accountId": 100042,
  "senderCompId": "ACC100042",
  "kind": "guest",
  "email": null,
  "displayName": null,
  "role": "market_maker",
  "cancelOnDisconnect": true,
  "isAdmin": false,
  "expiresAt": 1770086400
})";

constexpr std::string_view kCreatedKeyJson = R"({
  "key": {
    "id": "key-abc",
    "user_id": "usr-001",
    "label": "client-bootstrap",
    "prefix": "eyJhbG",
    "suffix": "9z8y",
    "role": "market_maker",
    "scopes": ["trade", "account"],
    "expires_at": 1770086400,
    "revoked_at": null,
    "created_at": 1770000000
  },
  "token": "xyn_secret_token_never_leak",
  "senderCompId": "ACC100042",
  "endpoints": {
    "api_origin": "https://xynthex.quantstratum.com",
    "fix_endpoint": "xynthex.quantstratum.com:9878",
    "sbe_oe_endpoint": "xynthex.quantstratum.com:9879",
    "sbe_md_endpoint": "xynthex.quantstratum.com:9880"
  },
  "capped": true
})";

void test_public_endpoints() {
  ScriptedServer srv;
  srv.enqueue(http_resp(200, "OK", R"({"status":"ok"})"));
  srv.enqueue(http_resp(200, "OK", R"({
    "googleEnabled": true,
    "guestEnabled": true,
    "apiOrigin": "https://xynthex.quantstratum.com",
    "fixEndpoint": "xynthex.quantstratum.com:9878",
    "sbeOeEndpoint": "xynthex.quantstratum.com:9879",
    "sbeMdEndpoint": "xynthex.quantstratum.com:9880"
  })"));
  srv.enqueue(http_resp(200, "OK", R"({"openapi":"3.1.0","info":{"version":"1.2.60"}})"));

  auto client =
      xynthex::AuthClient::with_stream_factory("xynthex.quantstratum.com", 443, srv.factory());

  auto h = client.health();
  CHECK(h.has_value());
  CHECK(h->status == "ok");
  CHECK(srv.requests[0].starts_with("GET /auth/health HTTP/1.1\r\n"));
  CHECK(srv.requests[0].find("User-Agent: xynthex-cpp/0.11.0\r\n") != std::string::npos);
  CHECK(srv.requests[0].find("Authorization:") == std::string::npos);
  CHECK(srv.requests[0].find("Cookie:") == std::string::npos);

  auto cfg = client.config();
  CHECK(cfg.has_value());
  CHECK(cfg->google_enabled);
  CHECK(cfg->guest_enabled);
  CHECK(cfg->api_origin == "https://xynthex.quantstratum.com");
  CHECK(cfg->fix_endpoint == "xynthex.quantstratum.com:9878");
  CHECK(cfg->sbe_oe_endpoint == "xynthex.quantstratum.com:9879");
  CHECK(cfg->sbe_md_endpoint == "xynthex.quantstratum.com:9880");
  CHECK(srv.requests[1].starts_with("GET /auth/config HTTP/1.1\r\n"));

  auto spec = client.openapi();
  CHECK(spec.has_value());
  CHECK((*spec)["openapi"] == "3.1.0");
  CHECK(srv.requests[2].starts_with("GET /auth/openapi.json HTTP/1.1\r\n"));
}

void test_session_lifecycle_and_cookie_handling() {
  ScriptedServer srv;
  srv.enqueue(http_resp(
      201, "Created", kGuestUserJson,
      "Set-Cookie: other=ignore; Path=/\r\n"
      "set-cookie: xynthex_session=sess_token_1; HttpOnly; SameSite=Lax; Path=/; Secure\r\n"));
  srv.enqueue(http_resp(200, "OK", kGuestUserJson));
  srv.enqueue(http_resp(200, "OK", kUpdatedUserJson));
  srv.enqueue(http_resp(200, "OK",
                        R"({"accepted":true,"accountId":100042,"cash":5000000,"base":0})"));
  srv.enqueue(http_resp(
      200, "OK",
      R"({"token":"gw_secret_15m","accountId":100042,"senderCompId":"ACC100042","expiresAt":1770000900})",
      "Set-Cookie: xynthex_session=sess_token_2; HttpOnly; Max-Age=86400\r\n"));
  srv.enqueue(http_resp(200, "OK", R"({"ok":true})",
                        "Set-Cookie: xynthex_session=; Max-Age=0; Path=/\r\n"));

  auto client =
      xynthex::AuthClient::with_stream_factory("xynthex.quantstratum.com", 443, srv.factory());
  CHECK(!client.has_session_cookie());

  // 1. create_guest captures cookie
  auto guest = client.create_guest();
  CHECK(guest.has_value());
  CHECK(client.has_session_cookie());
  CHECK(guest->id == "usr-001");
  CHECK(guest->account_id == 100042U);
  CHECK(guest->sender_comp_id == "ACC100042");
  CHECK(guest->kind == xynthex::UserKind::Guest);
  CHECK(!guest->email.has_value());
  CHECK(!guest->display_name.has_value());
  CHECK(guest->role == xynthex::AccountRole::Retail);
  CHECK(!guest->cancel_on_disconnect);
  CHECK(!guest->is_admin);
  CHECK(guest->expires_at == 1770086400ULL);
  CHECK(srv.requests[0].starts_with("POST /auth/guest HTTP/1.1\r\n"));

  // 2. me sends captured cookie
  auto me = client.me();
  CHECK(me.has_value());
  CHECK(srv.requests[1].find("Cookie: xynthex_session=sess_token_1\r\n") != std::string::npos);

  // 3. update_account sends strict snake_case and omits unset fields
  xynthex::UpdateAccountBody upd;
  upd.role = xynthex::AccountRole::MarketMaker;
  upd.cancel_on_disconnect = true;
  auto updated = client.update_account(upd);
  CHECK(updated.has_value());
  CHECK(updated->role == xynthex::AccountRole::MarketMaker);
  CHECK(updated->cancel_on_disconnect);
  CHECK(srv.requests[2].starts_with("PATCH /auth/account HTTP/1.1\r\n"));
  CHECK(srv.requests[2].find("Content-Type: application/json\r\n") != std::string::npos);
  const auto upd_json = nlohmann::json::parse(extract_body(srv.requests[2]));
  CHECK(upd_json["role"] == "market_maker");
  CHECK(upd_json["cancel_on_disconnect"] == true);
  CHECK(!upd_json.contains("cancelOnDisconnect"));

  // 4. deposit sends snake_case, omits unset `base`
  xynthex::DepositBody dep_body;
  dep_body.cash = 5'000'000LL;
  auto dep = client.deposit(dep_body);
  CHECK(dep.has_value());
  CHECK(dep->accepted);
  CHECK(dep->account_id == 100042U);
  CHECK(dep->cash == 5'000'000LL);
  CHECK(dep->base == 0LL);
  const auto dep_json = nlohmann::json::parse(extract_body(srv.requests[3]));
  CHECK(dep_json["cash"] == 5'000'000LL);
  CHECK(!dep_json.contains("base"));

  // 5. gateway_token refreshes cookie and redacts token in debug string
  auto gw = client.gateway_token();
  CHECK(gw.has_value());
  CHECK(gw->token == "gw_secret_15m");
  CHECK(gw->account_id == 100042U);
  CHECK(gw->sender_comp_id == "ACC100042");
  CHECK(gw->expires_at == 1770000900ULL);
  CHECK(gw->to_debug_string().find("gw_secret_15m") == std::string::npos);
  CHECK(gw->to_debug_string().find("[REDACTED]") != std::string::npos);
  CHECK(srv.requests[4].find("Cookie: xynthex_session=sess_token_1\r\n") != std::string::npos);

  // 6. logout sends refreshed cookie (sess_token_2) and clears cookie on 200
  auto lo = client.logout();
  CHECK(lo.has_value());
  CHECK(lo->ok);
  CHECK(!client.has_session_cookie());
  CHECK(srv.requests[5].find("Cookie: xynthex_session=sess_token_2\r\n") != std::string::npos);

  // 7. Subsequent me() fails client-side with InvalidArgument (no auth)
  auto after_logout = client.me();
  CHECK(!after_logout.has_value());
  CHECK(after_logout.error().code == xynthex::ErrorCode::InvalidArgument);
}

void test_api_key_mode_and_key_management() {
  ScriptedServer srv;
  srv.enqueue(http_resp(200, "OK", R"({
    "keys": [
      {
        "id": "key-legacy",
        "user_id": "usr-001",
        "label": "legacy-bot",
        "prefix": "eyJ0",
        "suffix": "",
        "role": "retail",
        "expires_at": 1780000000,
        "revoked_at": null,
        "created_at": 1760000000
      },
      {
        "id": "key-revoked",
        "user_id": "usr-001",
        "label": "old-admin-bot",
        "prefix": "eyJ1",
        "suffix": "abcd",
        "role": "market_maker",
        "scopes": ["trade", "account"],
        "expires_at": 1780000000,
        "revoked_at": 1765000000,
        "created_at": 1760000000
      }
    ]
  })"));
  srv.enqueue(http_resp(201, "Created", kCreatedKeyJson));
  srv.enqueue(http_resp(200, "OK", R"({"revoked":true})"));
  srv.enqueue(http_resp(200, "OK", R"({"revoked":true})"));

  auto client = xynthex::AuthClient::with_stream_factory("xynthex.quantstratum.com", 443,
                                                         srv.factory(), "secret-account-key");
  CHECK(client.has_api_key());
  CHECK(!client.has_session_cookie());

  // gateway_token is session-only -> rejected in API key mode without network call
  auto gw_err = client.gateway_token();
  CHECK(!gw_err.has_value());
  CHECK(gw_err.error().code == xynthex::ErrorCode::InvalidArgument);
  CHECK(srv.requests.empty());

  // list_api_keys: snake_case fields, omitted scopes defaults to ["trade"]
  auto list = client.list_api_keys();
  CHECK(list.has_value());
  CHECK(list->keys.size() == 2U);
  CHECK(list->keys[0].id == "key-legacy");
  CHECK(list->keys[0].user_id == "usr-001");
  CHECK(list->keys[0].scopes.size() == 1U);
  CHECK(list->keys[0].scopes[0] == xynthex::KeyScope::Trade);
  CHECK(!list->keys[0].revoked_at.has_value());
  CHECK(list->keys[1].scopes.size() == 2U);
  CHECK(list->keys[1].scopes[1] == xynthex::KeyScope::Account);
  CHECK(list->keys[1].revoked_at == 1765000000ULL);
  CHECK(srv.requests[0].find("Authorization: Bearer secret-account-key\r\n") != std::string::npos);

  // create_api_key: snake_case request, mixed camelCase/snake_case response, capped: true
  xynthex::CreateApiKeyBody create_body;
  create_body.label = "client-bootstrap";
  create_body.role = xynthex::AccountRole::MarketMaker;
  create_body.ttl_days = 365ULL;
  create_body.scopes = std::vector<xynthex::KeyScope>{xynthex::KeyScope::Trade,
                                                      xynthex::KeyScope::Account};
  auto created = client.create_api_key(create_body);
  CHECK(created.has_value());
  CHECK(created->capped);
  CHECK(created->token == "xyn_secret_token_never_leak");
  CHECK(created->sender_comp_id == "ACC100042");
  CHECK(created->key.id == "key-abc");
  CHECK(created->key.suffix == "9z8y");
  CHECK(created->endpoints.fix_endpoint == "xynthex.quantstratum.com:9878");
  CHECK(created->endpoints.sbe_oe_endpoint == "xynthex.quantstratum.com:9879");
  CHECK(created->endpoints.sbe_md_endpoint == "xynthex.quantstratum.com:9880");
  CHECK(created->to_debug_string().find("xyn_secret_token_never_leak") == std::string::npos);
  CHECK(created->to_debug_string().find("[REDACTED]") != std::string::npos);
  const auto create_json = nlohmann::json::parse(extract_body(srv.requests[1]));
  CHECK(create_json["label"] == "client-bootstrap");
  CHECK(create_json["role"] == "market_maker");
  CHECK(create_json["ttl_days"] == 365ULL);
  CHECK(!create_json.contains("ttlDays"));
  CHECK(create_json["scopes"].size() == 2U);

  // revoke_api_key without allow_self and with allow_self=true
  auto rev1 = client.revoke_api_key("key/with space");
  CHECK(rev1.has_value());
  CHECK(rev1->revoked);
  CHECK(srv.requests[2].starts_with("DELETE /auth/api-keys/key%2Fwith%20space HTTP/1.1\r\n"));

  auto rev2 = client.revoke_api_key("key-self", true);
  CHECK(rev2.has_value());
  CHECK(rev2->revoked);
  CHECK(srv.requests[3].starts_with("DELETE /auth/api-keys/key-self?allow_self=true HTTP/1.1\r\n"));
}

void test_errors_and_validation() {
  ScriptedServer srv;
  // 409 self-revoke
  srv.enqueue(http_resp(
      409, "Conflict",
      R"({"error":"this request is authenticated with that key; pass allow_self=true to revoke it"})"));
  // 403 missing account scope
  srv.enqueue(http_resp(403, "Forbidden", R"({"error":"api key lacks the account scope"})"));
  // 401 unauthorized
  srv.enqueue(http_resp(401, "Unauthorized", R"({"error":"not signed in"})"));
  // 429 rate limited with Retry-After
  srv.enqueue(http_resp(429, "Too Many Requests", R"({"error":"rate limited"})",
                        "Retry-After: 42\r\n"));
  // 502 non-JSON HTML (nginx deploy)
  srv.enqueue(http_resp(502, "Bad Gateway", "<html><body><h1>502 Bad Gateway</h1></body></html>",
                        {}, "text/html"));
  // 503 non-JSON plain text
  srv.enqueue(http_resp(503, "Service Unavailable", "upstream unavailable\nplease retry", {},
                        "text/plain"));
  // Valid max deposit (10^15)
  srv.enqueue(http_resp(
      200, "OK",
      R"({"accepted":true,"accountId":100042,"cash":1000000000000000,"base":1000000000000000})"));

  auto client = xynthex::AuthClient::with_stream_factory("xynthex.quantstratum.com", 443,
                                                         srv.factory(), "super-secret-bearer-xyz");

  // Client-side deposit validation (must NOT send any HTTP request)
  CHECK(!client.deposit(xynthex::DepositBody{}).has_value());
  CHECK(!client.deposit(xynthex::DepositBody{0LL, 0LL}).has_value());
  CHECK(!client.deposit(xynthex::DepositBody{-1LL, 100LL}).has_value());
  CHECK(!client.deposit(xynthex::DepositBody{100LL, -5LL}).has_value());
  CHECK(!client.deposit(xynthex::DepositBody{xynthex::kMaxDepositQuanta + 1LL, std::nullopt})
             .has_value());
  CHECK(!client.deposit(xynthex::DepositBody{std::nullopt, xynthex::kMaxDepositQuanta + 1LL})
             .has_value());
  CHECK(srv.requests.empty());

  // 409 self-revoke
  auto e409 = client.revoke_api_key("self-key");
  CHECK(!e409.has_value());
  CHECK(e409.error().code == xynthex::ErrorCode::HttpError);
  CHECK(e409.error().detail_code == 409U);
  CHECK(e409.error().message.find("allow_self=true") != std::string::npos);

  // 403 missing account scope
  auto e403 = client.me();
  CHECK(!e403.has_value());
  CHECK(e403.error().code == xynthex::ErrorCode::AuthRejected);
  CHECK(e403.error().detail_code == 403U);
  CHECK(e403.error().message == "api key lacks the account scope");

  // 401 unauthorized (must never leak bearer token)
  auto e401 = client.me();
  CHECK(!e401.has_value());
  CHECK(e401.error().code == xynthex::ErrorCode::AuthRejected);
  CHECK(e401.error().detail_code == 401U);
  CHECK(e401.error().message == "not signed in");
  CHECK(e401.error().message.find("super-secret-bearer-xyz") == std::string::npos);

  // 429 rate limited with Retry-After
  auto e429 = client.list_api_keys();
  CHECK(!e429.has_value());
  CHECK(e429.error().code == xynthex::ErrorCode::HttpError);
  CHECK(e429.error().detail_code == 429U);
  CHECK(e429.error().retry_after == 42ULL);
  CHECK(e429.error().message == "rate limited");

  // 502 non-JSON HTML (no throw, clean Error with bounded snippet)
  auto e502 = client.health();
  CHECK(!e502.has_value());
  CHECK(e502.error().code == xynthex::ErrorCode::HttpError);
  CHECK(e502.error().detail_code == 502U);
  CHECK(e502.error().detail.has_value());
  CHECK(e502.error().detail->find("502 Bad Gateway") != std::string::npos);

  // 503 non-JSON plain text
  auto e503 = client.health();
  CHECK(!e503.has_value());
  CHECK(e503.error().code == xynthex::ErrorCode::HttpError);
  CHECK(e503.error().detail_code == 503U);
  CHECK(e503.error().detail.has_value());
  CHECK(e503.error().detail->find("upstream unavailable") != std::string::npos);

  // Exact kMaxDepositQuanta (10^15) succeeds
  auto max_dep = client.deposit(
      xynthex::DepositBody{xynthex::kMaxDepositQuanta, xynthex::kMaxDepositQuanta});
  CHECK(max_dep.has_value());
  CHECK(max_dep->cash == xynthex::kMaxDepositQuanta);
  CHECK(max_dep->base == xynthex::kMaxDepositQuanta);
}

void test_bootstrap_guest() {
  // Full bootstrap: create_guest -> update_account -> deposit -> create_api_key -> rest.status -> logout
  {
    ScriptedServer srv;
    srv.enqueue(http_resp(201, "Created", kGuestUserJson,
                          "Set-Cookie: xynthex_session=boot_sess_1; HttpOnly; Secure\r\n"));
    srv.enqueue(http_resp(200, "OK", kUpdatedUserJson));
    srv.enqueue(http_resp(200, "OK",
                          R"({"accepted":true,"accountId":100042,"cash":10000000,"base":500})"));
    srv.enqueue(http_resp(201, "Created", kCreatedKeyJson));
    srv.enqueue(http_resp(200, "OK", R"({"runId":"run-1","phase":"open","sealed":false})"));
    srv.enqueue(http_resp(200, "OK", R"({"ok":true})"));

    xynthex::GuestBootstrapOptions opts;
    opts.role = xynthex::AccountRole::MarketMaker;
    opts.cancel_on_disconnect = true;
    opts.deposit_cash = 10'000'000LL;
    opts.deposit_base = 500LL;
    opts.key_label = "my-mm-bot";
    opts.key_ttl_days = 7ULL;

    auto session = xynthex::bootstrap_guest("xynthex.quantstratum.com", 443, opts, srv.factory());
    CHECK(session.has_value());
    CHECK(session->auth.has_session_cookie());
    CHECK(session->user.role == xynthex::AccountRole::MarketMaker);
    CHECK(session->user.cancel_on_disconnect);
    CHECK(session->api_key.token == "xyn_secret_token_never_leak");
    CHECK(session->api_key.capped);

    CHECK(srv.requests.size() == 4U);
    CHECK(srv.requests[0].starts_with("POST /auth/guest HTTP/1.1\r\n"));
    CHECK(srv.requests[1].starts_with("PATCH /auth/account HTTP/1.1\r\n"));
    CHECK(srv.requests[1].find("Cookie: xynthex_session=boot_sess_1\r\n") != std::string::npos);
    CHECK(srv.requests[2].starts_with("POST /auth/deposit HTTP/1.1\r\n"));
    CHECK(srv.requests[3].starts_with("POST /auth/api-keys HTTP/1.1\r\n"));

    // Ready-to-use RestClient works with the minted API key
    auto status = session->rest.status();
    CHECK(status.has_value());
    CHECK(status->run_id == "run-1");

    // Cleanup via auth.logout()
    auto lo = session->auth.logout();
    CHECK(lo.has_value());
    CHECK(lo->ok);
    CHECK(!session->auth.has_session_cookie());
  }

  // Minimal bootstrap (default options): skips PATCH /auth/account and POST /auth/deposit
  {
    ScriptedServer srv;
    srv.enqueue(http_resp(201, "Created", kGuestUserJson,
                          "Set-Cookie: xynthex_session=boot_sess_2; HttpOnly\r\n"));
    srv.enqueue(http_resp(201, "Created", kCreatedKeyJson));

    auto session =
        xynthex::bootstrap_guest("xynthex.quantstratum.com", 443, {}, srv.factory());
    CHECK(session.has_value());
    CHECK(srv.requests.size() == 2U);
    CHECK(srv.requests[0].starts_with("POST /auth/guest HTTP/1.1\r\n"));
    CHECK(srv.requests[1].starts_with("POST /auth/api-keys HTTP/1.1\r\n"));
    const auto key_req = nlohmann::json::parse(extract_body(srv.requests[1]));
    CHECK(key_req["label"] == "client-bootstrap");
    CHECK(key_req["scopes"].size() == 2U);
    CHECK(key_req["scopes"][0] == "trade");
    CHECK(key_req["scopes"][1] == "account");
  }
}

}  // namespace

int main() {
  test_public_endpoints();
  test_session_lifecycle_and_cookie_handling();
  test_api_key_mode_and_key_management();
  test_errors_and_validation();
  test_bootstrap_guest();
  std::cout << "test_auth passed\n";
  return 0;
}

<!-- SPDX-License-Identifier: MIT -->

[![License](https://img.shields.io/badge/license-MIT-blue)](./LICENSE)
[![Release](https://img.shields.io/github/v/release/quantstratum/xynthex-cpp)](https://github.com/quantstratum/xynthex-cpp/releases)
[![Xynthex Server](https://img.shields.io/badge/xynthex%20server-v1.2.83-purple)](https://github.com/quantstratum/xynthex/releases/tag/v1.2.83)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-blue.svg)](./CMakeLists.txt)
[![CMake](https://img.shields.io/badge/cmake-4%2B-064F8C.svg)](./CMakeLists.txt)
[![Stars](https://img.shields.io/github/stars/quantstratum/xynthex-cpp.svg)](https://github.com/quantstratum/xynthex-cpp/stargazers)
[![Issues](https://img.shields.io/github/issues/quantstratum/xynthex-cpp.svg)](https://github.com/quantstratum/xynthex-cpp/issues)
[![PRs](https://img.shields.io/github/issues-pr/quantstratum/xynthex-cpp.svg)](https://github.com/quantstratum/xynthex-cpp/pulls)
[![Live Exchange](https://img.shields.io/badge/live-xynthex.quantstratum.com-brightgreen)](https://xynthex.quantstratum.com)

# xynthex-cpp

Official ISO C++23 client library for [Xynthex](https://github.com/quantstratum/xynthex), the deterministic multi-instrument exchange simulator and live trading laboratory.

`xynthex-cpp` provides wire-accurate, zero-float, RAII clients for all five Xynthex TLS gateways (**REST**, **WebSocket**, **FIX 4.4**, **SBE Order Entry / FIXP**, and **SBE Market Data**) using only the ISO C++23 standard library (`std::expected`), OpenSSL 3, and `nlohmann/json`. Every protocol codec is deterministic, testable over an injectable `ByteStream`, and compiled cleanly under `-Wall -Wextra -Wpedantic -Werror`.

## Server Compatibility

The target Xynthex server version is pinned in [`XYNTHEX_VERSION`](./XYNTHEX_VERSION) and exposed as `xynthex::kXynthexServerVersion`.

| `xynthex-cpp` | Xynthex Server | OpenAPI | SBE Schema | FIX 4.4 |
|---|---|---|---|---|
| `0.11.x` | `1.2.83` | `1.2.83` (25 trading + 12 auth paths) | `22617` v6 / FIXP `2748` v0 | `FIX.4.4` + `77`/`111`/`q`/`r`/`20021` |
| `0.10.x` | `1.2.80` | `1.2.80` (25 trading + 12 auth paths) | `22617` v5 / FIXP `2748` v0 | `FIX.4.4` + `77`/`q`/`r`/`20021` |
| `0.9.x` | `1.2.76` | `1.2.76` (25 trading + 12 auth paths) | `22617` v5 / FIXP `2748` v0 | `FIX.4.4` + `77`/`q`/`r`/`20021` |
| `0.8.x` | `1.2.62` | `1.2.62` (24 trading + 12 auth paths) | `22617` v4 / FIXP `2748` v0 | `FIX.4.4` + `q`/`r`/`20021` |
| `0.7.x` | `1.2.61` | `1.2.61` (24 trading + 12 auth paths) | `22617` v4 / FIXP `2748` v0 | `FIX.4.4` + `q`/`r`/`20021` |
| `0.6.x` | `1.2.37` | `1.2.37` (24 paths) | `22617` v4 / FIXP `2748` v0 | `FIX.4.4` + `q`/`r`/`20021` |
| `0.5.x` | `1.2.20` | `1.2.20` (24 paths) | `22617` v4 / FIXP `2748` v0 | `FIX.4.4` + `q`/`r`/`20021` |
| `0.4.x` | `1.2.12` | `1.2.12` (24 paths) | `22617` v4 / FIXP `2748` v0 | `FIX.4.4` + `q`/`r`/`20021` |
| `0.3.x` | `1.2.1` | `1.2.1` (23 paths) | `22617` v4 / FIXP `2748` v0 | `FIX.4.4` + `q`/`r`/`20021` |
| `0.2.x` | `1.1.4` | `1.1.4` (20 paths) | `22617` v4 / FIXP `2748` v0 | `FIX.4.4` + `q`/`r`/`20021` |
| `0.1.x` | `1.0.12` to `1.0.13` | `1.0.12` (14 paths) | `22617` v3 / FIXP `2748` v0 | `FIX.4.4` |

## Key Features

- **Account & API Key Management + All Five Xynthex TLS Gateways (Xynthex v1.2.83)**:
  - **Account & Auth API** (`xynthex::AuthClient`, `xynthex::bootstrap_guest`): Synchronous HTTP/1.1 (`GET`/`POST`/`PATCH`/`DELETE`) over TLS for `/auth/health`, `/auth/config`, `/auth/openapi.json`, temporary guest onboarding (`create_guest()`, `logout()`), account preferences (`me()`, `update_account()`), test fund deposits (`deposit()` with client-side `0..=10^15` quanta validation), scoped API key lifecycle (`list_api_keys()`, `create_api_key()`, `revoke_api_key(id, allow_self)`), short-lived web gateway tokens (`gateway_token()`), and one-call `bootstrap_guest()` orchestration returning an active `AuthClient`, `UserView`, `CreatedApiKey`, and ready-to-use `RestClient`.
  - **REST API** (`xynthex::RestClient`): Synchronous HTTP/1.1 (`GET`/`POST`/`PUT`/`DELETE`) over TLS for `/auth/config`, `/api/v1/status` (including `StatusAnswer::arbitrage`), `/api/v1/run`, paginated run history (`runs()` -> `GET /api/v1/runs`), instrument definitions (`InstrumentsAnswer::run_id`), L2/L3 order books (`book(id, /*orders=*/true)` decoding per-level `LevelOrder` queues), trades, candles, reference data, marks (`marks(include_greeks)` returning typed `MarksAnswer` with optional `MarkGreeks`), funding, equity, account summary (`account()`, including `ClosedTotals` via `collateral.closed`, `previous_run`, and `SettledRow::at_run_start`), paginated/filtered open positions (`positions()`, `position()` with optional Greeks), full REST order entry (place by `instrument` or `symbol`, iceberg `display_qty`, replace/cancel/query by order ID or client order ID, mass cancel), triggers (list/place/cancel), fills (`fills(from, limit, adl, run_id)` with `FillsAnswer::run_id`), and session management.
  - **WebSocket** (`xynthex::WsClient`): Full RFC 6455 client over WSS with SHA-1/Base64 handshake verification, automatic `Ping`/`Pong` handling, market data and account subscriptions (with opt-in `greeks = true` and `orders = true` / `WsSubscribeOptions` decoding `MarkGreeks`, `WsCollateral`, and per-level L3 `WsBookMessage` queues), session management with optional session takeover (`open_session(..., takeover = true)` / `sessionClosed` with `closeReason: "takenOver"`), order management (`postOnly`/`reduceOnly`/`displayQty`), mass cancel (`massCancel`/`massCancelReport`/`massCancelRejected`), triggers, and report replay.
  - **Local Book & Queue Tracking** (`xynthex::LocalBook`): Deterministic L2/L3 local order book applying REST `BookAnswer`, WebSocket `bookSnapshot`/`bookDelta`, and SBE `BookSnapshot`/`BookDelta`/`BookOrders` (25) with multi-part assembly, `inst_seq` tracking, per-level order queues, and `find_order(order_id)` returning `OrderPlacement` (side, price, queue position, visible qty, and lots ahead).
  - **Composite Trading Actions** (`xynthex::RestTrading`, `xynthex::WsTrading`): Protocol-agnostic planners (`plan_close_position`, `plan_close_all`, `build_tp_sl_tickets`) and full REST + WebSocket parity for `close_position`, `close_all_positions`, multi-session `cancel_all_orders`, `place_tp_sl` with shared OCO group IDs and automatic leg-1 rollback on leg-2 rejection, safe `replace_triggers` (place new reduce-only legs first; keep old triggers intact on rejection), and strictly opt-in `place_triggers_again`.
  - **FIX 4.4** (`xynthex::FixClient`): Full SOH-delimited FIX 4.4 session and application client with `BeginString`/`BodyLength`/`CheckSum` validation, `ACC<account_id>` sender identity, sequence tracking, orders (`ExecInst` `"6"`/`"E"`/`"6 E"`, `MaxFloor` `111`, `OcoGroup` `20021`), cancels, replaces, mass cancel (`OrderMassCancelRequest` `q` / `OrderMassCancelReport` `r`), security lists, and account/liquidation reports.
  - **SBE Order Entry / FIXP** (`xynthex::SbeOeClient`): Binary low-latency order entry using SOFH (`0xEB50`) framing, FIXP session schema `2748` v0 (`Negotiate`/`Establish`/`Sequence`/`Retransmit`/`Terminate`), and Xynthex SBE schema `22617` v6 templates `100..130` (`NewOrder` `execInst` leg bits and `displayQty`, `OrderAccepted` `displayQty`, `PlaceTrigger` and report `positionSide`, `MassCancel` `107`, `MassCancelReport` `130`), with backward-compatible v5/v4/v3 decoding.
  - **SBE Market Data** (`xynthex::SbeMdClient`): Binary market data feed client using 4-byte little-endian length framing and Xynthex SBE schema `22617` v6 templates `1..25` (including `Subscribe.orders` and `BookOrders` `25`).
- **Modern ISO C++23 with Explicit Error Handling**:
  - Built strictly with `CMAKE_CXX_STANDARD 23` and `CMAKE_CXX_EXTENSIONS OFF`.
  - All fallible wire operations return `xynthex::Result<T>` (`std::expected<T, Error>`) carrying a categorized `ErrorCode`, human-readable message, optional numeric `detail_code`, and optional REST error `param` / `detail`, with zero exceptions on protocol wire paths.
  - Strictly clean builds enforced by `-Wall -Wextra -Wpedantic -Werror` across both library targets and unit tests.
- **RAII OpenSSL 3 TLS Transport**:
  - `xynthex::TlsStream` wraps POSIX TCP sockets and OpenSSL 3 behind a movable, non-copyable RAII handle with SNI, hostname verification, configurable CA bundle, and socket timeouts (`TlsConfig::timeout_ms`, default `10000` ms). When a read on a quiet session reaches `TlsConfig::timeout_ms`, `TlsStream`, `FixClient`, `WsClient`, `SbeOeClient`, and `SbeMdClient` return `ErrorCode::Timeout` (`15`) rather than `ErrorCode::TlsError`, keeping the connection open and usable for subsequent reads and writes.
  - All clients consume the abstract `xynthex::ByteStream` interface, enabling deterministic in-memory unit testing without network I/O.
- **Exact Wire Numerics (Zero `double` Arithmetic)**:
  - Fixed-width `Uint128` (`Ticks128`), `Int128` (`Quanta128`), and `Dec128` (128-bit signed mantissa + `uint8_t` scale) preserve bit-exact prices, quantities, cash balances, fees, and Greeks with zero floating-point conversion or rounding drift.
- **Unified S1 Reason Codes (`0..36`) & Cancel Reasons (`0..12`)**:
  - `xynthex::ReasonCode` maps all 37 Xynthex S1 rejection and status codes (`UnknownInstrument` = 0 through `PositionSide` = 35 and `ReasonCode::InvalidDisplayQty` = 36) consistently across REST, WebSocket, FIX 4.4, SBE-OE, and SBE-MD, with `reason_code_name()`, `to_string()`, and `reason_code_from_u16()` helpers, alongside `CancelReason` (`0..12`, including `ReduceOnly = 10`, `Expired = 11`, and `PriceBand = 12`) and `TriggerReject` (`0..8`, including `PositionSide = 8`).

## Architecture

```mermaid
flowchart LR
    App["C++23 Strategy / Bot"] --> Auth["AuthClient\n(/auth/* + Cookie / Bearer)"]
    App --> Rest["RestClient\n(HTTP/1.1 + TLS)"]
    App --> Ws["WsClient\n(RFC 6455 WSS + JSON)"]
    App --> Fix["FixClient\n(FIX 4.4 SOH + TLS)"]
    App --> SbeOe["SbeOeClient\n(SOFH + FIXP 2748 v0\n+ SBE 22617 v6)"]
    App --> SbeMd["SbeMdClient\n(4B LE + SBE 22617 v6)"]

    Auth --> Tls["TlsStream / ByteStream\n(RAII OpenSSL 3)"]
    Rest --> Tls
    Ws --> Tls
    Fix --> Tls
    SbeOe --> Tls
    SbeMd --> Tls

    Tls -->|":443 HTTPS / WSS"| Edge["xynthex.quantstratum.com\n(Xynthex TLS Edge)"]
    Tls -->|":9878 FIX 4.4 TLS"| Edge
    Tls -->|":9879 SBE-OE TLS"| Edge
    Tls -->|":9880 SBE-MD TLS"| Edge
```

## Headers & Components

| Header | Primary Types & Functions | Role |
|---|---|---|
| [`xynthex/types.hpp`](./include/xynthex/types.hpp) | `ErrorCode`, `Error`, `Result<T>`, `Uint128`, `Int128`, `Dec128`, `ReasonCode`, `CancelReason`, `MassCancelScope`, `MassCancelSide`, `MassCancelOutcome`, `Side`, `OrdType`, `TimeInForce`, `CancelOnDisconnect`, `SubScope`, `parse_u64`, `parse_i64` | Core vocabulary types, exact 128-bit numerics, S1 reason codes (`0..36`), cancel reasons (`0..12`), and wire enum helpers |
| [`xynthex/tls.hpp`](./include/xynthex/tls.hpp) | `ByteStream`, `TlsConfig`, `TlsStream` | Abstract synchronous stream interface and RAII OpenSSL 3 TLS transport with SNI and verification |
| [`xynthex/rest.hpp`](./include/xynthex/rest.hpp) | `RestClient`, `AuthConfig`, `StatusAnswer`, `ArbitragePackages`, `RunAnswer`, `RunRow`, `RunsAnswer`, `InstrumentDefinition`, `InstrumentsAnswer`, `BookAnswer`, `MarkGreeks`, `Mark`, `MarksAnswer`, `AccountAnswer`, `AccountPreviousRun`, `PositionsQuery`, `PositionsAnswer`, `PositionAnswer`, `PositionView`, `ClosedTotals`, `CollateralTotals`, `Liquidation`, `SettledRow`, `Greeks`, `PositionGreeks`, `UnderlyingGreeks`, `OrderAnswer`, `MassCancelAnswer`, `OrderView`, `FillsAnswer`, `SessionAnswer`, `NewOrderBody`, `ReplaceBody`, `PlaceTriggerBody`, `CandleQuery`, `url_encode` | Synchronous HTTP/1.1 + TLS client for `/auth/config` and `/api/v1/*` market data, marks (with optional `includeGreeks=true`), run history (`runs()`), account (including `collateral.closed`), positions, order entry (by `instrument` or `symbol`), trigger, fill (`fills(..., adl, run_id)`), and session endpoints |
| [`xynthex/auth.hpp`](./include/xynthex/auth.hpp) | `AuthClient`, `bootstrap_guest`, `GuestBootstrapOptions`, `GuestSession`, `AccountRole`, `KeyScope`, `UserKind`, `AuthHealth`, `PublicEndpoints`, `UserView`, `ApiKeyRecord`, `ApiKeyList`, `CreatedApiKey`, `GatewayToken`, `DepositAccepted`, `LoggedOut`, `Revoked`, `UpdateAccountBody`, `CreateApiKeyBody`, `DepositBody`, `kMaxDepositQuanta` | Account, session cookie, deposit, and scoped API key client for `/auth/*` plus one-call guest bootstrap |
| [`xynthex/ws.hpp`](./include/xynthex/ws.hpp) | `WsClient`, `WsFrame`, `WsCloseInfo`, `WsCollateral`, `WsServerFrame`, `WsServerFrameKind`, `WsNewOrder`, `WsCancelOrder`, `WsReplaceOrder`, `WsPlaceTrigger` | RFC 6455 framing/handshake and typed Xynthex JSON WebSocket market-data and order-entry client (including opt-in option Greeks) |
| [`xynthex/trading.hpp`](./include/xynthex/trading.hpp) | `RestTrading`, `WsTrading`, `ReadRetryConfig`, `plan_close_position`, `plan_close_all`, `build_tp_sl_tickets`, `CloseSkipReason`, `CloseOrderTicket`, `SkippedPosition`, `CloseAllPlan`, `TriggerTicket`, `TpSlRequest`, `ClosePositionResult`, `CloseAllResult`, `CancelAllResult`, `TpSlResult`, `ReplaceTriggersResult`, `PlaceAgainGroupResult` | Protocol-agnostic close/TP-SL planners and 6 composite trading actions over both REST and WebSocket |
| [`xynthex/fix.hpp`](./include/xynthex/fix.hpp) | `FixClient`, `FixMessage`, `FixMsgKind`, `FixLogonAck`, `FixExecutionReport`, `FixMassCancelReport`, `FixNewOrderSingle`, `FixCancelOrder`, `FixReplaceOrder`, `FixMassCancelRequest` | FIX 4.4 frame codec, checksum validation, session state, and typed execution/report decoders |
| [`xynthex/sbe.hpp`](./include/xynthex/sbe.hpp) | `SbeOeClient`, `SbeMdClient`, `SbeHeader`, `FixpMessage`, `SbeMdMessage`, `SbeOeMessage`, `SbeBookOrders`, `SbeMassCancel`, `SbeMassCancelReport`, `encode_sofh_frame`, `encode_le4_frame` | SOFH and 4-byte LE framing, FIXP schema `2748` v0, SBE-MD (`1..25`), and SBE-OE (`100..130`) codecs |
| [`xynthex/book.hpp`](./include/xynthex/book.hpp) | `LocalBook`, `OrderPlacement` | Local L2/L3 order book tracker for REST, WebSocket, and SBE feeds with queue position & lots-ahead lookup |
| [`xynthex/xynthex.hpp`](./include/xynthex/xynthex.hpp) | Umbrella include | Convenience header including all public `xynthex-cpp` headers |

## Live Public Instance & Endpoints

A live public Xynthex venue is hosted at **[https://xynthex.quantstratum.com](https://xynthex.quantstratum.com)**. Sign in with Google OIDC or create a 24-hour guest account in the web terminal to issue a unified Ed25519 API key that authenticates across all five gateways.

| Gateway / Route | Endpoint | Framing & Transport | Auth | Frame Limit |
|---|---|---|---|---|
| **Auth Config** | `https://xynthex.quantstratum.com/auth/config` | HTTP/1.1 over TLS | Public (no token) | HTTP response |
| **REST API** | `https://xynthex.quantstratum.com/api/v1/*` | HTTP/1.1 over TLS (`Content-Length` / chunked) | `Authorization: Bearer <api_key>` | HTTP response |
| **WebSocket** | `wss://xynthex.quantstratum.com/ws` | RFC 6455 WSS, UTF-8 JSON frames | `hello.token = <api_key>` within 5s | 64 KiB client / 4 MiB server default |
| **FIX 4.4 Order Entry** | `xynthex.quantstratum.com:9878` | FIX 4.4 SOH (`0x01`) over TLS | `SenderCompID=ACC<id>`, `Username(553)`, `Password(554)=<api_key>` | FIX `BodyLength(9)` |
| **SBE Order Entry (FIXP)** | `xynthex.quantstratum.com:9879` | 6-byte SOFH (`0xEB50`) + FIXP `2748` v0 + SBE `22617` v6 | `Credentials (100)` in `Negotiate` and `Establish` | 4,096 bytes (`kSbeOeMaxFrameBytes`) |
| **SBE Market Data** | `xynthex.quantstratum.com:9880` | 4-byte LE length prefix + SBE `22617` v6 | `MdLogon (1)` with `<api_key>` within 5s | 65,536 bytes (`kSbeMdMaxFrameBytes`) |

## Exact Units & Wire Numeric Model

Xynthex never uses IEEE 754 floating-point numbers on wire or ledger paths. `xynthex-cpp` mirrors the exchange's exact integer and fixed-point representations:

- **`Uint128` (`Ticks128`)**: Unsigned 128-bit integer (`lo: uint64_t`, `hi: uint64_t`) used for discrete price ticks (`BookLevel::price`, `WsNewOrder::price`, `SbeNewOrder::price`, `SbeTrade::price`). Supports exact decimal string parsing (`Uint128::from_string`) and formatting (`to_string`).
- **`Int128` (`Quanta128`)**: Signed two's-complement 128-bit integer (`lo: uint64_t`, `hi: int64_t`) used for signed cash deltas, cumulative cash, and fees (`SbeOrderHeader::cum_cash`, `SbeFill::fee`, `SbeAdlClose::cash`).
- **`Dec128`**: Signed 128-bit fixed-point decimal (`lo: uint64_t`, `hi: int64_t`, `scale: uint8_t`) representing `mantissa * 10^(-scale)`. Used for `xyz_quantum`, contract sizes, tick/lot increments, strikes, marks, funding rates, index values, and settlement prices.
- **Lot Quantities (`uint64_t`)**: Order sizes, book level depths, fills, and open interest are exact integer lot counts. Query `GET /api/v1/run` or `GET /api/v1/instruments` (or inspect `cash_decimals` and `xyz_quantum` in the logon acknowledgements) to convert between wire ticks/lots and human display decimals.

## Authentication & Google Sign-In Flow

`AuthClient` supports both **session cookie** authentication (for temporary guest accounts created programmatically via `create_guest()` or `bootstrap_guest()`) and **Bearer API key** authentication (`account` scope) for persistent accounts.

### Persistent Accounts (Google OIDC)

Google OIDC sign-in (`/auth/google/login` and `/auth/google/callback`) is browser-only because it requires interactive consent with Google. To automate a persistent Google-backed account in C++:

1. Sign in with Google at **[https://xynthex.quantstratum.com](https://xynthex.quantstratum.com)** in your browser.
2. Open **Account -> API Keys** and create a key with the `account` scope (add `trade` if the same key will also trade).
3. Pass that key to `xynthex::AuthClient::with_api_key("xynthex.quantstratum.com", 443, api_key)` to manage preferences, deposit test funds, and rotate or revoke keys programmatically.

### Web Action Parity (Phase 1 & Phase 2)

| Phase | Web App Action | Transport / Route | `xynthex-cpp` Call |
|---|---|---|---|
| Phase 1 | Check auth service liveness | `GET /auth/health` | `auth.health()` |
| Phase 1 | Discover public endpoints & auth modes | `GET /auth/config` | `auth.config()` |
| Phase 1 | Fetch Auth OpenAPI 3.1 schema | `GET /auth/openapi.json` | `auth.openapi()` |
| Phase 1 | Continue as Guest (24h account) | `POST /auth/guest` | `auth.create_guest()` or `xynthex::bootstrap_guest(...)` |
| Phase 1 | Sign Out (deletes guest & revokes keys) | `POST /auth/logout` | `auth.logout()` |
| Phase 1 | View signed-in profile | `GET /auth/me` | `auth.me()` |
| Phase 1 | Change role or Cancel-on-Disconnect | `PATCH /auth/account` | `auth.update_account(UpdateAccountBody{...})` |
| Phase 1 | Deposit test USDC / XYZ funds | `POST /auth/deposit` | `auth.deposit(DepositBody{...})` |
| Phase 1 | List API keys | `GET /auth/api-keys` | `auth.list_api_keys()` |
| Phase 1 | Create scoped API key | `POST /auth/api-keys` | `auth.create_api_key(CreateApiKeyBody{...})` |
| Phase 1 | Revoke API key | `DELETE /auth/api-keys/{id}` | `auth.revoke_api_key(id, allow_self)` |
| Phase 1 | Mint 15-minute web gateway token | `POST /auth/gateway-token` | `auth.gateway_token()` (session only) |
| Phase 1 | Place / replace / cancel orders | `POST`/`PUT`/`DELETE /api/v1/orders` | `rest.place_order(...)`, `rest.replace_order_by_id(...)`, `rest.cancel_order_by_id(...)` |
| Phase 1 | Inspect account, positions & fills | `GET /api/v1/account`, `/positions`, `/fills` | `rest.account()`, `rest.positions(...)`, `rest.fills(...)` |
| Phase 2 | Plan single position close (pure) | Local | `xynthex::plan_close_position(pos, inst_meta, split_oversize)` |
| Phase 2 | Plan close-all sweep (pure) | Local | `xynthex::plan_close_all(positions, instruments, filter, split_oversize)` |
| Phase 2 | Build TP/SL trigger tickets (pure) | Local | `xynthex::build_tp_sl_tickets(TpSlRequest{...})` |
| Phase 2 | Close single position at market | REST & WS | `rest_trading.close_position(...)` / `ws_trading.close_position(...)` |
| Phase 2 | Close all derivative positions at market | REST & WS | `rest_trading.close_all_positions(...)` / `ws_trading.close_all_positions(...)` |
| Phase 2 | Cancel all account orders (multi-session) | REST & WS | `rest_trading.cancel_all_orders(...)` / `ws_trading.cancel_all_orders(...)` |
| Phase 2 | Place 1-leg or 2-leg OCO TP/SL triggers | REST & WS | `rest_trading.place_tp_sl(...)` / `ws_trading.place_tp_sl(...)` |
| Phase 2 | Replace triggers (place new first, then cancel old) | REST & WS | `rest_trading.replace_triggers(...)` / `ws_trading.replace_triggers(...)` |
| Phase 2 | Re-place lost triggers (strictly opt-in) | REST & WS | `rest_trading.place_triggers_again(...)` / `ws_trading.place_triggers_again(...)` |

#### Trigger & OCO Venue Rules

- **Session ownership**: A trigger can only be cancelled from the same session that placed it (the REST session if placed via REST, or the WebSocket session that placed it).
- **OCO semantics**: The `oco` field is a shared OCO group identifier across sibling legs (`0` or omitted for a lone trigger; equal to the first leg's `clOrdId` for a 2-leg TP/SL pair). Only a firing leg causes the venue to cancel the rest of the OCO group; manually cancelling one leg of an OCO pair does **not** cancel the other leg.
- **Opt-in re-placement**: `place_triggers_again` is strictly opt-in and never runs automatically.

## Hedge Mode

In hedge mode, a trading account can hold separate `long` and `short` legs on the same derivative instrument simultaneously (spot has no legs). Switch modes while flat with no live derivative orders or triggers, then pass `position_side` on derivative orders and triggers across REST, WebSocket, FIX 4.4 (tag `77=O`/`C`), and SBE schema `22617` v5 (`execInst` bits `4`/`8` and `positionSide`):

```cpp
auto mode = rest.set_position_mode(xynthex::PositionMode::Hedge);
if (!mode) {
  if (auto why = xynthex::position_mode_reject_reason(mode.error())) {
    // OpenPosition, LiveOrder, OpenTrigger, or UnknownAccount (HTTP 409)
  }
}

xynthex::NewOrderBody open_short{};
open_short.cl_ord_id = 501;
open_short.symbol = "XYZ-PERP";
open_short.side = xynthex::Side::Sell;
open_short.qty = 1;
open_short.ord_type = xynthex::OrdType::Market;
open_short.position_side = xynthex::PositionSide::Short;
auto res = rest.place_order(open_short);
```

## Option Greeks

Xynthex 1.2.80 computes undiscounted Black-76 option Greeks on demand across three interfaces (all opt-in, off by default):

1. **REST Marks (`GET /api/v1/marks?includeGreeks=true`)**: Pass `true` to `rest.marks(true)` to receive `std::optional<MarkGreeks>` (`forward`, optional `iv`, `delta`, `gamma`, `vega`, `theta`) on each option `Mark` (`iv` is absent at the intrinsic limit; non-options have `std::nullopt`). Calling `rest.marks()` omits `includeGreeks`.
2. **REST Positions (`GET /api/v1/positions?includeGreeks=true` and `GET /api/v1/positions/{positionId}?includeGreeks=true`)**: Set `PositionsQuery::include_greeks = true` for `rest.positions(q)` (or pass `true` to `rest.position(id, true)`) to receive per-position `PositionGreeks` (`unit` and `position`) and portfolio-level `UnderlyingGreeks`.
3. **WebSocket Subscriptions (`subscribe(..., /*greeks=*/true)`)**: Pass `greeks = true` when subscribing to `SubScope::Instruments`, `SubScope::All`, or `SubScope::Account` (omitted from the wire frame when `false`). Incoming `mark` frames populate `frame->mark_greeks`, and incoming `collateral` and `accountSnapshot` frames populate `frame->collateral->positions[i].greeks` and `frame->collateral->greeks`.

```cpp
// 1. REST marks with Greeks
if (auto marks = rest.marks(/*include_greeks=*/true)) {
  for (const auto& m : marks->marks) {
    if (m.greeks.has_value()) {
      std::cout << "inst=" << m.instrument << " delta=" << m.greeks->delta << '\n';
    }
  }
}

// 2. REST positions with Greeks
xynthex::PositionsQuery pq{};
pq.include_greeks = true;
if (auto pos = rest.positions(pq)) {
  for (const auto& ug : pos->greeks) {
    std::cout << ug.underlying << " portfolio delta=" << ug.delta << '\n';
  }
}

// 3. WebSocket market data and account subscriptions with Greeks
(void)ws->subscribe(1U, xynthex::SubScope::All, /*greeks=*/true);
(void)ws->subscribe(2U, xynthex::SubScope::Account, /*greeks=*/true);
```

## Iceberg Orders & Book by Orders

Xynthex 1.2.83 adds iceberg orders (ADR 0031) and level-3 book-by-orders market data (ADR 0032):

- **Iceberg Orders (`displayQty` / `MaxFloor` `111`)**: Resting `limit` `gtc` orders may specify a visible tranche size (`display_qty` on `NewOrderBody`, `WsNewOrder`, and `SbeNewOrder`, or `max_floor` tag `111` on `FixNewOrderSingle` / `FixReplaceOrder`). The hidden quantity is omitted from public market data and replenished at the back of the price level's queue when the visible tranche fills. Invalid display quantities are rejected with `ReasonCode::InvalidDisplayQty` (`36`).
- **Book by Orders (L3 Queues)**: Opt in to receive each level's resting order queue (first to trade first) via:
  - **REST**: `rest.book(instrument_id, /*orders=*/true)` (`GET /api/v1/book/{id}?orders=true`)
  - **WebSocket**: `ws.subscribe(id, SubScope::Instruments, insts, WsSubscribeOptions{.orders = true})` (omits `"orders"` unless `true`)
  - **SBE Market Data**: `md.subscribe(req_id, SubScope::Instruments, insts, /*orders=*/true)` (schema `22617` v6 `Subscribe.orders` = `1`), receiving `SbeBookOrders` (template `25`) after each `SbeBookSnapshot` and `SbeBookDelta`.
- **Local Queue Tracking (`xynthex::LocalBook`)**: Feed REST `BookAnswer`, WS `bookSnapshot`/`bookDelta`, or SBE `BookSnapshot`/`BookDelta`/`BookOrders` into `LocalBook` and call `book.find_order(order_id)` to query an order's exact `OrderPlacement` (side, price, 0-based queue position, visible qty, and lots ahead).

```cpp
// Place an iceberg order over REST
xynthex::NewOrderBody iceberg{};
iceberg.cl_ord_id = 701;
iceberg.symbol = "XYZ-PERP";
iceberg.side = xynthex::Side::Buy;
iceberg.qty = 10;
iceberg.ord_type = xynthex::OrdType::Limit;
iceberg.price = xynthex::Uint128::from_u64(3001);
iceberg.tif = xynthex::TimeInForce::Gtc;
iceberg.display_qty = 2;
auto ans = rest.place_order(iceberg);

// Fetch L3 book and inspect queue placement
if (auto snap = rest.book(42U, /*orders=*/true)) {
  xynthex::LocalBook book(42U);
  (void)book.apply_rest_book(*snap);
  if (auto placement = book.find_order(5001ULL)) {
    std::cout << "pos=" << placement->position
              << " lots_ahead=" << placement->lots_ahead << '\n';
  }
}
```

## Installation

### Requirements

- ISO C++23 compiler (GCC 13+, Clang 17+, or Apple Clang 21+)
- CMake 3.25+ (CMake 4+ supported) and Ninja (or Make)
- OpenSSL 3 (`libssl-dev` on Debian/Ubuntu, `openssl@3` via Homebrew on macOS)
- `nlohmann/json` 3.11+ (detected automatically via `find_package`, or fetched via CMake `FetchContent` if not installed locally)

### System Dependencies

```sh
# Debian / Ubuntu
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build libssl-dev nlohmann-json3-dev

# macOS (Homebrew)
brew install cmake ninja openssl@3 nlohmann-json
```

### Option 1: CMake `FetchContent` (Recommended, pinned to `v0.11.2`)

```cmake
include(FetchContent)
FetchContent_Declare(
  xynthex_cpp
  GIT_REPOSITORY https://github.com/quantstratum/xynthex-cpp.git
  GIT_TAG v0.11.2
  GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(xynthex_cpp)

target_link_libraries(my_strategy PRIVATE xynthex::xynthex)
```

### Option 2: Git Submodule

```sh
git submodule add https://github.com/quantstratum/xynthex-cpp.git third_party/xynthex-cpp
git -C third_party/xynthex-cpp checkout v0.11.2
```

Then in your `CMakeLists.txt`:

```cmake
set(XYNTHEX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/xynthex-cpp)
target_link_libraries(my_strategy PRIVATE xynthex::xynthex)
```

## Quick Start

All examples include `<xynthex/xynthex.hpp>` and handle errors explicitly via `xynthex::Result<T>` (`std::expected<T, xynthex::Error>`).

### 0. Guest Bootstrap & Account Management (`bootstrap_guest` / `AuthClient`)

```cpp
#include <xynthex/xynthex.hpp>
#include <iostream>

int main() {
  xynthex::GuestBootstrapOptions opts;
  opts.role = xynthex::AccountRole::MarketMaker;
  opts.cancel_on_disconnect = true;
  opts.deposit_cash = 10'000'000'000LL;  // 10,000 USDC in 10^-6 quanta
  opts.key_label = "cpp-quickstart";

  auto session = xynthex::bootstrap_guest("xynthex.quantstratum.com", 443, opts);
  if (!session) {
    std::cerr << "bootstrap_guest failed: " << session.error().message << '\n';
    return 1;
  }

  std::cout << "Guest account " << session->user.sender_comp_id << " ready ("
            << session->api_key.to_debug_string() << ")\n";

  if (auto acct = session->rest.account()) {
    std::cout << "Positions: " << acct->position_count << '\n';
  }

  // Optional: manage keys with the minted account-scoped API key.
  auto key_auth = xynthex::AuthClient::with_api_key("xynthex.quantstratum.com", 443,
                                                    session->api_key.token);
  if (auto keys = key_auth.list_api_keys()) {
    std::cout << "Active API keys: " << keys->keys.size() << '\n';
  }

  // Warning: logging out a guest deletes the temporary account and revokes its keys.
  (void)session->auth.logout();
}
```

### 1. REST API (`RestClient`)

On HTTP `429 Too Many Requests` responses (both read and order write routes), `RestClient` parses whole non-negative integer `Retry-After` seconds into `Error::retry_after` (`std::optional<uint64_t>`). `Error::retry_after` is `std::nullopt` when the header is absent, not a whole non-negative integer (for example an HTTP-date, float, negative, or non-numeric value), or when the HTTP status is anything other than `429`.

```cpp
#include <xynthex/xynthex.hpp>
#include <iostream>

int main() {
  auto client = xynthex::RestClient::https("xynthex.quantstratum.com", 443, "your-ed25519-api-key");

  auto cfg = client.auth_config();
  if (!cfg) {
    std::cerr << "auth_config failed: " << cfg.error().message << '\n';
    return 1;
  }

  auto status = client.status();
  auto instruments = client.instruments("active");
  auto book = client.book(1);
  if (status && instruments && book) {
    std::cout << "Run " << status->run_id << " (" << status->phase << "), "
              << instruments->instruments.size() << " active, "
              << book->bids.size() << " bids\n";
  }
}
```

### 1b. Composite Trading Actions (`RestTrading` / `WsTrading`)

`GET /api/v1/positions` and other account read routes can answer HTTP `503` with reason `IngressFull:hub` until the account's first view is ready, which takes about 1 second for a newly created account and about 3 seconds after a run change. `RestTrading` automatically retries its read calls (`positions`, `instruments`, `orders`, `session`) on `503` `IngressFull` using exponential backoff (`ReadRetryConfig`: defaults `initial_delay_ms = 200`, `max_delay_ms = 1000`, `max_wait_ms = 5000`; configurable via the `RestTrading` constructor or `set_read_retry()`). Only reads are retried: order, cancel, and trigger writes are never retried. When `max_wait_ms` is exhausted, the original `Error` is returned with `detail_code == 503` and the server reason preserved.

```cpp
#include <xynthex/xynthex.hpp>
#include <iostream>

int main() {
  xynthex::GuestBootstrapOptions opts;
  opts.deposit_cash = 10'000'000'000LL;  // 10,000 USDC in 10^-6 quanta
  opts.key_label = "cpp-composite-quickstart";

  auto session = xynthex::bootstrap_guest("xynthex.quantstratum.com", 443, opts);
  if (!session) {
    std::cerr << "bootstrap_guest failed: " << session.error().message << '\n';
    return 1;
  }

  xynthex::RestTrading trading(session->rest, 1000ULL);

  // Cancel all resting orders across own session (mass cancel) and other sessions.
  if (auto cancelled = trading.cancel_all_orders()) {
    std::cout << "Mass cancelled: " << cancelled->mass_cancelled_count
              << ", individual cancelled: " << cancelled->individual_cancelled.size() << '\n';
  }

  // Close all open derivative positions at market (skips flat and spot positions).
  if (auto closed = trading.close_all_positions()) {
    std::cout << "Close orders sent: " << closed->sent.size()
              << ", skipped: " << closed->skipped.size() << '\n';
  }

  // Place a 2-leg OCO TP/SL pair (shared oco = first leg cl_ord_id; rolls back leg 1 if leg 2 fails).
  auto tpsl = trading.place_tp_sl(xynthex::TpSlRequest{
      .instrument = 1U,
      .position_lots = 10,
      .tp_level = xynthex::Uint128::from_u64(11000ULL),
      .sl_level = xynthex::Uint128::from_u64(9000ULL),
      .source = xynthex::TriggerSource::Mark,
  });
  if (tpsl && !tpsl->placed.empty()) {
    std::cout << "Placed " << tpsl->placed.size()
              << " trigger(s), OCO group=" << tpsl->oco_group << '\n';
  }

  // Clean up the temporary guest account and revoke its API keys.
  (void)session->auth.logout();
}
```

### 2. WebSocket Market Data & Order Entry (`WsClient`)

The venue closes any WebSocket that does not answer a `Ping` with a `Pong` within three heartbeat intervals (`HeartbeatTimeout`; the interval is reported in `welcome.heartbeatMs`). On real TLS sockets, `WsClient` runs a background reader thread that automatically replies `Pong` to incoming `Ping` frames even when the application is not calling `read_server_frame()`, queues decoded server frames for `read_server_frame()`, and marks the session closed as soon as the peer sends a `Close` frame or drops the connection so subsequent sends return `ErrorCode::ConnectionClosed`. On a quiet session, `read_server_frame()` returns `ErrorCode::Timeout` when `TlsConfig::timeout_ms` (default 10,000 ms) elapses and the session remains open and usable.

During a silent network cut (where the network stops carrying data without closing the TCP connection), sends continue to return success because the write only queues bytes in the local TCP/TLS buffer. A send that returns success does **not** prove that an order or request arrived at the venue; only the venue's reply (such as an order acknowledgement or execution report) does. To detect a silent cut, track the time since the last frame received from the server (heartbeats and `Ping` frames included): if nothing arrives for three heartbeat intervals as announced by the server (`3 * welcome.heartbeatMs`; about 3 seconds with the current venue, which announces `1000 ms`), treat the connection as dead, close the client, and reconnect.

The unread server-frame queue is bounded by `max_queue`, which defaults to `xynthex::kDefaultWsMaxQueue` (`4096`) and can be configured via `WsClient::connect(host, port, path, tls_config, max_queue)` or `WsClient::from_stream(stream, max_queue)`. If the application reads more slowly than messages arrive and the queue reaches `max_queue`, `WsClient` clears the queued frames to keep memory bounded, closes the connection, and returns `ErrorCode::SlowConsumer` (`16`) on the next `read_server_frame()` and on every later send. An application that reads continuously will not hit this limit.

When the server closes the connection with an RFC 6455 `Close` frame, `read_server_frame()` returns `ErrorCode::ConnectionClosed` with the status code and reason included in the error message, and `ws->close_info()` returns `std::optional<WsCloseInfo>` containing the parsed `code` and `reason` (or `std::nullopt` if the `Close` frame was empty or the peer dropped the connection without sending one). Inspect `ws->close_info()` before reconnecting: do **not** reconnect automatically after close code `4003` (for example `NotAuthorized:revoked` or `NotAuthorized:expired`), because the API key is no longer valid and repeated reconnect attempts will keep failing until credentials are rotated.

```cpp
#include <xynthex/xynthex.hpp>
#include <array>
#include <iostream>

int main() {
  auto ws = xynthex::WsClient::connect("xynthex.quantstratum.com", 443, "/ws");
  if (!ws) return 1;
  if (auto welcome = ws->hello("your-ed25519-api-key"); !welcome) return 1;

  constexpr std::array<uint32_t, 1> insts{1};
  (void)ws->subscribe(1, xynthex::SubScope::Instruments, insts);
  (void)ws->open_session(2, xynthex::CancelOnDisconnect::On);
  (void)ws->new_order(xynthex::WsNewOrder{
      .req_id = 10, .cl_ord_id = 1001, .instrument = 1, .side = xynthex::Side::Buy,
      .qty = 5, .ord_type = xynthex::OrdType::Limit,
      .price = xynthex::Uint128::from_u64(10000), .tif = xynthex::TimeInForce::Gtc,
  });

  if (auto frame = ws->read_server_frame()) {
    std::cout << "WS frame: " << frame->type << '\n';
  }
  ws->close();
}
```

### 3. FIX 4.4 Order Entry (`FixClient`)

Keeping a FIX 4.4 session alive is the application's responsibility: `FixClient` does not spawn a background heartbeat thread or read in the background. Because `FixClient` does not read in the background, after the venue closes a connection, sends keep returning without an error until the application reads the close. Likewise, during a silent network cut (where the network stops carrying data without closing the TCP connection), `read_message()` returns `ErrorCode::Timeout` while sends keep returning success. A send that returns success does **not** prove that an order arrived at the venue; only the venue's answer (such as an `ExecutionReport`) does. To detect a silent cut, track the elapsed time since any FIX message was last received from the server (heartbeats and `TestRequest` messages included): if nothing arrives for about three heartbeat intervals (`3 * ack->heartbeat_int`, about 90 seconds for the default 30-second `HeartBtInt`), treat the connection as dead, close the client, and reconnect. Call `fix->heartbeat()` at least once within the `HeartBtInt (108)` interval negotiated in `logon()` (returned in `ack->heartbeat_int`, default 30 seconds) whenever no other outbound message is sent; otherwise the server sends a `TestRequest (35=1)` and closes the session after roughly two intervals. If your read loop receives `FixMsgKind::TestRequest`, reply with `fix->heartbeat(msg->get(112).value_or(""))`.

```cpp
#include <xynthex/xynthex.hpp>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <thread>

int main() {
  auto fix = xynthex::FixClient::connect("xynthex.quantstratum.com", 9878, 10001);
  if (!fix) return 1;
  auto ack = fix->logon("your-ed25519-api-key", 30, true, true);
  if (!ack) return 1;

  // Send Symbol (55) without a hardcoded SecurityID (48), or match both from
  // SecurityList (35=y), so instrument IDs never conflict across runs.
  (void)fix->new_order_single(xynthex::FixNewOrderSingle{
      .cl_ord_id = 1001, .symbol = "XYZ-USDC", .security_id = std::nullopt,
      .side = xynthex::Side::Buy, .order_qty = 5, .ord_type = '2',
      .price = "100.00", .time_in_force = '1',
  });

  if (auto msg = fix->read_message()) {
    if (msg->kind == xynthex::FixMsgKind::TestRequest) {
      (void)fix->heartbeat(msg->get(112).value_or(""));
    } else if (msg->kind == xynthex::FixMsgKind::ExecutionReport) {
      if (auto er = xynthex::parse_execution_report(*msg)) {
        std::cout << "Order " << er->order_id << " status=" << er->ord_status << '\n';
      }
    }
  }

  // Keep an idle session alive: send a Heartbeat (35=0) within ack->heartbeat_int
  // seconds (here every half-interval for more than two intervals).
  const auto hb_period = std::chrono::seconds(std::max<uint32_t>(1U, ack->heartbeat_int / 2U));
  for (int i = 0; i < 5; ++i) {
    std::this_thread::sleep_for(hb_period);
    if (auto hb = fix->heartbeat(); !hb) {
      std::cerr << "heartbeat failed: " << hb.error().message << '\n';
      return 1;
    }
  }

  (void)fix->logout("done");
  fix->close();
}
```

### 4. SBE Market Data (`SbeMdClient`)

`SbeMdClient` does not read in the background: after the venue closes a connection, sends keep returning without an error until the application reads the close. During a silent network cut (where the network stops carrying data without closing the TCP connection), `read_message()` returns `ErrorCode::Timeout` while sends keep returning success. A send that returns success does **not** prove that the request arrived at the venue; only the venue's response does. To detect a silent cut, track the elapsed time since any SBE-MD frame was last received from the server (heartbeats included): if nothing arrives for three heartbeat intervals as announced by the server (`3 * ack->heartbeat_ms`; about 3 seconds with the current venue, which announces `1000 ms`), treat the connection as dead, close the client, and reconnect.

```cpp
#include <xynthex/xynthex.hpp>
#include <array>
#include <iostream>
#include <variant>

int main() {
  auto md = xynthex::SbeMdClient::connect("xynthex.quantstratum.com", 9880);
  if (!md) return 1;
  if (auto ack = md->logon("your-ed25519-api-key"); !ack) return 1;

  constexpr std::array<uint32_t, 1> insts{1};
  (void)md->subscribe(1, xynthex::SubScope::Instruments, insts);

  if (auto msg = md->read_message()) {
    if (const auto* snap = std::get_if<xynthex::SbeBookSnapshot>(&*msg)) {
      std::cout << "Snapshot inst=" << snap->instrument << " levels=" << snap->levels.size() << '\n';
    }
  }
  md->close();
}
```

### 5. SBE Order Entry / FIXP (`SbeOeClient`)

Keeping an SBE Order Entry session alive is the application's responsibility: `SbeOeClient` does not spawn a background keepalive thread or read in the background. Because `SbeOeClient` does not read in the background, after the venue closes a connection, sends keep returning without an error until the application reads the close. Likewise, during a silent network cut (where the network stops carrying data without closing the TCP connection), `read_message()` returns `ErrorCode::Timeout` while sends keep returning success. A send that returns success does **not** prove that an order arrived at the venue; only the venue's answer (such as an SBE `OrderAck` or `Fill`) does. To detect a silent cut, track the elapsed time since any FIXP or SBE-OE frame was last received from the server (keepalive heartbeats included): if nothing arrives for three keepalive intervals as announced by the server (`3 * est->keepalive_interval`; about 3 seconds with the current venue, which announces `1000 ms` even when the client asks for `5000` or `30000`), treat the connection as dead, close the client, and reconnect. Call `oe->send_heartbeat()` at least once within the `keepalive_interval` acknowledged in `handshake()` (returned in `est->keepalive_interval`, in milliseconds) whenever no other outbound message is sent; otherwise the server closes the session with `keepalive interval lapsed` after two intervals. `send_heartbeat()` sends a FIXP `Sequence (8)` frame with `next_seq_no()` on an idempotent flow (the default) or `UnsequencedHeartbeat (10)` on an unsequenced flow.

```cpp
#include <xynthex/xynthex.hpp>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <thread>
#include <variant>

int main() {
  auto oe = xynthex::SbeOeClient::connect("xynthex.quantstratum.com", 9879);
  if (!oe) return 1;
  auto est = oe->handshake(10001, "your-ed25519-api-key", xynthex::CancelOnDisconnect::On, 30000);
  if (!est) return 1;

  (void)oe->new_order(xynthex::SbeNewOrder{
      .cl_ord_id = 1001, .instrument = 1, .side = xynthex::Side::Buy, .qty = 5,
      .ord_type = xynthex::OrdType::Limit, .price = xynthex::Uint128::from_u64(10000),
      .tif = xynthex::TimeInForce::Gtc,
  });

  if (auto msg = oe->read_message()) {
    if (const auto* acc = std::get_if<xynthex::SbeOrderAccepted>(&*msg)) {
      std::cout << "Accepted order_id=" << acc->ord.order_id << " limit=" << acc->limit.to_string() << '\n';
    }
  }

  // Keep an idle session alive: call send_heartbeat() within est->keepalive_interval
  // milliseconds (here every half-interval for more than two intervals).
  const auto ka_period =
      std::chrono::milliseconds(std::max<uint32_t>(500U, est->keepalive_interval / 2U));
  for (int i = 0; i < 5; ++i) {
    std::this_thread::sleep_for(ka_period);
    if (auto hb = oe->send_heartbeat(); !hb) {
      std::cerr << "send_heartbeat failed: " << hb.error().message << '\n';
      return 1;
    }
  }

  (void)oe->terminate(0, "shutdown");
  oe->close();
}
```

## Repository Layout

```text
xynthex-cpp/
├── include/xynthex/          # Public ISO C++23 headers
│   ├── types.hpp             # Result<T>, Error, Uint128, Int128, Dec128, ReasonCode
│   ├── tls.hpp               # ByteStream interface and RAII OpenSSL 3 TlsStream
│   ├── rest.hpp              # Synchronous HTTP/1.1 + TLS REST client
│   ├── auth.hpp              # Account, session cookie, deposit, and API key client
│   ├── ws.hpp                # RFC 6455 WebSocket + Xynthex JSON client
│   ├── trading.hpp           # Composite trading actions (REST + WS) & pure planners
│   ├── fix.hpp               # FIX 4.4 codec, session, and typed report decoders
│   ├── sbe.hpp               # SOFH/4B-LE framing, FIXP 2748 v0, SBE 22617 v6 clients
│   ├── book.hpp              # Local L2/L3 order book tracker & queue placement lookup
│   └── xynthex.hpp           # Umbrella header
├── src/                      # Static library implementation (types, tls, rest, auth, ws, trading, fix, sbe, book)
├── tests/                    # CTest unit test suite (mock streams + all five protocols)
├── rules/                    # C++23 engineering rules and coding standards
├── .github/workflows/        # Linux & macOS CI workflow (ci.yml)
├── CMakeLists.txt            # CMake build configuration and test targets
├── Makefile                  # configure, build, test, clean, and pre-push targets
├── .clang-format             # Code formatting rules
└── LICENSE                   # MIT license
```

## Building & Verification

```sh
make pre-push
```

`make pre-push` runs three stages:

1. `configure`: Configures CMake with Ninja in `Release` mode (`CMAKE_CXX_STANDARD=23`, `CMAKE_CXX_EXTENSIONS=OFF`).
2. `build`: Compiles `xynthex` and all eight test executables (`test_types`, `test_rest`, `test_auth`, `test_ws`, `test_trading`, `test_fix`, `test_sbe`, `test_book`) under `-Wall -Wextra -Wpedantic -Werror`.
3. `test`: Executes the full CTest suite with `--output-on-failure`.

GitHub Actions (`.github/workflows/ci.yml`) runs `make pre-push` on every push and pull request across both `ubuntu-latest` and `macos-latest`.

## Documentation

- [Xynthex Exchange Repository](https://github.com/quantstratum/xynthex)
- [Live Public Trading Terminal](https://xynthex.quantstratum.com)
- [C++23 Engineering Rules](./rules/global_rules.md)
- [GitHub Releases](https://github.com/quantstratum/xynthex-cpp/releases)

## License

MIT; see [LICENSE](./LICENSE).

## Contact Information

- **Author:** Joaquín Béjar García
- **Email:** joaquin.bejar@quantstratum.com
- **Telegram:** `@joaquin_bejar`
- **Repository:** https://github.com/quantstratum/xynthex-cpp
- **Releases:** https://github.com/quantstratum/xynthex-cpp/releases
- **Web:** https://quantstratum.com

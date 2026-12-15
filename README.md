<!-- SPDX-License-Identifier: MIT -->

[![License](https://img.shields.io/badge/license-MIT-blue)](./LICENSE)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-blue.svg)](./CMakeLists.txt)
[![CMake](https://img.shields.io/badge/cmake-3.25%2B-064F8C.svg)](./CMakeLists.txt)
[![CI](https://img.shields.io/github/actions/workflow/status/quantstratum/xynthex-cpp/ci.yml?label=CI)](./.github/workflows/ci.yml)
[![Live Demo](https://img.shields.io/badge/live-xynthex.quantstratum.com-brightgreen)](https://xynthex.quantstratum.com)

# xynthex-cpp

Official ISO C++23 client library for [Xynthex](https://github.com/quantstratum/xynthex), the deterministic multi-instrument exchange simulator and live trading laboratory.

`xynthex-cpp` provides wire-accurate, zero-float, RAII clients for all five Xynthex TLS gateways (**REST**, **WebSocket**, **FIX 4.4**, **SBE Order Entry / FIXP**, and **SBE Market Data**) using only the C++23 standard library (`std::expected`), OpenSSL 3, and `nlohmann/json`.

## Architecture

```mermaid
flowchart LR
    App["C++23 Trading Bot / Strategy"] --> Rest["RestClient\n(HTTP/1.1 + TLS)"]
    App --> Ws["WsClient\n(RFC 6455 WSS + JSON)"]
    App --> Fix["FixClient\n(FIX 4.4 over TLS)"]
    App --> SbeOe["SbeOeClient\n(FIXP 2748 + SBE 22617 v3\nSOFH over TLS)"]
    App --> SbeMd["SbeMdClient\n(SBE 22617 v3\n4B LE over TLS)"]

    Rest -->|":443 HTTPS"| Edge["xynthex.quantstratum.com"]
    Ws -->|":443 WSS"| Edge
    Fix -->|":9878 TLS"| Edge
    SbeOe -->|":9879 TLS"| Edge
    SbeMd -->|":9880 TLS"| Edge
```

## Supported Protocols

| Gateway | Client Class | Endpoint | Framing & Transport | Auth |
|---|---|---|---|---|
| **REST API** | `xynthex::RestClient` | `https://xynthex.quantstratum.com/api/v1` | HTTP/1.1 over TLS | `Authorization: Bearer <token>` |
| **WebSocket** | `xynthex::WsClient` | `wss://xynthex.quantstratum.com/ws` | RFC 6455 WSS, UTF-8 JSON frames | `hello.token` within 5s |
| **FIX 4.4** | `xynthex::FixClient` | `xynthex.quantstratum.com:9878` | FIX 4.4 SOH over TLS | `Username(553)` + `Password(554)` |
| **SBE Order Entry** | `xynthex::SbeOeClient` | `xynthex.quantstratum.com:9879` | SOFH (`0xEB50`) + FIXP `2748` v0 + SBE `22617` v3 over TLS | `Credentials (100)` in Negotiate & Establish |
| **SBE Market Data** | `xynthex::SbeMdClient` | `xynthex.quantstratum.com:9880` | 4-byte LE prefix + SBE `22617` v3 over TLS | `MdLogon (1)` within 5s |

## Requirements & Installation

- C++23 compiler (Apple Clang 21+, Clang 17+, or GCC 13+)
- CMake 3.25+ and Ninja (or Make)
- OpenSSL 3 (`libssl-dev` on Linux, `openssl@3` via Homebrew on macOS)
- `nlohmann/json` 3.11+ (detected automatically via `find_package`, or fetched via CMake `FetchContent`)

### CMake Integration (`FetchContent`)

```cmake
include(FetchContent)
FetchContent_Declare(
  xynthex_cpp
  GIT_REPOSITORY https://github.com/quantstratum/xynthex-cpp.git
  GIT_TAG main
)
FetchContent_MakeAvailable(xynthex_cpp)

target_link_libraries(my_strategy PRIVATE xynthex::xynthex)
```

## Quick Start

### 1. REST API

```cpp
#include <xynthex/xynthex.hpp>

auto client = xynthex::RestClient::https("xynthex.quantstratum.com", 443, token);
auto status = client.status();
auto book = client.book(1);
auto instruments = client.instruments("active");
```

### 2. WebSocket (Market Data + Order Entry)

```cpp
#include <xynthex/xynthex.hpp>

auto ws = xynthex::WsClient::connect("xynthex.quantstratum.com", 443, "/ws");
if (ws) {
  auto welcome = ws->hello(token);
  (void)ws->subscribe(1, xynthex::SubScope::Instruments, {1});
  (void)ws->open_session(2, xynthex::CancelOnDisconnect::On);
  (void)ws->new_order({
      .req_id = 10,
      .cl_ord_id = 1001,
      .instrument = 1,
      .side = xynthex::Side::Buy,
      .qty = 5,
      .ord_type = xynthex::OrdType::Limit,
      .price = xynthex::Uint128::from_u64(10000),
      .tif = xynthex::TimeInForce::Gtc,
  });
}
```

### 3. FIX 4.4 Order Entry

```cpp
#include <xynthex/xynthex.hpp>

auto fix = xynthex::FixClient::connect("xynthex.quantstratum.com", 9878, account_id);
if (fix) {
  auto logon_ack = fix->logon(token, 30, true);
  (void)fix->new_order_single({
      .cl_ord_id = 1001,
      .symbol = "XYZ/USDC",
      .security_id = 1,
      .side = xynthex::Side::Buy,
      .order_qty = 5,
      .ord_type = '2',
      .price = "100.00",
      .time_in_force = '1',
  });
}
```

### 4. SBE Order Entry (FIXP)

```cpp
#include <xynthex/xynthex.hpp>

auto oe = xynthex::SbeOeClient::connect("xynthex.quantstratum.com", 9879);
if (oe) {
  auto est = oe->handshake(account_id, token, xynthex::CancelOnDisconnect::On, 30000);
  (void)oe->new_order({
      .cl_ord_id = 1001,
      .instrument = 1,
      .side = xynthex::Side::Buy,
      .qty = 5,
      .ord_type = xynthex::OrdType::Limit,
      .price = xynthex::Uint128::from_u64(10000),
      .tif = xynthex::TimeInForce::Gtc,
  });
}
```

### 5. SBE Market Data

```cpp
#include <xynthex/xynthex.hpp>

auto md = xynthex::SbeMdClient::connect("xynthex.quantstratum.com", 9880);
if (md) {
  auto ack = md->logon(token);
  (void)md->subscribe(1, xynthex::SubScope::Instruments, {1});
  auto frame = md->read_message();
}
```

## Repository Layout

```text
xynthex-cpp/
├── include/xynthex/     # Public C++23 headers (types, tls, rest, ws, fix, sbe)
├── src/                 # Library implementation
├── tests/               # CTest unit test suite covering all five protocols
├── rules/               # C++23 engineering rules and coding standards
├── .github/workflows/   # Linux & macOS CI workflow
├── CMakeLists.txt       # CMake 3.25+ build configuration
├── Makefile             # configure, build, test, and pre-push targets
└── LICENSE              # MIT license
```

## Building & Verification

```sh
make pre-push
```

`make pre-push` configures CMake with Ninja, builds `xynthex` and all tests under `-Wall -Wextra -Wpedantic -Werror`, and runs `ctest --output-on-failure`.

## License

MIT; see [LICENSE](./LICENSE).

## Contact Information

- **Author:** Joaquín Béjar García
- **Email:** joaquin.bejar@quantstratum.com
- **Telegram:** `@joaquin_bejar`
- **Repository:** https://github.com/quantstratum/xynthex-cpp
- **Web:** https://quantstratum.com

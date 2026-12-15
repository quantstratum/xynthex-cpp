<!-- SPDX-License-Identifier: MIT -->

# Global rules for xynthex-cpp

Rules for writing C++23 in `xynthex-cpp`, the official C++ client library for
the Xynthex multi-instrument exchange simulator and live trading laboratory
(`REST`, `WebSocket`, `FIX 4.4`, `SBE Order Entry / FIXP`, and
`SBE Market Data`). `make pre-push` enforces what tooling can verify; code
review enforces the rest.

---

## Language and writing

- Everything in English: code, comments, documentation, commit messages, PR
  descriptions, and issue text.
- No em dashes or en dashes in prose, and no hyphen joining two clauses. Use a
  period, a colon, or a semicolon. Hyphens stay valid in code, file paths, CLI
  flags, compound words, and Markdown list markers.
- Every file starts with its MIT SPDX header:
  - `// SPDX-License-Identifier: MIT` in `.hpp` and `.cpp` files.
  - `# SPDX-License-Identifier: MIT` in `CMakeLists.txt`, `Makefile`,
    `.gitignore`, `.clang-format`, shell scripts, and `.yml` workflows.
  - `<!-- SPDX-License-Identifier: MIT -->` in `.md` files.

---

## Standard and compiler flags

- Target ISO C++23 (`CMAKE_CXX_STANDARD 23`, `CMAKE_CXX_STANDARD_REQUIRED ON`,
  `CMAKE_CXX_EXTENSIONS OFF`).
- Compile every target with `-Wall -Wextra -Wpedantic -Werror`. Zero warnings
  are permitted in library or test code.
- Never suppress warnings globally or with ad-hoc pragmas unless strictly
  required around a third-party header.

---

## Error handling: std::expected, never exceptions or aborts on wire errors

- Every fallible library function returns `xynthex::Result<T>`
  (`std::expected<T, xynthex::Error>`), marked `[[nodiscard]]`.
- A malformed frame, truncated packet, bad checksum, invalid UTF-8/JSON,
  hostile peer, or closed socket is always a typed `Error` with an `ErrorCode`
  and lowercase diagnostic message. Never throw an exception, call
  `std::abort`, `std::terminate`, or `assert` on untrusted network or wire
  input.
- Catch any exceptions thrown by third-party parsing libraries (such as
  `nlohmann::json`) at the library boundary and translate them into
  `std::unexpected(Error{...})`.
- Never use `std::expected::value()` or `std::optional::value()` without first
  checking `has_value()` or handling the unexpected branch explicitly.

---

## Memory safety and RAII

- No raw owning pointers (`new`, `delete`, `malloc`, `free`). Use RAII value
  types, `std::unique_ptr` with custom deleters (for OpenSSL `SSL_CTX`, `SSL`,
  and POSIX file descriptors), `std::vector`, and `std::string`.
- All I/O handles (`TlsStream`, sockets, OpenSSL contexts) close cleanly in
  their destructors, are non-copyable, and support safe move semantics.
- Bounds-check every buffer read and write before accessing `std::span` or
  `std::vector` elements. Prefer explicit offset/length helpers over raw
  pointer arithmetic.
- Never cast wire bytes to C structs (`reinterpret_cast` on packed structs).
  Read and write fixed-offset little-endian or big-endian fields explicitly.

---

## Numeric precision and domain types

- Never use `float` or `double` for prices, quantities, cash balances, fees,
  ticks, lots, strikes, or funding rates.
- Represent wire-exact numeric types with `uint64_t`, `int64_t`, `Uint128`,
  `Int128`, and `Dec128` (fixed-point decimal with explicit `scale`), and
  serialize/parse exact decimal strings for REST, WebSocket, and FIX 4.4.
- Use checked arithmetic for wire lengths, frame offsets, and repeating group
  sizes so untrusted inputs cannot cause integer overflow or underflow.

---

## Dependencies

- Keep the dependency footprint minimal and portable:
  - C++23 standard library
  - OpenSSL 3 (`OpenSSL::SSL`, `OpenSSL::Crypto`) for TLS 1.2/1.3 sockets,
    hostname verification, SHA-1, base64, and cryptographic randomness.
  - `nlohmann::json` (`nlohmann_json::nlohmann_json`) for REST and WebSocket
    JSON encoding and decoding.
- Do not add heavy framework dependencies (such as Boost) without explicit
  approval.

---

## Security and logging

- Verify TLS peer certificates and hostnames (`X509_VERIFY_PARAM_set1_host`
  and SNI via `SSL_set_tlsext_host_name`) by default.
- Never log, print, or include API tokens, passwords, or secrets in error
  messages.
- Library code must not write to `stdout` or `stderr`.

---

## Testing and pre-push gate

- Unit tests live under `tests/` and run via CTest (`ctest --output-on-failure`).
- Cover every protocol layer:
  - `types`: `Uint128`, `Int128`, `Dec128`, `ReasonCode` 0..31.
  - `rest`: HTTP/1.1 framing, query encoding, Bearer auth, and JSON response
    decoding via an injectable mock transport.
  - `ws`: RFC 6455 framing/masking, handshake accept verification, and Xynthex
    JSON client/server frames.
  - `fix`: FIX 4.4 SOH framing, `BodyLength` (9), `CheckSum` (10), session and
    application messages.
  - `sbe`: SOFH framing, 4-byte LE framing, SBE header, FIXP schema 2748 v0,
    SBE-MD schema 22617 v3 (templates 1 to 24), and SBE-OE schema 22617 v3
    (templates 100 to 129) including exact block lengths and field offsets.
- `make pre-push` configures, compiles with `-Werror`, and runs the full CTest
  suite. All checks must pass before pushing.

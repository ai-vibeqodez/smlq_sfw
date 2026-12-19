# 162 — web: refuse loopback and private addresses in WebUrl and at connect

**Status: decided, not implemented.**

## Why

With `web.enabled` on, a configured feed — or anyone who can answer for it — can point the bot at any HTTPS endpoint
the host can reach: a LAN admin panel, an internal service of a `make local` host, a metadata proxy. The body is
stored as a document and the model later quotes it into a reply. The documentation promises a public HTTPS address at
every hop; the code checks the scheme and the shape of the name only, and the transport opens whatever it is asked.
The shipped Compose graph speaks plain HTTP on `smlq-net`, so nothing inside it is reachable through an `https://` hop
today and no exploit is demonstrated: the exposure is the host and its network, and the gap is the missing check.

- `lib/core/src/web/web_url.cpp:39-43` — `is_named_host` is letters, digits, dots and hyphens, so `127.0.0.1`,
  `10.0.0.1`, `169.254.169.254`, `localhost`, `0.0.0.0` and the integer spelling of an address all pass; `:79-81`
  refuses `@`, a bad host and a bad port only.
- `lib/infra/web/tests/web_url_test.cpp:43-48` — the refused list carries `https://[::1]/` (refused by the bracket)
  and no private literal.
- `lib/infra/web/src/web_content_source.cpp:47-51`, `:149-153` — every redirect hop goes through the same `parse`;
  `:116-124` — the GET the transport is handed.
- `lib/infra/http/src/http_transport.cpp:194-253` — `perform` sets no `CURLOPT_OPENSOCKETFUNCTION`, so a name that
  resolves to a private address passes too.
- `lib/core/include/core/web/web_url.hpp:14-19`, `docs/CONFIGURATION.md:70`, `docs/EVENT_FLOW.md:578-581` — "a public
  HTTPS address"; `app/src/wiring/web_ingest.cpp:99-117` — the body is stored and published.

## Acceptance Criteria

1. `WebUrl::parse` refuses `localhost` and `*.localhost` case-insensitively and an IPv4 literal outside the
   globally-routable space — 0/8, 10/8, 100.64/10, 127/8, 169.254/16, 172.16/12, 192.0.0/24, 192.168/16, 198.18/15 and
   224/8 and up, four octets read with `std::from_chars` — with the rule alone as its message, never the text.
   Configured feeds, redirects and item links all call `parse`, so one rule covers them.
2. `lib/infra/web/tests/web_url_test.cpp`: the refused list gains `https://127.0.0.1/`, `https://10.1.2.3/`,
   `https://172.16.0.1/`, `https://192.168.1.1/`, `https://169.254.169.254/latest`, `https://localhost/`,
   `https://LOCALhost./`, `https://0.0.0.0/` and `https://2130706433/`; `https://1.1.1.1/` still parses.
   `lib/core/tests/config_web_test.cpp`, beside its `web.feeds[0]` case (`:51`): a private-literal feed is refused by
   its index.
3. `HttpRequest` carries `refuse_non_public_addresses`, false by default
   (`lib/infra/http/tests/transport_contract_test.cpp`); `web_content_source.cpp` sets it on the GET, asserted on the
   request the fake transport records in `lib/infra/web/tests/web_content_source_test.cpp`.
4. With the flag set, `perform` installs `CURLOPT_OPENSOCKETFUNCTION` and answers `CURL_SOCKET_BAD` for a loopback,
   private, link-local or unspecified address. The decision is one pure predicate over the `sockaddr` the callback is
   handed, in a private header beside `response_body_cap.hpp` — the socket types come through `curl/curl.h`, so no OS
   header is named and no `#ifdef` leaves `lib/shared/platform`. `lib/infra/http/tests/public_address_test.cpp`: a
   loopback, an RFC 1918, a link-local and an unspecified address are refused, IPv4 and IPv6; a public one is admitted.
5. A real-transport case proves the wiring, `lib/infra/http/tests/opensocket_test.cpp`, POSIX-only under
   `if(BUILD_TESTING AND NOT WIN32)` as `lib/infra/telemetry/tests/metrics_http_test.cpp` is: a loopback listener that
   never accepts, called through `make_curl_transport` — with the flag set the call fails `http_unavailable` and the
   listener's non-blocking `accept()` yields nothing; with the flag unset the connection sits in its backlog and the
   call ends `http_timeout`.
6. The refusal is the existing `web_content_rejected` with the reason `a non-public address` and the existing
   `web_fetch_total{status="rejected"}`. `docs/e2e/web.md` E2E-WEB-10 gains a private-literal run and E2E-WEB-06 a
   redirect to one — no request past the refused hop — and their graph cases in `web_content_source_test.cpp` move
   with them; `docs/EVENT_FLOW.md § A web document` step 2 and the `web.feeds` row of `docs/CONFIGURATION.md` say the
   resolved address is held to the same rule.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make test PRESET=gcc-15-debug` plus
   `make test PRESET=msvc-debug` on Windows (two test files join `lib/infra/http/CMakeLists.txt`, one under a
   `NOT WIN32` block).
8. One commit: `hardening(web): refuse loopback and private addresses in WebUrl and at connect`, deleting this task
   file.

## Files

1. `lib/core/src/web/web_url.cpp`, `lib/core/include/core/web/web_url.hpp`; `lib/infra/web/src/web_content_source.cpp`.
2. `lib/infra/http/include/http/http_transport.hpp`, `lib/infra/http/src/http_transport.cpp`, the new
   `lib/infra/http/src/public_address.hpp`, `lib/infra/http/CMakeLists.txt`.
3. Tests: `lib/infra/web/tests/web_url_test.cpp`, `web_content_source_test.cpp`;
   `lib/infra/http/tests/transport_contract_test.cpp`, the new `public_address_test.cpp`, `opensocket_test.cpp`;
   `lib/core/tests/config_web_test.cpp`.
4. `docs/EVENT_FLOW.md`, `docs/CONFIGURATION.md`, `docs/e2e/web.md`.

## Dependencies

- No landing order. 176 (http: curl connection reuse) edits the same `perform` path in `http_transport.cpp`: whichever
  lands second rebases on the first — the callback is set where the connection options are.
- 169 adds fuzz targets for the web extractors, not for `WebUrl::parse`: this task takes no `make fuzz` before or
  after it.
- The DEBT marker `web_content_source.cpp:46` (a relative redirect) is not paid; `docs/DEBT.md` is unchanged.
  Unrelated to #8/#10; nothing under ai-warevo/.github.

## Out of scope

- A `CURLOPT_PROTOCOLS_STR` / `CURLOPT_REDIR_PROTOCOLS_STR` allowlist: every caller already validates its scheme.
- The operator-named private hosts — the model servers, ComfyUI, Piper, the MCP endpoints, `http_mock.endpoint`: the
  flag is unset on their requests.
- A name that is no literal and resolves privately (an internal resolver name): refused at connect only, never by
  name; a kept-alive connection (176) is not re-checked — it was admitted when it opened.
- `web.enabled`'s default (off) and the feed list: unchanged. An operator whose feed lives on a private HTTPS host
  moves it to a public name — the row says so.

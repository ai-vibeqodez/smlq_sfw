# 169 — fuzz: drive the web extractors and the MCP codec with libFuzzer

**Status: decided, not implemented.**

## Why

`docs/FUZZING.md:3-6` promises that every parser reading bytes it did not write is driven by libFuzzer, so that "a
read past a buffer or a signed overflow is a finding in the pull request that introduced it". Four parsers whose own
headers state that contract are the only ones in the tree with no target: the web page and feed extractors, which read
whatever a public site answers, and the MCP JSON-RPC codec, which reads a configured server's reply. A throw, a bad
read or a signed overflow there is a crash in the bot's worker thread or MCP client thread, reachable by anyone who
controls a feed, a page or a server, and the fuzz smoke CI runs on every pull request (`on_pr__main.yml:102-103`)
never reaches these functions.

- `docs/FUZZING.md:15-25` — the target table lists nine, none under `web/` or `mcp/`; `:27-29` — "a parser's
  contract is an `expected`/`optional` answer for every byte sequence, and a throw is a bug in the parser".
- `lib/infra/web/src/html_text.hpp:7-10` — "A page is untrusted bytes from a third party … never a throw, never a
  half page"; `:38` `extract_html`, `:42` `html_to_text`, `:50` `cut_code_points`; `html_text.cpp` is 432 lines of
  tag-level scanning, entity decoding and UTF-8 validation.
- `lib/infra/web/src/feed.hpp:7-10` — "A feed is untrusted bytes from a third party"; `:33` `parse_feed`.
- `lib/infra/mcp/src/json_rpc/codec.hpp:7-9` — "A malformed answer is `mcp_protocol_error` with a fixed message";
  `:34-36` `parse_json_result`, `parse_sse_result` — an MCP server is a third party (RULE-ACCESS-10, fail-open).
- `lib/infra/web/CMakeLists.txt:5-23` and `lib/infra/mcp/CMakeLists.txt:5-25` register no
  `aw_smlq_sfw__add_fuzz_target`, and no `web` or `mcp` corpus directory exists under `tests/fuzz/`.
- `cmake/aw_smlq_sfw__fuzz.cmake:43-46` — a target already sees its module's `src/` and `tests/` include
  directories, so the private headers are reachable.

## Acceptance Criteria

1. `lib/infra/web/tests/fuzz/web_html_fuzz.cpp` drives `extract_html`, `html_to_text` and
   `cut_code_points(data, kMaxWebContentChars)`; the logger is silenced in `LLVMFuzzerInitialize` if any path logs
   (as `completion_fuzz.cpp` does). Seeds under `tests/fuzz/corpus/web_html/`: the three pages of `html_text_test.cpp`
   and `docs/e2e/web.md` E2E-WEB-03 / E2E-WEB-09, plus `oversized_page()` from `web_content_source_test.cpp:41-43`.
2. `lib/infra/web/tests/fuzz/web_feed_fuzz.cpp` drives `parse_feed`. Seeds under `tests/fuzz/corpus/web_feed/`: the
   RSS of `web_content_source_test.cpp:35-38`, an Atom document, a `CDATA` item, a truncated item.
3. `lib/infra/mcp/tests/fuzz/mcp_codec_fuzz.cpp` drives `parse_json_result(data, 7)`, `parse_sse_result(data, 7)`
   and `media_type(data)`. Seeds under `tests/fuzz/corpus/mcp_codec/`: a `tools/list` and a `tools/call` result, an
   SSE body, a `Content-Type: text/event-stream; charset=utf-8` line.
4. Each target is registered with `aw_smlq_sfw__add_fuzz_target(<module> <name> SOURCE … CORPUS …)` at the default
   `MAX_LEN`, and each new source opens with its `/** @file */` block (`docs/CODING_CONVENTIONS.md:122`).
5. `make fuzz` lists and runs the three targets (`build/clang-22-libstdcxx-fuzz/fuzz-targets.txt` carries them) and
   passes against its seed corpora; every seed is a real input the Catch2 suite already asserts on, and configure
   refuses an empty corpus as today (`cmake/aw_smlq_sfw__fuzz.cmake:32-35`).
6. Harness proof: a temporary `throw` added to `extract_html` (never committed) makes `make fuzz` report a crash for
   `web_html_fuzz`; reverted, `make fuzz` passes. Any real finding the targets produce is fixed at its cause and
   pinned in the module's Catch2 suite in the same commit (`docs/FUZZING.md` § Before a commit).
7. `docs/FUZZING.md` § Targets gains three rows and adds `TcpEndpoint::parse` to the `core_telegram_text_fuzz` row
   (`:18`; `telegram_text_fuzz.cpp:16` already drives it); `README.md:127` names the web and MCP parsers.
8. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make fuzz` (Linux only — new fuzz harnesses);
   `make test PRESET=gcc-15-debug`, and `make test PRESET=msvc-debug` on Windows (the diff touches two
   `CMakeLists.txt`).
9. One commit: ``test(fuzz): drive the web extractors and the MCP codec with libFuzzer``, deleting this task file.

## Files

1. `lib/infra/web/tests/fuzz/web_html_fuzz.cpp`, `web_feed_fuzz.cpp`, `tests/fuzz/corpus/web_html/`,
   `tests/fuzz/corpus/web_feed/`; `lib/infra/web/CMakeLists.txt`.
2. `lib/infra/mcp/tests/fuzz/mcp_codec_fuzz.cpp`, `tests/fuzz/corpus/mcp_codec/`; `lib/infra/mcp/CMakeLists.txt`.
3. `docs/FUZZING.md`, `README.md`.

## Dependencies

- 172 dedupes the fuzz job that runs these targets: independent — it changes the job's setup, not its targets; one
  rebases on the other.
- 157 and 159 (infra/mcp) touch the client and the stdio transport, not `json_rpc/codec.cpp`; 162 (web: refuse
  loopback/private addresses) touches `WebUrl::parse`, not the extractors — all independent.

## Out of scope

- Tool-argument readers under `lib/domains/tools/src/providers/tool_json.cpp`: nlohmann's parser is fuzzed upstream.
- The Wyoming frame reader (`lib/infra/speech/src/wyoming_tts_client.cpp`) — a follow-up if the table is to be
  complete.
- A longer campaign or a corpus cache in CI: the smoke stays 2000 runs / 10 s per target (`docs/FUZZING.md` § CI).
- clang-tidy on fuzz sources: they have no compile command in the lint tree (`docs/FUZZING.md` § Before a commit).

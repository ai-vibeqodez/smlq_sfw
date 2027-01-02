# Fuzzing

Every parser in this repository reads bytes it did not write: a config file, a Telegram JSON export, a proxy link
pasted from a chat, a model's answer, a Telegram message to split. libFuzzer targets drive those entry points with
arbitrary bytes under AddressSanitizer and UndefinedBehaviorSanitizer, so a read past a buffer or a signed overflow is
a finding in the pull request that introduced it, not a crash in production.

The targets are ordinary test sources under the owning module. They live in `lib/<layer>/<module>/tests/fuzz/`, next to
that module's Catch2 tests, with their seeds in `tests/fuzz/corpus/<name>/`. Nothing is added to the repository root,
and a target links only its own module — the layer and dependency rules apply exactly as they do to every other file
under `lib/`.

## Targets

| Target | Entry point | What it treats as untrusted |
|---|---|---|
| `core_config_fuzz` | `core::parse_config` | the config JSON, including every section and its bounds |
| `core_telegram_text_fuzz` | `Endpoint::parse`, `MetricsBind::parse`, `TcpEndpoint::parse`, `parse_proxy_link`, `parse_tdlib_db_key`, `is_tdlib_db_key_hex`, `parse_log_level` | the text decoders a hand-edited config feeds |
| `llm_completion_fuzz` | `validate_completion`, `validate_schema_completion` | the server's envelope and schema answer |
| `llm_completion_stream_fuzz` | `CompletionStream::feed`, `::finish` | the event framing and each chunk's JSON of a streamed reply, delivered whole and in two halves |
| `comfy_workflow_fuzz` | `check_template_name`, `count_code_points`, `build_workflow` | a workflow template from a volume another process writes, and the prompt filled into it |
| `comfy_job_fuzz` | `parse_submission`, `parse_history`, `check_picture`, `percent_encode` | the three answers of an image job: the submission, the history entry and the file |
| `storage_export_fuzz` | `parse_export` | a Telegram export file, read whole |
| `web_html_fuzz` | `extract_html`, `html_to_text`, `cut_code_points` | a public page's HTML and a feed item's markup, a text past the content cap included |
| `web_feed_fuzz` | `parse_feed` | an RSS 2.0 or Atom feed's XML, read whole |
| `mcp_codec_fuzz` | `parse_json_result`, `parse_sse_result`, `media_type`, `parse_tool_list`, `parse_tool_result` | a configured MCP server's answer: a JSON body, an event-stream body and its Content-Type |
| `brain_token_budget_fuzz` | `estimate_tokens`, `truncate_head`, `truncate_tail` | a prompt and the token budget that cuts it |
| `channel_tg_outbound_text_fuzz` | `split_message_text` | a reply longer than Telegram's 4096-unit limit |

A target is pure: no network, no file, no service, no runtime start. It returns instead of asserting, because the
fuzzer treats an uncaught exception as a crash — which is the point: a parser's contract is an `expected`/`optional`
answer for every byte sequence, and a throw is a bug in the parser, not in the target.

## The preset

`clang-22-libstdcxx-fuzz` in `CMakePresets.json` sets `SMLQ_FUZZ=ON` and compiles the whole tree at `-O1` with
`-fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined`; each executable adds
`-fsanitize=fuzzer` for the fuzzer's `main`. The compiler is clang 22, as the name says; the standard library is
libstdc++, not libc++, because Debian's libFuzzer runtime archives are compiled against libstdc++ and a libc++ tree
cannot link them. Its Conan profile (`conan/profiles/clang-22-libstdcxx-fuzz`) is the `clang-22-libstdcxx` closure
under its own name, so TDLib, libcurl, SQLite and the rest come from the packages that tree already resolves;
`mk/build.mk` keeps that profile with the preset (`%-fuzz`, next to `%-asan`/`%-tsan`). The preset inherits the
`clang-22-libstdcxx-debug` preset and has its own `build/` directory, so a fuzz build never shares objects with a
normal one.

`SMLQ_FUZZ` defaults to `OFF`. The normal presets therefore register no fuzz target at all: `make build`, `make test`
and `make local-gate` see the same CMake graph and the same compile commands as before. A fuzz target is also
`EXCLUDE_FROM_ALL`, so even the fuzz preset's `all` does not link it; `make fuzz` names the targets from the manifest
CMake writes.

## Running

```bash
make fuzz                                  # every target, 2000 runs / 10 s each
make fuzz FUZZ_RUNS=5000 FUZZ_TIME=30      # a longer smoke run
make fuzz FUZZ_TIMEOUT=10                  # a target that hangs for 10 s is a finding
```

`make fuzz` configures and builds `FUZZ_PRESET` (default `clang-22-libstdcxx-fuzz`) and then runs each binary against its
checked-in corpus. The corpus under `lib/` is read-only: libFuzzer writes the units it discovers to
`build/<preset>/fuzz/corpus/<target>/`, and a crash's reproducer to `build/<preset>/fuzz/artifacts/<target>/`.

To replay one finding:

```bash
build/clang-22-libstdcxx-fuzz/fuzz/bin/storage_export_fuzz \
  build/clang-22-libstdcxx-fuzz/fuzz/artifacts/storage_export_fuzz/crash-<hash>
```

## Before a commit

A target is compiled only when `SMLQ_FUZZ` is on, so the gate's tree never sees these files: a renamed type, a moved
header or a changed signature anywhere in a target's include closure breaks the fuzz job, and the build, the tests and
lint cannot tell — the move of `HttpResponse` into `infra/http` reached `completion_fuzz.cpp` through a header it
includes and failed CI with nothing before it. Run `make fuzz` before committing a change to a parser a target drives,
to anything under `tests/fuzz/`, or to a header one of them includes. With a warm `clang-22-libstdcxx-fuzz` tree that is
the build plus about a minute of mutation; a cold one compiles the whole gated tree first.

## Adding a target

1. Write `lib/<layer>/<module>/tests/fuzz/<name>_fuzz.cpp` with one `extern "C" int LLVMFuzzerTestOneInput(const
   std::uint8_t*, std::size_t)` and a `@file` block.
2. Put at least one seed in `lib/<layer>/<module>/tests/fuzz/corpus/<name>/`; the configure refuses an empty one.
3. Register it in the module's `CMakeLists.txt`:

   ```cmake
   aw_smlq_sfw__add_fuzz_target(<module> <name>
       SOURCE tests/fuzz/<name>_fuzz.cpp
       CORPUS tests/fuzz/corpus/<name>
       # [MAX_LEN <bytes>] [DEPS <extra targets>]
   )
   ```

A parser that logs on every rejected input should silence the logger in `LLVMFuzzerInitialize` (see
`completion_fuzz.cpp`), or the corpus replay drowns the fuzzer's own output.

A finding is fixed at its cause, its reproducer is committed as a seed of the target's corpus, and it is pinned in the
normal Catch2 suite in the same commit, so the regression outlives the fuzzer run that found it and every later run
starts from the input that found it.

## CI

`on_pr__main.yml` and `on_push__main_build.yml` run `make fuzz FUZZ_RUNS=2000 FUZZ_TIME=10` in the project's
`clang-22-libstdcxx` CI image as a separate job; the job installs `libclang-rt-22-dev`, because the image carries
clang but not compiler-rt. It is a bounded smoke check: the seed corpora, their neighbours and a few seconds of
mutation per target on every pull request, while the longer campaigns stay a developer's command.

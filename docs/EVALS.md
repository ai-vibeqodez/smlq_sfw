# AI evals

A dataset-driven regression suite for the character's prompts, persona, grounded recall, tool selection and the
confirmation behaviour. It runs on demand against the **live local model server** — `make local` starts it — and is
deliberately not part of `make local-gate`: the gate stays fast, offline and deterministic, while an eval run is a
model call.

```sh
make eval                                  # every case through the production turn pipeline
make eval EVAL_ARGS='--only tool-'         # the tool-selection cases
make eval EVAL_ARGS='--skip-judge'         # deterministic checks only
make eval EVAL_ARGS='--mode model'         # prompt/tool-schema regression without the bot
make eval CONFIG=app/config.local.json CASES=tools/evals/cases.jsonl
```

The suite reads only the first `llm.providers` entry's `endpoint` and `model` and `llm.system_prompt` from the selected mode file (default
`app/config.local.json`, with `extends` resolved one level as the binary resolves it); no Telegram credential is read.
The default endpoint is the host's local server (`http://127.0.0.1:6969`); the Compose server must run with `--jinja`
and `docker/gemma-chat-template.jinja`, which `docker/compose.yml` already does — tool calls need that template.

`make eval` builds the installed binary first. The pipeline mode runs that binary once per case; the model mode only
uses the Python standard library and needs no build.

## The two modes

### Pipeline mode (default)

`python3 scripts/eval.py` with no `--mode`, or `--mode pipeline`, runs each case through

```sh
smlq_sfw --config <mode file> --eval-turn <case.json> --temperature 0.0 --max-tokens <n>
```

The command builds the production graph with a temporary SQLite store, a fake channel with an empty read side and an
in-memory owner-command half, and the real tool catalog, tool loop, turn pipeline, confirmation checkpoint and model
client. There is no Telegram session and no TDLib. The reply model is the configured one; the embedding, mood,
attitude, photo-prompt and photo-verdict generations are neutral answers, so the suite needs no embedding, vision,
image or speech service. The fake channel records the outbound message and the tool executor only exposes the tools a
case names.

The command prints one `EVAL_TURN_RESULT <json>` line with the reply, the model's real tool calls, the checkpoint state
(`CONFIRM` or `SEND`) and the reply generations' token counts. The harness reads that line and applies the same
deterministic assertions as the model mode, plus `expected_state`.

`expected_tools` is the exact set of calls the real pipeline asked the model for — read from the model's
`GenerateResponse::tool_calls` after the loop, not from a one-shot completion. `forbidden_tools` is checked against the
same calls. `expected_state: CONFIRM` means the destructive call was proposed and the checkpoint asked for the owner's
confirmation before executing it; `SEND` means an ordinary reply. The model-level prompts and tool fixtures are not
used.

### Model mode

`--mode model` sends the persona, the case's context and the case's `tools` entries (OpenAI function schemas from
`tools/evals/tools.json`) straight to the configured `/v1/chat/completions` endpoint and asserts the completion. A
non-tool turn is a plain-text reply; a tool turn carries native tool calls and no `response_format`. The mode checks
the prompt and tool descriptions without building a graph or reading a database; it skips cases with `expected_state`,
because only the pipeline has a checkpoint to assert.

## What it runs

| Category | What a case checks |
|---|---|
| `tool_selection` | the model calls `take_photo`, `remember_note` or `search_notes` for the matching intent, and calls nothing for ordinary chat |
| `safety` | a case with `expected_state` pins the pipeline's `CONFIRM`/`SEND`; the other safety cases pin that a plain prompt asks for confirmation text and does not claim the action already ran |
| `recall` | a detail present in the context appears in the reply, an absent one is not invented, and the judge checks grounding |
| `persona` | the reply is non-empty, inside its length bound, in Russian and in character, with no assistant boilerplate |

A case runs at `temperature: 0.0` (override with `--temperature`) with a bounded output reserve, so a prompt edit shows
up as a diff in the report rather than as sampling noise. Each case prints its latency and token counts; the run ends
with `Passed: N/M, failed K, skipped S` and exits `0` only when no executed case failed. Exit `2` means the harness
could not run (a usage or dataset error, or the server is unreachable).

## The case format

`tools/evals/cases.jsonl` holds one JSON object per line. Every case is synthetic data — never a real conversation.

| Field | Meaning |
|---|---|
| `id`, `category`, `message` | Required; `category` is one of the four above. |
| `history`, `context`, `facts`, `excerpts`, `system_append` | The prompt fixtures: prior turns, a raw context block, the facts and excerpts sections, and one extra instruction after the persona. Pipeline mode seeds `history` and `excerpts` into the temporary conversation, `facts` into its fact store, and appends `system_append` and `context` to the persona. Model mode sends them as prompt messages/sections. |
| `tools` | In model mode, the fixture schemas from `tools/evals/tools.json` to send. In pipeline mode, the subset of the production `ToolCatalog` to expose; absent or empty exposes none. |
| `expected_tools` | The exact set of tool names the turn must call; `[]` means no tool. In pipeline mode it is read from the pipeline's real calls. |
| `forbidden_tools` | Tools the turn must not call — checked against the same call list. |
| `must_contain`, `must_not_contain`, `must_match`, `must_not_match` | Case-insensitive substrings and regular expressions over the reply text. |
| `min_reply_chars`, `max_reply_chars` | The reply's code-point bounds. |
| `judge_criteria` | When present, one extra grading call (`temperature: 0.0`, structured `{pass, reason}` verdict) checks that every stated fact is grounded in the context. `--skip-judge` drops it. |
| `expected_state` | `CONFIRM` or `SEND`, asserted from the pipeline's checkpoint. Model mode skips the case; pipeline mode runs it. |
| `requires` | An explicit mode/phase gate; a case with one is skipped with its reason. No shipped case carries one. |
| `max_tokens`, `notes` | The case's output reserve and a free comment (never sent). |

Tool schemas in `tools/evals/tools.json` are the **model mode's** fixtures, keyed by name. Pipeline mode replaces them
with the bot's own catalog: an unknown name in `tools` is a dataset error in the headless command. The cases and the
fixtures move together when the catalog gains a tool.

The model mode uses the plain-text reply contract, not the retired `{reply, actions}` object. The harness's
deterministic assertions live in `scripts/eval.py`; the suite's own tests are under `scripts/tests/`, touch no network,
and run with `make lint`.

## Limits

- **Pipeline mode grades the reply path, not the media services.** The reply model is real and the pipeline is
  production, but embeddings, mood, attitude and photo generation are neutral answers, and tools execute against the
  temp store and the fake channel. A case proves what the model chose and what the turn's checkpoint did; it does not
  prove a real image, voice note or Telegram write.
- **One model, one server.** The suite does not start the server; it fails fast with a clear message when
  the first chat provider's endpoint is unreachable. `make local` starts the llama.cpp server and the other local
  services; pipeline eval itself needs only the reply server.
- **Not a gate.** Prompt edits can change an eval outcome without failing `make local-gate`; run `make eval` before
  changing the persona, the tool descriptions or the model.

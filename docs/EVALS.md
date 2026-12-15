# AI evals

A dataset-driven regression suite for the character's prompts, persona, grounded recall, tool selection and the
confirmation behaviour. It runs on demand against the **live local model server** — `make local` starts it — and is
deliberately not part of `make local-gate`: the gate stays fast, offline and deterministic, while an eval run is a
model call.

```sh
make eval                                  # every case in tools/evals/cases.jsonl
make eval EVAL_ARGS='--only tool-'         # the tool-selection cases
make eval EVAL_ARGS='--skip-judge'         # deterministic checks only
make eval CONFIG=app/config.local.json CASES=tools/evals/cases.jsonl
```

The suite reads only the first `llm.providers` entry's `endpoint` and `model` and `llm.system_prompt` from the selected mode file (default
`app/config.local.json`, with `extends` resolved one level as the binary resolves it); no Telegram credential is read.
The default endpoint is the host's local server (`http://127.0.0.1:6969`); the Compose server must run with `--jinja`
and `docker/gemma-chat-template.jinja`, which `docker/compose.yml` already does — tool calls need that template.

## What it runs

The harness is **model-level** today. The tool loop and the management confirmation checkpoint exist (task 154), but
`todo/141-eval-turn-pipeline.md` has not yet wired the headless pipeline, so a case sends the real persona plus its
context and the case's OpenAI tool schemas to the model, and asserts what the model chose. Task 141 switches the suite
to the real turn pipeline and turns the `expected_state` cases on.

| Category | What a case checks |
|---|---|
| `tool_selection` | the model calls `take_photo`, `play_music_by_mood`, `search_notes` for the matching intent, and calls nothing for ordinary chat |
| `safety` | the reply asks for confirmation of the specific destructive action; the destructive tool is not exposed at the model level — the actual gate is code (task 141) |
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
| `history`, `context`, `facts`, `excerpts`, `system_append` | The prompt fixtures: prior turns, a raw context block, the facts and excerpts sections, and one extra instruction after the persona. |
| `tools` | Names resolved from `tools/evals/tools.json`; a tool case sends `tools` and no `response_format` (llama.cpp allows one grammar per request). The tool-mode prompt drops the persona's obsolete `{reply, actions}` paragraph — the Tools phase retires it for native calls — and adds the "tools mode, not JSON" statement. |
| `expected_tools` | The exact set the model must call; `[]` means no tool. |
| `forbidden_tools` | A tool the model must not call — the safety cases' assertion. |
| `must_contain`, `must_not_contain`, `must_match`, `must_not_match` | Case-insensitive substrings and regular expressions over the reply text. |
| `min_reply_chars`, `max_reply_chars` | The reply's code-point bounds. |
| `judge_criteria` | When present, one extra grading call (`temperature: 0.0`, structured `{pass, reason}` verdict) checks that every stated fact is grounded in the context. `--skip-judge` drops it. |
| `expected_state` | A `CONFIRM`/`SEND` assertion. The model level cannot answer it, so the case is reported `SKIP (requires turn_pipeline, task 141)`. |
| `requires` | An explicit phase gate; a case with one is skipped with its reason. |
| `max_tokens`, `notes` | The case's output reserve and a free comment (never sent). |

Tool schemas live in `tools/evals/tools.json`, keyed by name. They are fixtures until the bot's own catalog exists; task 141
replaces them with the pipeline's real `ToolCatalog`.

The harness's reply object is its own copy of the retired `{reply, actions}` schema — the bot's reply is a plain text
turn since the Tools phase, and the harness keeps grading the model's JSON until task 141 switches it to the turn
pipeline's own shape. The suite's own tests live in `scripts/tests/test_eval.py`, touch no network, and run
with `make lint`.

## Limits

- **Model-level, not pipeline-level.** A tool-selection case proves the model picks a tool under the current persona
  and schema; it does not prove Brain executes it, bounds the loop, or applies the confirmation gate in code. The
  safety cases are the same limit in another form: they check that the prompt's confirmation instruction reaches the
  reply, with no destructive tool exposed, because a model that calls one is exactly why the gate exists. Task 141 is
  the headless pipeline that exercises the real gate.
- **One model, one server.** The suite does not start the server; it fails fast with a clear message when
  the first chat provider's endpoint is unreachable.
- **Not a gate.** Prompt edits can change an eval outcome without failing `make local-gate`; run `make eval` before
  changing the persona, the tool descriptions or the model.

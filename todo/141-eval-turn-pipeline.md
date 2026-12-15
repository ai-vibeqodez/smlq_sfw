# 141 — evals: the suite drives the real turn pipeline

**Status: decided, not implemented.**

## Why

`make eval` is model-level today: it sends the persona, the context and OpenAI tool schemas to llama.cpp and asserts
what the model chose ([AI evals](../docs/EVALS.md)). That catches a prompt or tool-description regression, but it cannot
prove that Brain executes the call under the loop's bounds, that the confirmation checkpoint runs before a destructive
tool, or what the turn's `expected_state` is. Once the tool loop (091), the turn pipeline (133) and the confirmation
checkpoint (Contacts/Messages, RULE-ACCESS-08) exist, the same cases must run through the real pipeline.

## Acceptance Criteria

1. `scripts/eval.py --mode pipeline` runs every case through the production turn pipeline through a headless `app`
   command (`smlq_sfw --eval-turn <case.json>` or an equivalent operator command built from the same graph): no
   Telegram, a fake channel, an injected `ILLMClient` in the offline test, and a temporary SQLite store. No test hook
   is added to `brain` or `channel_tg`.
2. `expected_tools` is read from the pipeline's real tool calls (`GenerateResponse::tool_calls` after the loop), not
   from the model-level completion; `forbidden_tools` and the text assertions keep their meaning.
3. `expected_state` is asserted from the turn's own checkpoint: `CONFIRM` means the destructive call was proposed and
   the confirmation was asked before any execution, `SEND` means an ordinary reply. The `requires: "turn_pipeline"`
   fields come off the cases.
4. The model-level mode stays available as `--mode model` for prompt/tool-description regression without the bot, and
   `make eval` defaults to `pipeline` once it exists.
5. The offline unit tests cover the headless command with a scripted client and no network; the live suite passes
   against the local server (`make eval`) with no skips.
6. `docs/EVALS.md` and `tools/evals/README.md` describe the two modes and which one the default is.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
8. One commit: `feat(evals,brain,app): the eval suite drives the turn pipeline`, deleting this task file.

## Files

1. `scripts/eval.py`, `scripts/tests/test_eval.py`, `tools/evals/cases.jsonl`.
2. `app/src/eval_turn.{hpp,cpp}`, `app/CMakeLists.txt`, `app/tests/`.
3. `docs/EVALS.md` and `tools/evals/README.md`.

## Dependencies

- After 091 (the loop), 093/122 (the tools and the retrieval), 133 (the turn pipeline) and 154 (the management tools
  and the turn confirmation checkpoint, landed). It is the first task after the Tools phase that the eval suite needs
  the pipeline for.

## Out of scope

- New eval categories or a second model; the dataset stays the four categories it has.
- Starting the model server from `make eval`; the operator starts it with `make local`.

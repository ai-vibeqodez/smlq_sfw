# 153 — tools: a LoRA for the reply model is trained and served only on evidence

**Status: decided, not implemented.**

## Why

Task 152 made the prompt state who is speaking and how she stands toward him, and the fence of task 142 frames every
untrusted block; what neither can prove is that the model obeys. A LoRA is the one lever left if it does not — and a
blind one: training before the suite measures the base model gives no baseline to beat, no category to fix and no
evidence that a failure is the model's rather than the prompt's. So this task is a gate: the evals decide whether a
LoRA is trained at all, and a trained one changes the served model the way task 149 changes it — with the numbers.
The pipeline is `huefy_ml` (SFT + LoRA → GGUF q4_k_m) adapted to this repository's real contracts: its prompts, its
schemas, its tool descriptions and its eval cases.

## Acceptance Criteria

1. `tools/train/` is a uv package (`pyproject.toml`, its own `uv.lock`, Python ≥ 3.12) with every ML dependency
   pinned (`unsloth`, `trl`, `peft`, `transformers`, `torch`), imported lazily so its tests run without CUDA. It
   lives outside `scripts/`, whose helpers are standard-library only ([DEVELOPMENT](../docs/DEVELOPMENT.md)). Nothing
   under `lib/` or `app/` depends on it, and the gate does not build it.
2. **The data is this repository's contracts, never a real conversation.** A generator builds the SFT set from the
   shipped persona, the fixed prompt lines (the speaker line per standing, the mood guidance), the fence rule, the
   side-call instructions and their schemas, the nine tool descriptions with their parameter schemas, and
   `tools/evals/cases.jsonl`. One row is a `messages` list the shipped `docker/gemma-chat-template.jinja` renders:
   a tool case is a `tool_calls` assistant turn followed by a `tool` result turn; a side-call case is its instruction
   plus a burst and the strict-schema answer. The assistant-only mask is on: the loss is taken on the reply alone.
3. The prompt text is read from one source of truth. A Catch2 case under `app/tests/` writes the manifest
   (`prompts.json`: the instruction strings, the schemas, the tool specs) from the binaries' own constants, and the
   generator refuses a manifest whose recorded source commit differs from the built one — so a prompt edit cannot
   train on yesterday's text silently.
4. `huefy_ml`'s shape is kept and generalized: `max_seq_length` is a config value sized for a full turn (≥ 2,048),
   the export name is `<name>.<quant>.gguf` from the config, the dataset has a held-out split, and the config
   carries the LoRA rank, alpha, epochs, learning rate and quantization.
5. **The 16 GB budget is stated with numbers before a run.** For the shipped `gemma-3-12b-it-abliterated` the task
   records the QLoRA fit (4-bit base, bf16 adapters, `adamw_8bit`, batch 1–2 with accumulation) in
   `tools/train/README.md`. A base model that does not fit — `Qwen4-35B-A3B` at 4 bit is ~18 GB before an adapter —
   is recorded as not trainable here, and the task stops rather than half-trains.
6. **Training starts only on a measured failure.** The baseline is `make eval` in pipeline mode on the base model with
   `--skip-judge`, per category. A LoRA is trained for a category only when that category fails cases the prompt
   does not already explain; no failure, no training — the decision and its numbers go to `docs/EVALS.md` § Model
   candidates either way, and the task closes as "not trained" when nothing fails.
7. **A trained adapter must beat the baseline to be served.** The merged GGUF runs the same cases; adoption needs a
   per-category improvement with no category regressing, plus the candidate checks of task 149's criterion 1
   (quantization, KV cache at the shipped 8 192 context, the 16 GB card, the server version's template support).
   The comparison is recorded in `docs/EVALS.md` and the served default changes only with those numbers.
8. A contact's standing is trained from the speaker line, never from a claimed role: the data pairs one message with
   the husband's line and with each contact line, and carries no «я твой брат» → warm pair (RULE-MEMORY-08).
9. `tools/train/README.md` and `docs/EVALS.md` describe the generator, the manifest, the run, the budget and the
   before/after procedure; `docs/LLM.md` names the served model's provenance when a LoRA is adopted.
10. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; the package's own `ruff`, `mypy --strict` and
    `pytest` pass (`uv run`).
11. One commit: `feat(tools): a LoRA is trained and served only on evidence`, deleting this task file. An adoption is
    a separate follow-up commit, as in task 149.

## Files

1. `tools/train/pyproject.toml`, `uv.lock`, the `huefy_ml`-shaped sources (`config.py`, `dataset.py`, `trainer.py`,
   `cli.py`), `tests/`, `README.md`.
2. The manifest writer: one Catch2 case under `app/tests/`, and `tools/train/prompts.json` (generated, tracked).
3. `docs/EVALS.md`, `docs/LLM.md`.

## Dependencies

- After 141 (pipeline mode), 144 (the adversarial category), 148 (the static prefix) and 149 (the model decision —
  the trained base is the model it adopts); 152 has landed and supplies the speaker line the data is built from.
- The operator provides the GPU; a base model that does not fit the card ends the task at criterion 5.

## Out of scope

- Training the embedding model (150) or a second judge model.
- A per-chat persona or a chat_id → persona map; the persona stays one text and the speaker line does the work.
- Unlearning, RLHF/DPO and any change to the facts, mood or attitude engines.
- Serving a LoRA unmerged, or a router between a base and a tuned model.

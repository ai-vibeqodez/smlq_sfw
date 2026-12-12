# 149 — evals: the chat model candidate is chosen on evidence

**Status: decided, not implemented.**

## Why

The source brief asks to consider `Qwen4-35B-A3B-Uncensored-Heretic-v2.gguf` over the shipped
`gemma-3-12b-it-abliterated.q4_k_m.gguf` (smarter, better tool use, better structured output), while the 16 GB card
already runs 49 layers, the projector and an 8 192-token context. A blind swap is not an outcome; the decision comes
from the suite, including the adversarial cases.

## Acceptance Criteria

1. Before any run, the candidate is checked for obtainability and fit: quantization, KV cache at the shipped 8 192
   context, the 16 GB card, and the llama.cpp server version's support for its chat template.
2. Both models run `make eval` in pipeline mode with identical fixtures, `app/config.base.json` prompt, the static
   prefix of task 148 and the full case set, including the `adversarial` category of task 144; the runs use
   `--skip-judge` so the comparison is deterministic.
3. Results are recorded in `docs/EVALS.md` § Model candidates: per-category pass rate, tool-choice accuracy,
   structured-output validity, median latency and VRAM. A model that does not fit is recorded as rejected with the
   number, not silently skipped or half-run.
4. The decision is one paragraph — adopt, defer or reject, with the evidence. Adoption is a separate follow-up commit
   (the config and the docs); this task changes no default.
5. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
6. One commit: `docs(evals): the chat model candidate is chosen on evidence`, deleting this task file.

## Files

1. `docs/EVALS.md`, `tools/evals/README.md` (how the comparison is run).
2. The candidate configuration used for the run (a documented example, never the shipped default).

## Dependencies

- After 141 (the pipeline mode), 144 (the adversarial cases), 146 (the provider arrays) and 148 (the stable prefix).
- The operator starts the model server, as for every `make eval`.

## Out of scope

- Changing the shipped model in this task, or quantizing a candidate without the numbers.
- A second judge model.
- A multi-model router or per-turn model selection.

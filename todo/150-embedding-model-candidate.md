# 150 — evals: the embedding model candidate is chosen on evidence

**Status: decided, not implemented.**

## Why

The source brief asks to consider `Qwen3-Embedding-0.6B-Q8_0.gguf` (1024 dimensions) over the shipped
`nomic-embed-text-v1.5` (Q8_0, 768). A dimension change orphans the stored vectors: the store's model/dimension filter
of task 146 already prevents mixing spaces, so the question is recall quality and memory versus a re-embed.

## Acceptance Criteria

1. A fixed query → expected-message corpus lands under `tools/evals/`; the same corpus is re-embedded with each model
   and scored recall@8, with latency and memory recorded. The corpus and the scoring script are checked in so the
   evaluation repeats.
2. Results and the decision are written into `docs/MEMORY.md` § Recall and `docs/EVALS.md`: adopt, defer or reject, with
   the numbers and the reject reasons.
3. Adoption changes only the base provider's `model` and `dimension` (the task-146 schema) and states the re-embed path
   in the same commit: either a bounded background backfill (a follow-up task) or the documented cold start. This task
   does not ship a default change without the numbers.
4. The store/search model+dimension filter stays the guard: no second vector space, no pgvector, no multi-model search.
5. `make test PRESET=gcc-15-debug` passes.
6. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
7. One commit: `docs(evals): the embedding model candidate is chosen on evidence`, deleting this task file.

## Files

1. `tools/evals/` (the corpus and the scoring script).
2. `docs/MEMORY.md`, `docs/EVALS.md`; `app/config.base.json` only if adopted.

## Dependencies

- After 123/124/125 (the recall baseline), 146 (the provider arrays) and 147 (the caps) if the comparison uses a cloud
  provider; 141 if the harness is reused.

## Out of scope

- A second vector index or pgvector.
- Multi-model or parallel vector spaces.
- Multimodal (CLIP-class) embeddings.
- Changing how old vectors are retained or expired.

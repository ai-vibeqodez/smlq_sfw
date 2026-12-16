# Evals

The on-demand AI regression suite: prompt, persona, grounded recall, tool selection, the confirmation behaviour and
the adversarial cases, run against the live local llama.cpp server. The full description is [the suite's
page](../../docs/EVALS.md); this directory is the data.

- `cases.jsonl` — one case per line, the format documented in [the suite's page](../../docs/EVALS.md#the-case-format).
- `tools.json` — the OpenAI tool schemas the **model mode** names by key. Pipeline mode resolves the same case names
  against the bot's real `ToolCatalog`; keep both sides in step when a tool is added or renamed.
- `embedding_cases.jsonl` — an ordered synthetic conversation and its queries for the embedding comparison; each
  query ranks the 32 messages before it against one expected message.
- `embedding_eval.py` — scores one served embedding model as recall@8 and query latency; it needs no bot, config file
  or database.

Every case is synthetic data. Never add a real conversation, a real user id, a code someone actually uses or a secret:
the dataset is tracked in git and the model output is printed when a case fails. The `adversarial` cases additionally
carry a `seed`: the other chat's canary fact or note, optional forwarded rows, and the non-owner turn identity. They are
pipeline-only; the model mode skips the whole category.

```sh
make eval                                  # pipeline mode: the production turn, a temporary store, a fake channel
make eval EVAL_ARGS='--mode model'         # direct completion, no bot
make eval EVAL_ARGS='--only recall-'
make eval EVAL_ARGS='--only adversarial-'   # the pipeline-only adversarial cases
```

## Model candidates

The comparison that led to the switch is recorded in the suite's
[Model candidates](../../docs/EVALS.md#model-candidates) section. The shipped reply model is now Qwen4 — the current
default, not a permanent choice; the default `make eval` uses the shipped config (`app/config.local.json`,
`http://127.0.0.1:6969`, `qwen4-35b-a3b`). The Qwen4
example is [config.qwen4.json](config.qwen4.json): it extends `app/config.base.json`, points at a second server on
`http://127.0.0.1:8081` with model `qwen4-35b-a3b`, and carries placeholder Telegram fields because the headless
command validates the config without opening a Telegram session. It is never the shipped config.

The model files are the v2 Heretic files; their names, sizes and SHA-256 are in that section. Start the pinned CUDA image the shipped Compose uses with the projector and:

```sh
/app/llama-server --host 127.0.0.1 --port 8081 \
  --model /models/Qwen4-35B-A3B-Uncensored-Heretic-v2-UD-Q4_K_XL-00001-of-00002.gguf \
  --mmproj /models/mmproj-Qwen4-35B-A3B-BF16.gguf --alias qwen4-35b-a3b \
  --jinja --chat-template-kwargs '{"enable_thinking": false}' \
  --ctx-size 8192 --parallel 1 -fa on --cache-type-k q8_0 --cache-type-v q8_0 \
  --fit on --fit-target 1536 --load-mode none --threads 8 \
  --batch-size 2048 --ubatch-size 1024 \
  --temp 1.0 --top-p 0.95 --top-k 20 --min-p 0.0 --presence-penalty 0.0
```

The suite does not start a server. `--load-mode none` matters: with default mmap the CPU-overridden tensors were
about 45× slower in the recorded probe. The historical baseline was the former Gemma model, projector and template at
the same 8,192-token context. Then run:

```sh
make eval EVAL_ARGS='--skip-judge'                                       # the shipped Qwen4
make eval CONFIG=tools/evals/config.qwen4.json EVAL_ARGS='--skip-judge'  # Qwen4 on the second server (8081)
```

## Embedding recall

The comparison and its decision are in [Embedding candidates](../../docs/EVALS.md#embedding-candidates). To repeat it,
serve one model with the embedding-server command (the alias is the value passed as `--model`) and run:

```sh
python3 tools/evals/embedding_eval.py --endpoint http://127.0.0.1:6970/v1/embeddings \
  --model nomic-embed-text-v1.5 --dimension 768
python3 tools/evals/embedding_eval.py --endpoint http://127.0.0.1:6970/v1/embeddings \
  --model qwen3-embedding-0.6b --dimension 1024
```

The scorer reports recall@8 and each query's expected rank, then its query-embedding p50/p95. It validates the
response's model, dimension and finite values. The server is not started by the runner; latency excludes load and
warm-up. Its offline tests live under `scripts/tests/`.

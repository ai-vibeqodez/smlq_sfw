# Evals

The on-demand AI regression suite: prompt, persona, grounded recall, tool selection, the confirmation behaviour and
the adversarial cases, run against the live local llama.cpp server. The full description is [the suite's
page](../../docs/EVALS.md); this directory is the data.

- `cases.jsonl` — one case per line, the format documented in [the suite's page](../../docs/EVALS.md#the-case-format).
- `tools.json` — the OpenAI tool schemas the **model mode** names by key. Pipeline mode resolves the same case names
  against the bot's real `ToolCatalog`; keep both sides in step when a tool is added or renamed.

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

# Model providers

Ordered chat and embedding providers: priority, failover on a retryable failure, and the provider label. Every case
is a process run against the WireMock double.

**Sources:** [LLM § Fallthrough](../LLM.md#fallthrough), [CONFIGURATION § Keys](../CONFIGURATION.md#keys),
[RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint), [LOCAL § Test double for HTTP services](../LOCAL.md#test-double-for-http-services).

### E2E-PROVIDER-01 — A failed primary falls through to the next provider, which answers with its own key and label
- **Tag:** [auto-e2e] · drive=process · source: [LLM § Fallthrough](../LLM.md#fallthrough),
  [CONFIGURATION § Keys](../CONFIGURATION.md#keys), [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `cfg/ok.json` (`llm.use_mock=false`); fresh DB; `metrics_bind=127.0.0.1:9090`; `brain.live_reply=false`;
  the two chat providers `down` at `http://127.0.0.1:1` (nothing listens) and `mock` at the double with
  `api_key="provider-secret"`, the one embedding provider at the double, and no reranker
- **Action:** the husband sends the markerless text `привет`
- **Assert:**
  - reply: one outbound message, its text the double's plain `message.content`
  - action: the double's reply completion is one POST, naming `mock-model`, with header `Authorization: Bearer provider-secret`
  - metrics: `llm_requests_total{status="ok"} += 1`; `llm_provider_requests_total{provider="down",status="fallthrough"} ≥ 1`;
    `llm_provider_requests_total{provider="mock",status="ok"} ≥ 1`
  - log: at least one `Warn` `llm: provider fallthrough` with `from='down' to='mock'`; a completion log names `provider='mock'`
  - log: no record at any level contains `provider-secret`

### E2E-PROVIDER-02 — A daily cap skips the primary and the next call goes to the fallback
- **Tag:** [auto-e2e] · drive=process · source: [LLM § Fallthrough](../LLM.md#fallthrough),
  [CONFIGURATION § Keys](../CONFIGURATION.md#keys), [MEMORY § Schema](../MEMORY.md#schema),
  [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `cfg/ok.json` (`llm.use_mock=false`); fresh DB; `metrics_bind=127.0.0.1:9090`; `brain.live_reply=false`;
  `facts.enabled=false`; two chat providers `primary` at the double with `model="cap-primary"` and
  `daily_token_cap=1`, and `fallback` at the double with `model="cap-fallback"`; the one embedding provider at the
  double, and no reranker
- **Action:** the husband sends two markerless texts, the first then the second after the first reply
- **Assert:**
  - action: the first reply completion names `cap-primary`, the second names `cap-fallback`
  - db: `provider_usage` holds a row for `provider='primary'` with `prompt_tokens > 0` and `completion_tokens > 0`,
    and a row for `provider='fallback'`
  - metrics: `llm_provider_tokens_total{provider="primary"} > 0`;
    `llm_provider_requests_total{provider="primary",status="quota"} >= 1`;
    `llm_provider_skipped_total{provider="primary",reason="daily_cap"} >= 1`;
    `llm_provider_requests_total{provider="fallback",status="ok"} >= 1`
  - log: a `Warn` names `llm: provider daily cap reached` and `provider='primary'`

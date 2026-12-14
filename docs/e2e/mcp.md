# MCP

Configured MCP servers contribute tools to the one catalog the model calls, and a server that is down contributes none
and never blocks a reply. The discovery, naming, schema and merge rules live in [Event flow](../EVENT_FLOW.md), the
boundary in [Domain boundaries § The tool contract crosses as a query](../DOMAIN_BOUNDARIES.md#the-tool-contract-crosses-as-a-query)
and the rule in [RULE-ACCESS-10](../DOMAIN_RULES.md#access--who-may-interact).

**Sources:** [CONFIGURATION § Keys](../CONFIGURATION.md#keys),
[RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint),
[RULE-ACCESS-10](../DOMAIN_RULES.md#access--who-may-interact),
[DOMAIN_BOUNDARIES § The tool contract crosses as a query](../DOMAIN_BOUNDARIES.md#the-tool-contract-crosses-as-a-query).

### E2E-MCP-01 — A configured MCP server that is down contributes no tool and never blocks a reply
- **Tag:** [auto-e2e] · drive=process · source:
  [RULE-ACCESS-10](../DOMAIN_RULES.md#access--who-may-interact),
  [CONFIGURATION § Keys](../CONFIGURATION.md#keys), [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `app/config.local-wiremock.json` (`llm.use_mock=true`); fresh DB; `metrics_bind=127.0.0.1:9090`;
  `brain.typos_enabled=false`; `mcp.enabled=true`; `mcp.servers=[{"name":"down","transport":"http",
  "endpoint":"http://127.0.0.1:1"}]`; the double answers one chat completion
- **Action:** the husband sends a text message
- **Assert:**
  - reply: one outbound message with the double's answer
  - metrics: `mcp_tools_discovered == 0`; `mcp_servers_total{status="failed",transport="http"} == 1`;
    `mcp_tool_calls_total{status="ok"} == 0`; `tg_messages_sent_total{status="ok"} += 1`
  - log: one `Warn` line `mcp: server=down code=mcp_unavailable` and no line carries the endpoint

### E2E-MCP-02 — An owner-configured server's tool appears in the catalog and is callable through the model
- **Tag:** [manual-live] · drive=telegram-live · source:
  [RULE-ACCESS-10](../DOMAIN_RULES.md#access--who-may-interact), [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** an MCP server the operator configures under `mcp.servers` (HTTP or stdio) with one text tool; a live
  model server that may ask for tools; a fresh DB
- **Action:** the husband sends a message that asks for the tool's work
- **Assert:**
  - reply: the answer the server's tool returned reaches the chat as the reply, and the tool's text is not promoted to
    a system instruction
  - metrics: `mcp_tools_discovered ≥ 1`; `mcp_tool_calls_total{status="ok"} += 1`
  - log: the server's name appears only as a log field, and no argument, result, header or env value is logged
- **Auto-blocked:** the harness has no scripted MCP server and no live tool-calling model server; both are supplied by
  the operator for this case.

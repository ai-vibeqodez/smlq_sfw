# MVP MCP

## Goal

External MCP servers contribute tools to the character without any MCP detail reaching Brain: an owner-configured
server's tools are discovered, bounded and merged into the tools domain's catalog, exposed through the existing prompt
budget and retrieval, and executed behind the same per-call timeout and fail-open policy as every local tool.

## Scope

- A `core` MCP contract and a tool-execution contract that are value-typed and serializable.
- `lib/infra/mcp`: JSON-RPC 2.0 over HTTP/SSE and over stdio.
- `lib/domains/tools`: the MCP provider, discovery/refresh, namespacing and catalog merge.
- Owner-configured servers with secrets that never reach a log.
- Fail-open: a down server removes its tools and never blocks a reply.
- Explicit non-goal: the network bus / microservice split — that is [Beyond the plans](../docs/ROADMAP.md#beyond-the-plans).

The phase's tasks are 138 (the contract and the HTTP transport), 139 (the stdio transport) and 140 (the catalog merge,
which closes the phase).

## Modules

### Contract

- `core/mcp/mcp.hpp`: `McpServerConfig{name, transport, endpoint, command, args, env, headers, connect_timeout,
  call_timeout}`, `McpToolSpec{name, description, input_schema_json}`, `McpToolResult{content, is_error}`,
  `McpServerStatus{name, transport, state, revision}`, `McpTransport{http, stdio}` and `core::IMcpClient`
  (`servers()`, `list_tools(server)`, `call_tool(server, tool, arguments)`).
- The client is a query on an injected `core` interface, like `ILLMClient`; no HTTP, stdio or JSON-RPC type leaves
  `lib/infra/mcp`.
- Headers and env are configuration secrets: they are held in `platform::SecretString` where the config allows it,
  wiped by `app::wipe_config_secrets` at shutdown and never formatted, logged or put in a metric.

### Transports

- **HTTP/SSE**: a JSON-RPC 2.0 POST to the configured endpoint with `Accept: application/json, text/event-stream`;
  the response is JSON or an SSE stream; `initialize` + `notifications/initialized`, `tools/list`, `tools/call`, and
  `notifications/tools/list_changed` when the server advertises it. It reuses `lib/infra/http` and its worker, with a
  1 MiB body cap, no redirect following and a 2 s connect / 10 s call / 5 s list bound.
- **stdio**: one child process per configured server, newline-delimited JSON-RPC over its stdin/stdout. A new
  `platform::ChildProcess` primitive (argv, a minimal environment, pipes, a bounded stderr drain, terminate and wait)
  owns the OS part; the Win32 half is a fail-closed stub with a `ponytail:` note until it is exercised.
- One connection per server, started in the background after the graph is built; a failed server is retried at most
  once a minute and stays absent in the meantime. The child is killed and reaped at shutdown; the HTTP connections
  close with the client.

### Tools

- `tools::McpToolProvider` reads each server's `tools/list`, normalizes every tool and merges it into the catalog as
  `mcp__<server>__<tool>`: lowercase `[a-z0-9_]`, at most 64 characters, a collision rejected with a metric rather
  than overwritten. The model never sees a server name that is not part of that stable tool name.
- A normalized `ToolSpec` carries a one-line description of at most 256 characters and a compact parameter schema in
  the safe subset (`object` / `properties` / `required` / `string|number|integer|boolean|enum` / `description`); a
  schema that cannot be reduced is dropped with `mcp_schema_rejected_total`, never sent to the model — llama.cpp
  converts the schema to a grammar, and one exotic keyword rejects the whole request.
- Bounds: at most 16 tools per server, 32 MCP tools in total, 64 tools in the catalog; the catalog version increments
  on every merge. Brain's exposure (8 tools / 1,200 characters) and retrieval are unchanged and still apply.
- Execution routes the exposed name to `IMcpClient::call_tool(server, remote_tool, arguments)` with the invocation's
  trace and deadline; a transport or protocol failure becomes an error `ToolResult` the model can read, never a chat
  message. Only `type: "text"` content is joined; other content types become one fixed note.

## Observability

- Add `mcp_servers_total{transport,status="connected|failed|disabled"}`, `mcp_tool_calls_total{status}`,
  `mcp_tool_latency_seconds`, `mcp_tools_discovered` and `mcp_tools_rejected_total{reason="name|schema|bound"}`.
- Add `MCP_UNAVAILABLE`, `MCP_TIMEOUT`, `MCP_PROTOCOL_ERROR` and `MCP_TOOL_UNKNOWN`.
- Log the server name, the tool name, the trace and the status, never an argument, a result, a header or an env value.

## Technical Decisions

1. MCP is an external provider behind the tools domain's executor; Brain learns neither the protocol nor the server.
2. JSON-RPC 2.0 over the configured transport; the shared HTTP/SSE module is reused, not a second HTTP stack.
3. Fail-open and bounded: a server is a source of tools, not a startup dependency; a call failure is an error result.
4. The catalog remains Brain's budget: the 8-tool / 1,200-character exposure and the semantic retrieval bound what the
   model sees, so an MCP server cannot flood the prompt.
5. MCP output is untrusted data. The result travels in the `tool` role and is never promoted to a system instruction;
   the same framing rule that guards web content applies.
6. A child process is an argv, never a shell, with a minimal environment; the Win32 half is fail-closed.
7. The monolith stays single-process: `infra/mcp` is linked into `app`, and the tools domain calls it through
   `core::IMcpClient`. The network bus split is a later change of transport, not of contract.

## Target Modules & Interfaces

- **Core**: `IMcpClient`, `McpServerConfig`, `McpServerStatus`, `McpToolSpec`, `McpToolResult`, `McpTransport`; the
  tool contract of [Tools](../docs/DOMAIN_BOUNDARIES.md#the-tool-contract-crosses-as-a-query) (`IToolExecutor`, `ToolCatalog`, `ToolInvocation`).
- **Infra**: `mcp` — the JSON-RPC codec, the HTTP/SSE transport over `infra/http`, the stdio transport over
  `platform::ChildProcess`.
- **Tools**: `McpToolProvider`, the catalog merge, the route table and the fail-open policy.
- **App**: the MCP client factory, the configured servers, the lifecycle (start/stop) and the secret wipe.
- **Config**: `mcp.enabled` (false), `mcp.servers` (name, transport, endpoint or command, args, env, headers,
  timeouts) by [CONFIGURATION § Adding a setting](../docs/CONFIGURATION.md#adding-a-setting).
- **Metrics/tests**: the initialize/list/call sequence, SSE fragments, stdio framing, the body and result bounds, the
  schema reduction, namespacing and collision, the catalog version, fail-open, shutdown, and secret redaction.

## Success Criteria

- [ ] An owner-configured MCP server's tools appear in the catalog and are callable through the model.
- [ ] A down server removes its tools and never blocks a reply; a call failure is an error result.
- [ ] No argument, result, header or env value reaches a log or a metric.
- [ ] The exposure and retrieval budget still holds with MCP tools, and one exotic schema cannot break a request.
- [ ] No MCP header, symbol or transport type is included by `lib/domains/brain`.
- [ ] The process stays a single binary over `InProcessBus`; the network split is documented as future work only.

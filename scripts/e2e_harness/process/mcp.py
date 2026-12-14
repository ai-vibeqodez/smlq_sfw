"""MCP process cases: a configured server that is down answers no tool and never blocks a reply."""

from __future__ import annotations

from e2e_harness import support
from e2e_harness.process.common import BUFFERED, SUCCESS, metric, reply, start, wait_log
from e2e_harness.registry import case


@case("E2E-MCP-01")
def mcp_01_down_server(sandbox: support.Sandbox) -> None:
    start(
        sandbox,
        "привет",
        {
            **BUFFERED,
            "mcp.enabled": True,
            "mcp.servers": [
                {
                    "name": "down",
                    "transport": "http",
                    "endpoint": "http://127.0.0.1:1",
                    "connect_timeout_sec": 1,
                    "call_timeout_sec": 1,
                }
            ],
        },
    )
    assert reply(sandbox) == SUCCESS
    assert metric(sandbox, "mcp_tools_discovered") == 0.0
    assert metric(sandbox, "mcp_servers_total", '{status="failed",transport="http"}') == 1.0
    assert metric(sandbox, "mcp_tool_calls_total", '{status="ok"}') == 0.0
    assert metric(sandbox, "tg_messages_sent_total", '{status="ok"}') == 1.0
    wait_log(sandbox, "mcp: server=down code=mcp_unavailable")
    assert "127.0.0.1:1" not in sandbox.log_text()

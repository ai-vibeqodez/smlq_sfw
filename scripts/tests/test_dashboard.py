"""Regression checks for the Grafana SLO dashboard: the required surfaces are panels, ids are unique, and no query
    asks Prometheus for a chat or user dimension."""

import json
import unittest
from pathlib import Path

DASHBOARD = Path(__file__).resolve().parents[2] / "tools" / "grafana" / "dashboards" / "smlq_sfw.json"
REQUIRED_METRICS = {
    "tg_health_uptime_seconds",
    "tg_message_processing_seconds_bucket",
    "tg_health_authorized",
    "tg_health_connected",
    "llm_requests_total",
    "embedding_requests_total",
    "transcription_requests_total",
    "vision_requests_total",
    "tts_requests_total",
    "image_generation_total",
    "web_fetch_total",
    "mcp_tool_calls_total",
    "mcp_servers_total",
    "bus_handler_failures_total",
    "active_chats",
    "brain_waiting_chats",
    "deferred_turns_pending",
    "image_job_queue_depth",
    "proactive_suppressed_total",
    "memory_search_latency_seconds_bucket",
    "memory_search_hits_sum",
    "tts_cache_bytes",
    "tts_cache_hits_total",
    "storage_size_bytes",
    "backup_last_success_timestamp_seconds",
}


class DashboardTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.dashboard = json.loads(DASHBOARD.read_text(encoding="utf-8"))
        cls.expressions = [target.get("expr", "")
                           for panel in cls.dashboard["panels"] for target in panel.get("targets", [])]

    def test_every_required_slo_surface_is_a_panel_query(self) -> None:
        text = "\n".join(self.expressions)
        missing = sorted(metric for metric in REQUIRED_METRICS if metric not in text)
        self.assertEqual(missing, [], "the SLO dashboard is missing these required metrics")

    def test_the_panels_have_unique_ids(self) -> None:
        ids = [panel["id"] for panel in self.dashboard["panels"]]
        self.assertEqual(len(ids), len(set(ids)))

    def test_no_query_carries_a_chat_or_user_dimension(self) -> None:
        text = "\n".join(self.expressions)
        self.assertNotIn("chat_id", text)
        self.assertNotIn("user_id", text)


if __name__ == "__main__":
    unittest.main()

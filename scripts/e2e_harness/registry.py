"""The process case registry: one Python function per `[auto-e2e]` `drive=process` ID."""

from __future__ import annotations

from typing import Callable

PROCESS_CASES: dict[str, Callable] = {}


def case(case_id: str):
    """Register one process case; a duplicate or a case without its catalog entry is a defect, not a silent override."""

    def register(function: Callable) -> Callable:
        if case_id in PROCESS_CASES:
            raise RuntimeError(f"{case_id} is registered twice")
        PROCESS_CASES[case_id] = function
        return function

    return register


# Import every domain module after `case` exists: each registers itself at import time.
from .process import cli_process, configuration, llm_reply, mcp, observability, providers, web  # noqa: E402,F401 — imported for their registrations

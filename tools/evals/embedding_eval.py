#!/usr/bin/env python3
"""Score one embedding model on the fixed recall corpus under tools/evals/.

The corpus is an ordered conversation: a query is ranked only against the 32 messages before it, the same window
production asks the store to rank. Each query has one expected message, so recall@8 is the share of queries whose
expected message is in the top eight. The runner serves one model and does not rerank, rewrite the query, or start a
server. It talks only to an OpenAI-compatible /v1/embeddings endpoint; its unit tests do not touch the network.

    python3 tools/evals/embedding_eval.py --endpoint http://127.0.0.1:6970/v1/embeddings \
        --model nomic-embed-text-v1.5 --dimension 768
"""
from __future__ import annotations

import argparse
import json
import math
import pathlib
import statistics
import sys
import time
import urllib.error
import urllib.request
from dataclasses import dataclass
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[2]
DEFAULT_CASES = ROOT / "tools" / "evals" / "embedding_cases.jsonl"
WINDOW = 32
TOP_K = 8
TIMEOUT_SEC = 60.0


class EvalError(Exception):
    """The corpus, server response or vector cannot be scored."""


@dataclass(frozen=True)
class Query:
    id: str
    text: str
    expected: str
    window: tuple[tuple[str, str], ...]


@dataclass(frozen=True)
class Corpus:
    messages: tuple[tuple[str, str], ...]
    queries: tuple[Query, ...]


def _text(value: Any, where: str) -> str:
    if not isinstance(value, str) or not value.strip():
        raise EvalError(f"{where}: a non-empty string is required")
    return value


def load_corpus(path: pathlib.Path) -> Corpus:
    """Read the ordered message/query records and snapshot each query's 32-message window."""
    messages: list[tuple[str, str]] = []
    queries: list[Query] = []
    seen_messages: set[str] = set()
    seen_queries: set[str] = set()
    try:
        lines = path.read_text(encoding="utf-8").splitlines()
    except OSError as error:
        raise EvalError(f"cannot read {path}: {error}") from error
    for number, line in enumerate(lines, 1):
        if not line.strip():
            continue
        where = f"{path}:{number}"
        try:
            record = json.loads(line)
        except json.JSONDecodeError as error:
            raise EvalError(f"{where}: invalid JSON: {error}") from error
        if not isinstance(record, dict):
            raise EvalError(f"{where}: a JSON object is required")
        kind = record.get("kind")
        if kind == "message":
            message_id = _text(record.get("id"), f"{where} message id")
            text = _text(record.get("text"), f"{where} message text")
            if message_id in seen_messages:
                raise EvalError(f"{where}: duplicate message id {message_id!r}")
            seen_messages.add(message_id)
            messages.append((message_id, text))
        elif kind == "query":
            query_id = _text(record.get("id"), f"{where} query id")
            text = _text(record.get("query"), f"{where} query")
            expected = _text(record.get("expected"), f"{where} expected id")
            if query_id in seen_queries:
                raise EvalError(f"{where}: duplicate query id {query_id!r}")
            seen_queries.add(query_id)
            if len(messages) < WINDOW:
                raise EvalError(f"{where}: query {query_id!r} has fewer than {WINDOW} preceding messages")
            window = tuple(messages[-WINDOW:])
            ids = {message_id for message_id, _ in window}
            if expected not in ids:
                raise EvalError(f"{where}: expected message {expected!r} is not in query {query_id!r}'s {WINDOW}-message window")
            expected_text = next(text for message_id, text in window if message_id == expected)
            if sum(text == expected_text for _, text in window) > 1:
                raise EvalError(f"{where}: query {query_id!r} has another candidate with the expected text")
            queries.append(Query(query_id, text, expected, window))
        else:
            raise EvalError(f"{where}: kind must be 'message' or 'query'")
    if not queries:
        raise EvalError(f"{path}: no queries")
    return Corpus(tuple(messages), tuple(queries))


def request_embedding(endpoint: str, model: str, text: str, timeout: float) -> tuple[list[float], float]:
    """Embed one text as the product does: a single input, timed from the request to the parsed response."""
    body = json.dumps({"model": model, "input": text}).encode("utf-8")
    request = urllib.request.Request(
        endpoint, data=body, headers={"Content-Type": "application/json"}, method="POST"
    )
    started = time.perf_counter()
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            payload = json.loads(response.read().decode("utf-8"))
    except (urllib.error.URLError, TimeoutError, OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
        raise EvalError(f"embedding request failed: {error}") from error
    elapsed = time.perf_counter() - started
    return parse_embedding(payload, model), elapsed


def parse_embedding(payload: Any, model: str) -> list[float]:
    """Validate the response of a one-input embedding request."""
    if not isinstance(payload, dict):
        raise EvalError("embedding response is not an object")
    if payload.get("model") != model:
        raise EvalError(f"embedding response names model {payload.get('model')!r}, expected {model!r}")
    data = payload.get("data")
    if not isinstance(data, list) or len(data) != 1 or not isinstance(data[0], dict):
        raise EvalError("embedding response must carry exactly one result")
    vector = data[0].get("embedding")
    if not isinstance(vector, list) or not vector:
        raise EvalError("embedding result has no vector")
    values: list[float] = []
    for item in vector:
        if isinstance(item, bool) or not isinstance(item, (int, float)) or not math.isfinite(item):
            raise EvalError("embedding vector contains a non-finite value")
        values.append(float(item))
    return values


def _normalise(vector: list[float]) -> list[float]:
    length = math.sqrt(sum(value * value for value in vector))
    if length == 0 or not math.isfinite(length):
        raise EvalError("embedding vector has no finite norm")
    return [value / length for value in vector]


def rank(query: list[float], candidates: list[tuple[str, list[float]]]) -> list[tuple[str, float]]:
    """Cosine order with a deterministic id tie-break, as the store's model+dimension filter then its ranking use."""
    query_unit = _normalise(query)
    scores = [(message_id, sum(a * b for a, b in zip(query_unit, _normalise(vector))))
              for message_id, vector in candidates]
    return sorted(scores, key=lambda item: (-item[1], item[0]))


def score(corpus: Corpus, model: str, endpoint: str, dimension: int, timeout: float) -> dict[str, Any]:
    """Embed every distinct message once, every query separately, and return per-query ranks and timing."""
    message_vectors: dict[str, list[float]] = {}
    for message_id, text in corpus.messages:
        vector = request_embedding(endpoint, model, text, timeout)[0]
        if len(vector) != dimension:
            raise EvalError(f"message {message_id!r} returned {len(vector)} dimensions, expected {dimension}")
        message_vectors[message_id] = vector

    ranks: list[tuple[str, str, int]] = []
    latencies: list[float] = []
    for query in corpus.queries:
        vector, elapsed = request_embedding(endpoint, model, query.text, timeout)
        if len(vector) != dimension:
            raise EvalError(f"query {query.id!r} returned {len(vector)} dimensions, expected {dimension}")
        latencies.append(elapsed)
        order = rank(vector, [(message_id, message_vectors[message_id]) for message_id, _ in query.window])
        position = next(index for index, (message_id, _) in enumerate(order, 1) if message_id == query.expected)
        ranks.append((query.id, query.expected, position))
    hits = sum(position <= TOP_K for _, _, position in ranks)
    ordered = sorted(latencies)
    p50 = statistics.median(ordered)
    p95 = ordered[max(0, math.ceil(0.95 * len(ordered)) - 1)]
    return {
        "model": model,
        "dimension": dimension,
        "queries": len(ranks),
        "window": WINDOW,
        "hits": hits,
        "recall": hits / len(ranks),
        "ranks": ranks,
        "query_p50_sec": p50,
        "query_p95_sec": p95,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Score an embedding model on the fixed recall corpus")
    parser.add_argument("--endpoint", default="http://127.0.0.1:6970/v1/embeddings")
    parser.add_argument("--model", required=True)
    parser.add_argument("--dimension", type=int, required=True)
    parser.add_argument("--cases", type=pathlib.Path, default=DEFAULT_CASES)
    parser.add_argument("--timeout", type=float, default=TIMEOUT_SEC)
    arguments = parser.parse_args(argv)
    try:
        if arguments.dimension <= 0:
            raise EvalError("--dimension must be positive")
        if arguments.timeout <= 0:
            raise EvalError("--timeout must be positive")
        corpus = load_corpus(arguments.cases)
        result = score(corpus, arguments.model, arguments.endpoint, arguments.dimension, arguments.timeout)
    except (EvalError, OSError) as error:
        print(f"embedding eval: {error}", file=sys.stderr)
        return 2
    print(f"{result['model']}: recall@8 {result['hits']}/{result['queries']} = {result['recall']:.1%}"
          f" (dimension {result['dimension']}, window {result['window']})")
    print(f"query embedding latency: p50 {result['query_p50_sec'] * 1000:.1f} ms, "
          f"p95 {result['query_p95_sec'] * 1000:.1f} ms")
    for query_id, expected, position in result["ranks"]:
        print(f"{query_id} expected={expected} rank={position}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

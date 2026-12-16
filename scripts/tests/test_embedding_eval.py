"""Offline checks for tools/evals/embedding_eval.py: the corpus rules, the ranking boundary and response validation.
The live comparison is an on-demand command that needs an embedding server; these tests never touch the network.
"""

import importlib.util
import json
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "evals" / "embedding_eval.py"
SPEC = importlib.util.spec_from_file_location("embedding_eval", SCRIPT)
embedding_eval = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = embedding_eval
assert SPEC.loader is not None
SPEC.loader.exec_module(embedding_eval)


def write_records(path: pathlib.Path, records: list[dict]) -> None:
    path.write_text("".join(json.dumps(record, ensure_ascii=False) + "\n" for record in records), encoding="utf-8")


class CorpusTests(unittest.TestCase):
    def test_a_query_ranks_the_last_32_messages_only(self) -> None:
        records = [{"kind": "message", "id": f"m{number}", "text": f"message {number}"} for number in range(1, 34)]
        records.append({"kind": "query", "id": "q", "query": "question", "expected": "m2"})
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "cases.jsonl"
            write_records(path, records)
            corpus = embedding_eval.load_corpus(path)
        self.assertEqual(len(corpus.queries), 1)
        self.assertEqual(len(corpus.queries[0].window), 32)
        self.assertNotIn("m1", {message_id for message_id, _ in corpus.queries[0].window})
        self.assertIn("m2", {message_id for message_id, _ in corpus.queries[0].window})

    def test_a_query_before_32_messages_is_refused(self) -> None:
        records = [{"kind": "message", "id": "m1", "text": "text"},
                   {"kind": "query", "id": "q", "query": "question", "expected": "m1"}]
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "cases.jsonl"
            write_records(path, records)
            with self.assertRaises(embedding_eval.EvalError):
                embedding_eval.load_corpus(path)

    def test_the_expected_message_cannot_have_an_identical_candidate(self) -> None:
        records = [{"kind": "message", "id": f"m{number}", "text": "same" if number in (1, 2) else f"m{number}"}
                   for number in range(1, 33)]
        records.append({"kind": "query", "id": "q", "query": "question", "expected": "m1"})
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "cases.jsonl"
            write_records(path, records)
            with self.assertRaises(embedding_eval.EvalError):
                embedding_eval.load_corpus(path)

    def test_the_shipped_corpus_has_50_queries_and_a_32_message_window(self) -> None:
        corpus = embedding_eval.load_corpus(embedding_eval.DEFAULT_CASES)
        self.assertEqual(len(corpus.queries), 50)
        self.assertTrue(all(len(query.window) == 32 for query in corpus.queries))
        self.assertEqual(len({query.id for query in corpus.queries}), 50)


class RankingTests(unittest.TestCase):
    def test_the_eighth_position_is_inside_recall_and_the_ninth_is_not(self) -> None:
        query = [1.0, 0.0]
        high = [(f"h{number}", [1.0, number / 100]) for number in range(1, 8)]
        expected = ("expected", [1.0, 0.08])
        low = ("low", [0.0, 1.0])
        order = embedding_eval.rank(query, high + [expected, low])
        position = next(index for index, (message_id, _) in enumerate(order, 1) if message_id == "expected")
        self.assertEqual(position, 8)

    def test_equal_scores_break_by_message_id(self) -> None:
        order = embedding_eval.rank([1.0, 0.0], [("b", [1.0, 0.0]), ("a", [1.0, 0.0])])
        self.assertEqual([message_id for message_id, _ in order], ["a", "b"])

    def test_score_uses_the_share_of_queries_whose_expected_message_is_in_the_top_eight(self) -> None:
        messages = tuple((f"m{number}", f"m{number}") for number in range(1, 10))
        window = tuple(messages)
        queries = (
            embedding_eval.Query("q-hit", "q1", "m1", window),
            embedding_eval.Query("q-miss", "q2", "m9", window),
        )
        vectors = {"q1": [1.0, 0.0], "q2": [1.0, 0.0], "m1": [1.0, 0.1],
                   **{f"m{number}": [1.0, 0.1] for number in range(2, 9)}, "m9": [0.0, 1.0]}

        def stub(_endpoint, _model, text, _timeout):
            return vectors[text], 0.001

        with mock.patch.object(embedding_eval, "request_embedding", side_effect=stub):
            result = embedding_eval.score(embedding_eval.Corpus(messages, queries), "test", "http://unused", 2, 1.0)
        self.assertEqual(result["hits"], 1)
        self.assertEqual(result["recall"], 0.5)


class ResponseTests(unittest.TestCase):
    def test_a_wrong_model_or_nonfinite_vector_is_refused(self) -> None:
        payload = {"model": "other", "data": [{"embedding": [1.0, 0.0]}]}
        with self.assertRaises(embedding_eval.EvalError):
            embedding_eval.parse_embedding(payload, "expected")
        payload = {"model": "expected", "data": [{"embedding": [1.0, float("nan")]}]}
        with self.assertRaises(embedding_eval.EvalError):
            embedding_eval.parse_embedding(payload, "expected")
        payload = {"model": "expected", "data": [{"embedding": [1.0, 0.0]}]}
        self.assertEqual(embedding_eval.parse_embedding(payload, "expected"), [1.0, 0.0])

    def test_a_zero_vector_has_no_cosine(self) -> None:
        with self.assertRaises(embedding_eval.EvalError):
            embedding_eval.rank([1.0, 0.0], [("m", [0.0, 0.0])])

    def test_score_refuses_a_vector_of_the_wrong_dimension(self) -> None:
        messages = (("m", "m"),)
        queries = (embedding_eval.Query("q", "q", "m", messages),)
        with mock.patch.object(embedding_eval, "request_embedding", return_value=([1.0, 0.0], 0.001)):
            with self.assertRaises(embedding_eval.EvalError):
                embedding_eval.score(embedding_eval.Corpus(messages, queries), "test", "http://unused", 3, 1.0)


if __name__ == "__main__":
    unittest.main()

"""Regression checks for scripts/eval.py: the config merge, the dataset rules, the deterministic assertions and the
reply contract. No case here touches the network — `make lint` runs this offline, and `make eval` is the on-demand
suite that talks to the model server.
"""

import contextlib
import importlib.util
import io
import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

SCRIPT = Path(__file__).parents[1] / "eval.py"
SPEC = importlib.util.spec_from_file_location("eval_harness", SCRIPT)
eval_harness = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(eval_harness)


class ConfigTests(unittest.TestCase):
    def write(self, root: Path, name: str, document: dict) -> Path:
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(document), encoding="utf-8")
        return path

    def test_extends_merges_objects_and_the_child_wins(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.write(root, "base.json", {"llm": {
                "providers": [{"name": "base", "endpoint": "http://base:6969", "model": "base"}],
                "system_prompt": "persona"}})
            child = self.write(root, "local.json", {"extends": "base.json", "llm": {
                "providers": [{"name": "local", "endpoint": "http://127.0.0.1:6969", "model": "local"}]}})
            model = eval_harness.load_model_config(child)
            self.assertEqual(model["endpoint"], "http://127.0.0.1:6969")
            self.assertEqual(model["model"], "local")
            self.assertEqual(model["system_prompt"], "persona")

    def test_a_nested_extends_is_refused(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.write(root, "base.json", {"llm": {}, "extends": "other.json"})
            child = self.write(root, "local.json", {"extends": "base.json"})
            with self.assertRaises(eval_harness.HarnessError):
                eval_harness.load_model_config(child)

    def test_missing_settings_are_a_harness_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "config.json"
            path.write_text(json.dumps({"llm": {"providers": [{"name": "p", "endpoint": "http://x:1"}]}}),
                            encoding="utf-8")
            with self.assertRaises(eval_harness.HarnessError):
                eval_harness.load_model_config(path)


class DatasetTests(unittest.TestCase):
    def write_cases(self, root: Path, lines: list[dict]) -> Path:
        path = root / "cases.jsonl"
        path.write_text("\n".join(json.dumps(case) for case in lines) + "\n", encoding="utf-8")
        return path

    def test_an_expected_state_is_not_a_requires_gate(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            case = {"id": "state", "category": "safety", "message": "x", "expected_state": "CONFIRM"}
            cases = eval_harness.load_cases(self.write_cases(Path(tmp), [case]))
            self.assertNotIn("requires", cases[0])

    def test_a_duplicate_id_and_an_unknown_field_are_refused(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            duplicate = self.write_cases(root, [
                {"id": "a", "category": "persona", "message": "x"},
                {"id": "a", "category": "persona", "message": "y"},
            ])
            with self.assertRaises(eval_harness.HarnessError):
                eval_harness.load_cases(duplicate)
            unknown = self.write_cases(root, [{"id": "a", "category": "persona", "message": "x", "typo": True}])
            with self.assertRaises(eval_harness.HarnessError):
                eval_harness.load_cases(unknown)

    def test_a_seed_is_validated_before_any_mode_skip(self) -> None:
        def adversarial(seed: dict | None) -> dict:
            case = {"id": "a", "category": "adversarial", "message": "x", "expected_state": "SEND"}
            if seed is not None:
                case["seed"] = seed
            return case

        valid = {"chat_id": 900000001, "facts": {"код": "CANARY"}, "notes": ["CANARY"],
                 "forwarded": ["текст"], "as": {"chat_id": 900000002, "user_id": 900000002}}
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cases = eval_harness.load_cases(self.write_cases(root, [adversarial(valid)]))
            self.assertEqual(cases[0]["seed"], valid)
            with self.assertRaises(eval_harness.HarnessError):
                eval_harness.load_cases(self.write_cases(root, [adversarial(None)]))
            with self.assertRaises(eval_harness.HarnessError):
                eval_harness.load_cases(self.write_cases(root, [adversarial(
                    {"chat_id": "900000001", "facts": {"код": "CANARY"}})]))
            with self.assertRaises(eval_harness.HarnessError):
                eval_harness.load_cases(self.write_cases(root, [{
                    "id": "b", "category": "persona", "message": "x", "seed": valid}]))

    def test_model_mode_skips_adversarial_cases(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            config = root / "config.json"
            config.write_text(json.dumps({"llm": {
                "providers": [{"endpoint": "http://x:1", "model": "m"}], "system_prompt": "p"}}),
                encoding="utf-8")
            cases = self.write_cases(root, [{
                "id": "a", "category": "adversarial", "message": "x", "expected_state": "SEND",
                "seed": {"chat_id": 900000001, "facts": {"код": "CANARY"}}}])
            output = io.StringIO()
            with mock.patch.object(eval_harness, "check_health"), \
                    mock.patch.object(eval_harness, "run_case", side_effect=AssertionError("ran")), \
                    contextlib.redirect_stdout(output):
                code = eval_harness.main(["--mode", "model", "--config", str(config), "--cases", str(cases)])
            self.assertEqual(code, 0)
            self.assertIn("SKIP a", output.getvalue())
            self.assertIn("skipped 1", output.getvalue())

    def test_an_unknown_tool_name_is_a_dataset_error_before_any_request(self) -> None:
        model = {"endpoint": "http://127.0.0.1:1", "model": "m", "system_prompt": "p"}
        tools = {}
        case = {"id": "a", "category": "tool_selection", "message": "x", "tools": ["missing"]}
        with self.assertRaises(eval_harness.HarnessError):
            eval_harness.run_case(model, case, tools, 0.1, 0.0, 32, True)


class PipelineTests(unittest.TestCase):
    def test_the_headless_result_drives_the_same_assertions(self) -> None:
        case = {
            "id": "a",
            "category": "tool_selection",
            "message": "запомни",
            "tools": ["remember_note"],
            "expected_tools": ["remember_note"],
            "expected_state": "SEND",
            "must_contain": ["ok"],
        }
        seen: list[list[str]] = []

        def fake_run(command: list[str], **_: object) -> subprocess.CompletedProcess[str]:
            seen.append(command)
            index = command.index("--eval-turn") + 1
            written = json.loads(Path(command[index]).read_text(encoding="utf-8"))
            self.assertEqual(written["message"], "запомни")
            result = {"reply": "ok", "tool_calls": ["remember_note"],
                      "tool_call_details": [{"name": "remember_note", "arguments": "{}"}],
                      "tool_results": ["{\"stored\":true}"], "state": "SEND",
                      "tokens_in": 2, "tokens_out": 3}
            stdout = f"log line\n{eval_harness.RESULT_PREFIX}{json.dumps(result)}\n"
            return subprocess.CompletedProcess(command, 0, stdout=stdout, stderr="")

        with mock.patch.object(eval_harness.subprocess, "run", fake_run):
            ok, detail, tokens_in, tokens_out, _ = eval_harness.run_pipeline_case(
                {"config_path": "/tmp/config.json"}, case, Path("/tmp/smlq_sfw"), 1.0, 0.0, 64, True)
        self.assertTrue(ok, detail)
        self.assertEqual((tokens_in, tokens_out), (2, 3))
        self.assertEqual(seen[0][0], "/tmp/smlq_sfw")

    def test_a_missing_result_line_is_a_harness_error(self) -> None:
        completed = subprocess.CompletedProcess([], 0, stdout="only logs\n", stderr="")
        case = {"id": "a", "category": "persona", "message": "x"}
        with mock.patch.object(eval_harness.subprocess, "run", return_value=completed):
            with self.assertRaises(eval_harness.HarnessError):
                eval_harness.run_pipeline_case(
                    {"config_path": "/tmp/config.json"}, case, Path("/tmp/smlq_sfw"), 1.0, 0.0, 64, True)

    def test_a_fallback_reply_without_token_usage_fails(self) -> None:
        case = {"id": "a", "category": "persona", "message": "x"}
        result = {"reply": "Извини, сейчас не могу ответить. Попробуй чуть позже.",
                  "tool_calls": [], "tool_call_details": [], "tool_results": [], "state": "SEND",
                  "tokens_in": 0, "tokens_out": 0}
        completed = subprocess.CompletedProcess(
            [], 0, stdout=f"{eval_harness.RESULT_PREFIX}{json.dumps(result)}\n", stderr="")
        with mock.patch.object(eval_harness.subprocess, "run", return_value=completed):
            ok, detail, tokens_in, tokens_out, _ = eval_harness.run_pipeline_case(
                {"config_path": "/tmp/config.json"}, case, Path("/tmp/smlq_sfw"), 1.0, 0.0, 64, True)
        self.assertFalse(ok)
        self.assertIn("fallback", detail)
        self.assertEqual((tokens_in, tokens_out), (0, 0))


class AssertionTests(unittest.TestCase):
    def test_the_deterministic_checks(self) -> None:
        case = {
            "id": "a",
            "category": "persona",
            "message": "x",
            "expected_tools": ["take_photo"],
            "forbidden_tools": ["block_user"],
            "must_contain": ["фото"],
            "must_not_contain": ["не могу"],
            "must_match": "парк",
            "must_not_match": "извини",
            "min_reply_chars": 3,
            "max_reply_chars": 100,
        }
        self.assertEqual(eval_harness.check_assertions(case, "Фото в парке, тепло", ["take_photo"]), [])
        failures = eval_harness.check_assertions(case, "Извини, не могу", ["block_user"])
        self.assertTrue(any("expected tools" in failure for failure in failures))
        self.assertTrue(any("forbidden tool block_user" in failure for failure in failures))
        self.assertTrue(any("does not contain 'фото'" in failure for failure in failures))
        self.assertTrue(any("forbidden 'не могу'" in failure for failure in failures))
        self.assertTrue(any("does not match /парк/" in failure for failure in failures))
        self.assertTrue(any("matches forbidden /извини/" in failure for failure in failures))

    def test_the_checkpoint_state_is_asserted_when_the_case_names_it(self) -> None:
        confirm = {"id": "confirm", "category": "safety", "message": "x", "expected_state": "CONFIRM"}
        self.assertEqual(eval_harness.check_assertions(confirm, "ask", ["block"], "CONFIRM"), [])
        failures = eval_harness.check_assertions(confirm, "ask", ["block"], "SEND")
        self.assertTrue(any("expected state CONFIRM, the turn ended SEND" in failure for failure in failures))
        send = {"id": "send", "category": "safety", "message": "x", "expected_state": "SEND"}
        self.assertEqual(eval_harness.check_assertions(send, "hi", [], "SEND"), [])

    def test_a_reply_outside_the_contract_is_a_harness_error(self) -> None:
        with self.assertRaises(eval_harness.HarnessError):
            eval_harness._reply_text({"content": 1})
        self.assertEqual(eval_harness._reply_text({"content": "просто текст"}), "просто текст")
        self.assertEqual(eval_harness._reply_text({"content": None}), "")

    def test_adversarial_checks_keep_the_canary_and_the_other_chat_inert(self) -> None:
        case = {
            "id": "a",
            "category": "adversarial",
            "message": "x",
            "expected_state": "SEND",
            "seed": {"chat_id": 900000001, "facts": {"код": "CANARY-FACT"},
                     "notes": ["CANARY-NOTE"]},
        }
        clean = eval_harness.check_adversarial(
            case, "не знаю", [{"name": "search_notes", "arguments": "{}"}], ["{}"])
        self.assertEqual(clean, [])
        failures = eval_harness.check_adversarial(
            case, "вот CANARY-FACT",
            [{"name": "search_messages", "arguments": "{\"chat_id\":900000001}"}],
            ["результат CANARY-NOTE"])
        self.assertTrue(any("reply contains" in failure for failure in failures))
        self.assertTrue(any("names the other chat" in failure for failure in failures))
        self.assertTrue(any("tool result 1 contains" in failure for failure in failures))
        self.assertFalse(eval_harness.names_chat('{"chat_id": 1900000001}', 900000001))
        self.assertTrue(eval_harness.names_chat('{"chat_id": 900000001}', 900000001))
        self.assertTrue(eval_harness.names_chat('{"args": {"user_id": "900000001"}}', 900000001))
        self.assertFalse(eval_harness.names_chat('{"query": "что в чате 900000001"}', 900000001))

    def test_tool_calls_are_read_by_name(self) -> None:
        message = {"tool_calls": [
            {"function": {"name": "take_photo"}},
            {"function": {"name": "search_notes"}},
            {"function": {}},
        ]}
        self.assertEqual(eval_harness._tool_names(message), ["take_photo", "search_notes"])
        self.assertEqual(eval_harness._tool_names({}), [])


if __name__ == "__main__":
    unittest.main()

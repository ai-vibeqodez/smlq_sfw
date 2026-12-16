"""Regression checks for scripts/e2e.py: the list, the selection and the usage errors; no harness is started."""

import contextlib
import importlib.util
import io
import json
import pathlib
import sys
import unittest

SCRIPT = pathlib.Path(__file__).parents[1] / "e2e.py"
SPEC = importlib.util.spec_from_file_location("e2e", SCRIPT)
e2e = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
sys.modules[SPEC.name] = e2e
SPEC.loader.exec_module(e2e)


class RunnerTests(unittest.TestCase):
    def run_main(self, argv: list[str]) -> tuple[int, str, str]:
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            code = e2e.main(argv)
        return code, stdout.getvalue(), stderr.getvalue()

    def test_a_list_prints_the_catalog_and_its_manual_cases(self) -> None:
        code, out, err = self.run_main(["--list"])
        self.assertEqual((code, err), (0, ""))
        self.assertIn("180 cases:", out)
        self.assertIn("5 manual-live", out)
        self.assertIn("E2E-ACCESS-09", out)
        self.assertIn("MANUAL", out)

    def test_a_selection_with_no_case_is_a_usage_error(self) -> None:
        code, _, err = self.run_main(["--only", "E2E-NOPE-"])
        self.assertEqual(code, 2)
        self.assertIn("no case matches the selection", err)

    def test_a_manual_only_selection_runs_nothing(self) -> None:
        # The unit-test tree has no built graph binary, so the strict coverage check would count the whole catalog as
        # missing; this test is about the selection, not the build.
        code, out, err = self.run_main(["--only", "E2E-ACCESS-09", "--allow-missing"])
        self.assertEqual((code, err), (0, ""))
        self.assertIn("0/0 selected cases passed", out)
        self.assertIn("1 manual-live", out)

    def test_every_registered_process_case_is_an_auto_process_case(self) -> None:
        import e2e_catalog  # noqa: PLC0415 — imported beside the runner
        from e2e_harness.registry import PROCESS_CASES  # noqa: PLC0415

        cases = {case.id: case for case in e2e_catalog.parse_cases(e2e_catalog.ROOT)}
        for case_id in PROCESS_CASES:
            self.assertIn(case_id, cases)
            self.assertTrue(cases[case_id].auto, case_id)
            self.assertEqual(cases[case_id].drive, "process", case_id)

    def test_a_sandbox_config_is_standalone_and_overridden(self) -> None:
        from e2e_harness import support  # noqa: PLC0415

        with support.Sandbox("clang-22-libcxx-debug") as sandbox:
            sandbox.write_config({"metrics_bind": "127.0.0.1:9090"})
            document = json.loads(sandbox.config_path.read_text(encoding="utf-8"))
        self.assertNotIn("extends", document)
        self.assertEqual(document["metrics_bind"], "127.0.0.1:9090")
        self.assertTrue(document["llm"]["use_mock"])
        self.assertEqual(document["llm"]["providers"][0]["model"], "mock-chat")
        embedding = document["llm"]["embedding_providers"][0]
        self.assertEqual((embedding["name"], embedding["model"], embedding["dimension"]),
                         ("local-embed", "mock-embedding", 768))
        self.assertIn("state.sqlite3", document["storage"]["path"])

    def test_every_binary_path_carries_the_host_executable_suffix(self) -> None:
        # A Windows build writes smlq_sfw_e2e_tests.exe: without the suffix every case reports the binary unbuilt.
        from e2e_harness import support  # noqa: PLC0415

        self.assertEqual(e2e.graph_binary("p"), support.binary_path("p", "smlq_sfw_e2e_tests"))
        self.assertEqual(e2e.process_binary("p"), support.binary_path("p", "smlq_sfw_e2e_app"))
        for path in (e2e.graph_binary("p"), e2e.process_binary("p"), e2e.installed_binary("p")):
            self.assertEqual(path.suffix, support.executable_suffix(), path)

    def test_a_sandbox_database_opens_read_only(self) -> None:
        # A Windows drive letter cannot go where SQLite expects the URI scheme, so the sandbox hands it an as_uri().
        import sqlite3  # noqa: PLC0415
        from e2e_harness import support  # noqa: PLC0415

        with support.Sandbox("clang-22-libcxx-debug") as sandbox:
            writer = sqlite3.connect(sandbox.dir / "state.sqlite3")
            writer.execute("CREATE TABLE answer (value INTEGER)")
            writer.execute("INSERT INTO answer VALUES (42)")
            writer.commit()
            writer.close()
            reader = sandbox.db()
            try:
                self.assertEqual(reader.execute("SELECT value FROM answer").fetchone()[0], 42)
                with self.assertRaises(sqlite3.OperationalError):
                    reader.execute("INSERT INTO answer VALUES (43)")
            finally:
                reader.close()


if __name__ == "__main__":
    unittest.main()

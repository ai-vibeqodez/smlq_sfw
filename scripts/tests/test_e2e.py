"""Regression checks for scripts/e2e.py: the list, the selection, the usage errors and the text-only coverage; no
harness is started."""

import contextlib
import importlib.util
import io
import json
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

SCRIPT = pathlib.Path(__file__).parents[1] / "e2e.py"
SPEC = importlib.util.spec_from_file_location("e2e", SCRIPT)
e2e = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
sys.modules[SPEC.name] = e2e
SPEC.loader.exec_module(e2e)

# One auto case of the catalog grammar, as scripts/tests/test_e2e_catalog.py spells it.
CASE = """### E2E-T-01 — the husband's message is answered
- **Tag:** [auto-e2e] · drive=graph · source: RULE-T
- **Setup:** a fresh database
- **Action:** the husband sends a text
- **Assert:**
  - reply: one message
"""
SOURCES_LINE = "e2e: implemented set read from the sources (*.cpp tags + the process registry)"


class RunnerTests(unittest.TestCase):
    def run_main(self, argv: list[str]) -> tuple[int, str, str]:
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            code = e2e.main(argv)
        return code, stdout.getvalue(), stderr.getvalue()

    def with_case(self, root: pathlib.Path, source: bytes | None = None) -> pathlib.Path:
        """The one catalog case under docs/e2e/ of this tree, and the given bytes as app/tests/e2e/x_test.cpp
        when given."""
        pages = root / "docs" / "e2e"
        pages.mkdir(parents=True)
        (pages / "x.md").write_text(CASE, encoding="utf-8")
        path = root / "app" / "tests" / "e2e" / "x_test.cpp"
        if source is not None:
            path.parent.mkdir(parents=True)
            path.write_bytes(source)
        return path

    def source_coverage(self, root: pathlib.Path) -> tuple[int, str, str]:
        """`--coverage --sources` over one tree: the .cpp tags are read under ROOT, the process cases from the real
        scripts/ registry."""
        with mock.patch.object(e2e, "ROOT", root):
            return self.run_main(["--coverage", "--sources"])

    def test_a_list_prints_the_catalog_and_its_manual_cases(self) -> None:
        code, out, err = self.run_main(["--list"])
        self.assertEqual((code, err), (0, ""))
        self.assertIn("183 cases:", out)
        self.assertIn("6 manual-live", out)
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

    def test_a_source_read_over_a_tree_without_a_tag_fails_naming_the_case(self) -> None:
        # docs/E2E_SCENARIOS.md, The `make e2e` contract: an [auto-e2e] case with no implementation fails the run.
        with tempfile.TemporaryDirectory() as folder:
            root = pathlib.Path(folder)
            self.with_case(root)
            code, out, err = self.source_coverage(root)
        self.assertEqual((code, err), (1, ""))
        self.assertIn(SOURCES_LINE, out)
        self.assertIn("e2e: 0/1 auto cases implemented, 0 manual-live", out)
        self.assertIn("missing: E2E-T-01", out)

    def test_a_tag_in_a_cpp_file_under_the_tree_is_its_case_implementation(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = pathlib.Path(folder)
            self.with_case(root, b'TEST_CASE("t", "[e2e][E2E-T-01]") {}\n')
            code, out, err = self.source_coverage(root)
        self.assertEqual((code, err), (0, ""))
        self.assertIn("e2e: 1/1 auto cases implemented, 0 manual-live", out)
        self.assertNotIn("missing:", out)

    def test_a_cpp_file_that_is_not_utf8_is_one_finding_and_no_summary(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = pathlib.Path(folder)
            path = self.with_case(root, b"// caf\xe9\n")
            code, out, err = self.source_coverage(root)
        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        (line,) = err.splitlines()
        self.assertTrue(line.startswith(f"e2e: {path.relative_to(root)}: cannot be read ("), line)
        self.assertTrue(line.endswith(")"), line)
        self.assertNotIn("missing:", line)

    def test_a_registry_that_does_not_import_is_one_finding_and_no_summary(self) -> None:
        # None under the registry's own name fails the import whether or not the module is already in sys.modules;
        # None under the package's name alone would be served from sys.modules once another test imported it.
        with mock.patch.dict(sys.modules, {"e2e_harness.registry": None}):
            code, out, err = self.source_coverage(e2e.ROOT)
        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        (line,) = err.splitlines()
        self.assertTrue(line.startswith("e2e: scripts/e2e_harness/registry.py does not import ("), line)
        self.assertIn("None in sys.modules)", line)

    def test_a_source_read_over_the_repository_finds_every_auto_case_implemented(self) -> None:
        # docs/E2E_SCENARIOS.md: every [auto-e2e] case is implemented, by a .cpp tag or a registered process case.
        # The count comes from the catalog parser, so a new case does not move this file.
        auto = sum(case.auto for case in e2e.e2e_catalog.parse_cases(e2e.ROOT))
        code, out, err = self.source_coverage(e2e.ROOT)
        self.assertEqual((code, err), (0, ""))
        self.assertIn(SOURCES_LINE, out)
        self.assertIn(f"e2e: {auto}/{auto} auto cases implemented", out)
        self.assertNotIn("missing:", out)

    def test_a_list_from_the_sources_prints_the_provenance_and_every_auto_case_as_a_test(self) -> None:
        # The --list above with the implemented set read from the sources: no binary is listed.
        cases = e2e.e2e_catalog.parse_cases(e2e.ROOT)
        auto = sum(case.auto for case in cases)
        code, out, err = self.run_main(["--list", "--sources"])
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(out.splitlines()[0], SOURCES_LINE)
        self.assertEqual(sum(line.startswith("TEST") for line in out.splitlines()), auto)
        self.assertNotIn("MISSING", out)
        self.assertIn(f"\n{len(cases)} cases: {auto} implemented, 0 missing, {len(cases) - auto} manual-live", out)

    def test_sources_without_coverage_or_list_is_a_usage_error(self) -> None:
        code, out, err = self.run_main(["--sources"])
        self.assertEqual(code, 2)
        self.assertIn("--sources needs --coverage or --list", err)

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

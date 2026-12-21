"""Regression checks for the E2E catalog grammar: the repository's 182 cases, and the errors a bad catalog raises.

The cases build throwaway `docs/e2e/` trees and read them with `scripts/e2e_catalog.py`; nothing here runs a harness.
"""

import pathlib
import sys
import tempfile
import unittest

import importlib.util

SCRIPT = pathlib.Path(__file__).parents[1] / "e2e_catalog.py"
SPEC = importlib.util.spec_from_file_location("e2e_catalog", SCRIPT)
e2e_catalog = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
sys.modules[SPEC.name] = e2e_catalog  # a dataclass needs its module registered before it is executed
SPEC.loader.exec_module(e2e_catalog)

CASE = """### E2E-T-01 — the husband's message is answered
- **Tag:** [auto-e2e] · drive=graph · source: RULE-T
- **Setup:** a fresh database
- **Action:** the husband sends a text
- **Assert:**
  - reply: one message
"""

MANUAL = """### E2E-T-02 — a live login
- **Tag:** [manual-live] · drive=telegram-live · source: DEPLOYMENT
- **Setup:** a real account
- **Action:** log in
- **Assert:**
  - reply: the operator sees the bot online
- **Auto-blocked:** a terminal only
"""


class CatalogTests(unittest.TestCase):
    def catalog(self, pages: dict[str, str]) -> pathlib.Path:
        root = pathlib.Path(tempfile.mkdtemp())
        e2e = root / "docs" / "e2e"
        e2e.mkdir(parents=True)
        for name, text in pages.items():
            (e2e / name).write_text(text, encoding="utf-8")
        return root

    def test_the_repository_catalog_is_the_expected_size(self) -> None:
        cases = e2e_catalog.parse_cases(e2e_catalog.ROOT)
        self.assertEqual(len(cases), 182)
        self.assertEqual(sum(case.auto for case in cases), 176)
        self.assertEqual(sum(not case.auto for case in cases), 6)
        self.assertEqual(len({case.id for case in cases}), len(cases))

    def test_auto_cases_use_the_two_implemented_drives_and_live_cases_are_manual(self) -> None:
        for case in e2e_catalog.parse_cases(e2e_catalog.ROOT):
            self.assertIn(case.drive, {"graph", "process", "telegram-live"}, case.id)
            if case.auto:
                self.assertIn(case.drive, {"graph", "process"}, case.id)
            else:
                self.assertEqual(case.drive, "telegram-live", case.id)

    def test_a_case_without_a_tag_is_an_error(self) -> None:
        root = self.catalog({"x.md": CASE.replace("- **Tag:** [auto-e2e] · drive=graph · source: RULE-T\n", "")})
        with self.assertRaisesRegex(e2e_catalog.CatalogError, "has no Tag line"):
            e2e_catalog.parse_cases(root)

    def test_a_duplicate_id_is_an_error(self) -> None:
        root = self.catalog({"x.md": CASE, "y.md": CASE})
        with self.assertRaisesRegex(e2e_catalog.CatalogError, "already defined"):
            e2e_catalog.parse_cases(root)

    def test_a_manual_case_is_parsed_as_manual(self) -> None:
        root = self.catalog({"x.md": MANUAL})
        (case,) = e2e_catalog.parse_cases(root)
        self.assertFalse(case.auto)
        self.assertEqual(case.drive, "telegram-live")

    def test_select_filters_by_id_prefix_and_drive(self) -> None:
        cases = e2e_catalog.parse_cases(e2e_catalog.ROOT)
        chosen = e2e_catalog.select(cases, "E2E-ACCESS-", False, False)
        self.assertEqual({case.id for case in chosen}, {f"E2E-ACCESS-{n:02d}" for n in range(1, 11)})
        self.assertTrue(all(case.drive == "graph" for case in e2e_catalog.select(cases, None, True, False)))
        self.assertTrue(all(case.drive == "process" for case in e2e_catalog.select(cases, None, False, True)))

    def test_coverage_splits_implemented_missing_and_manual(self) -> None:
        cases = e2e_catalog.parse_cases(e2e_catalog.ROOT)
        complete, missing, manual = e2e_catalog.coverage(cases, {"E2E-ACCESS-01"})
        self.assertEqual([case.id for case in complete], ["E2E-ACCESS-01"])
        self.assertEqual(len(missing), 175)
        self.assertEqual(len(manual), 6)


if __name__ == "__main__":
    unittest.main()

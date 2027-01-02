#!/usr/bin/env python3
"""The on-demand end-to-end suite: every `[auto-e2e]` case in `docs/e2e/*.md`, one test each.

`drive=graph` cases live in `build/<preset>/app/smlq_sfw_e2e_tests` (Catch2, tagged `[e2e][E2E-…]`); `drive=process`
cases are Python functions registered in `scripts/e2e_harness/registry.py`. The runner selects, executes and reports
them, and checks the catalog's coverage. It is never part of `make local-gate`, exactly like `make eval`.

    python3 scripts/e2e.py --list
    python3 scripts/e2e.py --coverage
    python3 scripts/e2e.py --only E2E-CHAT-
    python3 scripts/e2e.py --graph-only

Exit codes: 0 all selected and implemented cases passed, 1 a case failed, an auto case is missing (under `--strict`),
or under `--sources` a `.cpp` cannot be read or the registry does not import, 2 the harness could not run (catalog,
binary, Docker or usage). `[manual-live]` cases are listed and never executed.
"""
from __future__ import annotations

import argparse
import json
import pathlib
import re
import subprocess
import sys
import traceback
import tempfile
import xml.etree.ElementTree as ElementTree

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import e2e_catalog  # noqa: E402 — the shared catalog grammar beside this script
from e2e_harness import support  # noqa: E402 — it owns the build-tree layout and the `.exe` suffix

PROJECT = "smlq_sfw"
ID_RE = re.compile(r"E2E-[A-Z]+-\d{2}")


class HarnessError(Exception):
    """The suite could not run: a usage, catalog, binary or Docker error, never a case failure."""


def graph_binary(preset: str) -> pathlib.Path:
    return support.binary_path(preset, f"{PROJECT}_e2e_tests")


def process_binary(preset: str) -> pathlib.Path:
    return support.binary_path(preset, f"{PROJECT}_e2e_app")


def installed_binary(preset: str) -> pathlib.Path:
    return ROOT / "dist" / preset / "bin" / f"{PROJECT}{support.executable_suffix()}"


def _listing(binary: pathlib.Path) -> dict[str, str]:
    """Test name -> catalog ID, from Catch2's JSON listing; empty when the binary has not been built yet."""
    if not binary.exists():
        return {}
    try:
        result = subprocess.run([str(binary), "--list-tests", "--reporter", "json"], cwd=ROOT, capture_output=True,
                                text=True, timeout=120, check=False)
    except OSError as error:
        raise HarnessError(f"cannot run '{binary}': {error}") from error
    if result.returncode != 0:
        raise HarnessError(f"'{binary} --list-tests' failed: {result.stderr.strip()}")
    try:
        document = json.loads(result.stdout)
    except json.JSONDecodeError as error:
        raise HarnessError(f"'{binary} --list-tests' answered no JSON: {error}") from error
    names: dict[str, str] = {}
    for test in document.get("listings", {}).get("tests", []):
        for tag in test.get("tags", []):
            if ID_RE.fullmatch(tag):
                names[test["name"]] = tag
    return names


def process_tests() -> dict[str, object]:
    """The registered process cases, or an empty mapping when the harness package does not import."""
    # Inside the try, so a harness that does not import reads as no case.
    try:
        from e2e_harness.registry import PROCESS_CASES  # noqa: PLC0415
    except ImportError:
        return {}
    return dict(PROCESS_CASES)


def run_graph(binary: pathlib.Path, names: dict[str, str], ids: list[str], timeout: int) -> tuple[dict[str, str], list[str]]:
    """Run the selected graph cases in one Catch2 invocation; return (ID -> PASS|FAIL, failure messages)."""
    selected_names = [name for name, case_id in names.items() if case_id in ids]
    if not selected_names:
        return {}, []
    spec = ",".join(f"[{case_id}]" for case_id in ids)
    with tempfile.NamedTemporaryFile(suffix=".xml", delete=False) as report:
        report_path = pathlib.Path(report.name)
    try:
        result = subprocess.run([str(binary), spec, "--reporter", "junit", "--out", str(report_path)], cwd=ROOT,
                                capture_output=True, text=True, timeout=timeout, check=False)
        statuses: dict[str, str] = {}
        failures: list[str] = []
        try:
            suite = ElementTree.parse(report_path).getroot()
        except (ElementTree.ParseError, OSError):
            suite = None
        if suite is not None:
            for testcase in suite.iter("testcase"):
                case_id = names.get(testcase.get("name", ""))
                if case_id is None:
                    continue
                if testcase.find("failure") is not None or testcase.find("error") is not None:
                    statuses[case_id] = "FAIL"
                    failures.append(f"{case_id}: {testcase.get('name', '')}")
                else:
                    statuses[case_id] = "PASS"
        for case_id in ids:
            if case_id not in statuses:
                statuses[case_id] = "FAIL"
                failures.append(f"{case_id}: no result in the Catch2 report")
        if result.returncode != 0 and not failures:
            failures.append(f"graph binary exited {result.returncode}: {result.stderr.strip()}")
        return statuses, failures
    except subprocess.TimeoutExpired as error:
        raise HarnessError(f"graph suite timed out after {timeout}s") from error
    finally:
        report_path.unlink(missing_ok=True)


def parse_arguments(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Run the end-to-end scenario catalog.")
    parser.add_argument("--preset", default="clang-22-libcxx-debug", help="the build preset holding the e2e targets")
    parser.add_argument("--allow-missing", dest="strict", action="store_false",
                        help="report an unimplemented [auto-e2e] case without failing the run")
    parser.set_defaults(strict=True)
    parser.add_argument("--only", help="run only IDs with this prefix (or this full ID)")
    parser.add_argument("--graph-only", action="store_true", help="run only drive=graph cases")
    parser.add_argument("--process-only", action="store_true", help="run only drive=process cases")
    parser.add_argument("--list", action="store_true", help="print every case and its implementation status")
    parser.add_argument("--coverage", action="store_true", help="print the implementation coverage and exit")
    parser.add_argument("--sources", action="store_true",
                        help="with --coverage or --list, read the implemented set from the sources alone: the "
                             "[E2E-…] tags in *.cpp under app/ and lib/ plus the process registry; no binary is listed")
    parser.add_argument("--timeout", type=int, default=900, help="the graph invocation timeout, seconds")
    parser.add_argument("--verbose", action="store_true", help="print every result, not only failures")
    parser.add_argument("--keep", action="store_true", help="keep the process sandboxes (the process harness uses it)")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_arguments(sys.argv[1:] if argv is None else argv)
    if args.sources and not (args.coverage or args.list):
        print("e2e: --sources needs --coverage or --list", file=sys.stderr)
        return 2
    try:
        cases = e2e_catalog.parse_cases(ROOT)
        if args.sources:
            implemented = e2e_catalog.source_implemented(ROOT)
            names = {}  # the run path alone reads it, and --sources never reaches that path
        else:
            names = _listing(graph_binary(args.preset))
            process = process_tests()
            implemented = set(names.values()) | set(process)
        complete, missing, manual = e2e_catalog.coverage(cases, implemented)
    except e2e_catalog.SourceReadError as error:
        for finding in error.findings:
            print(f"e2e: {finding}", file=sys.stderr)
        return 1
    except (e2e_catalog.CatalogError, HarnessError) as error:
        print(f"e2e: {error}", file=sys.stderr)
        return 2

    if args.sources:
        print("e2e: implemented set read from the sources (*.cpp tags + the process registry)")
    if args.list:
        for case in cases:
            status = "MANUAL" if not case.auto else ("TEST" if case.id in implemented else "MISSING")
            print(f"{status:7} {case.id:16} {case.drive:14} {case.title}")
        print(f"\n{len(cases)} cases: {len(complete)} implemented, {len(missing)} missing, {len(manual)} manual-live")
        return 0
    if args.coverage:
        print(f"e2e: {len(complete)}/{len(complete) + len(missing)} auto cases implemented, {len(manual)} manual-live")
        if missing:
            print("missing: " + " ".join(case.id for case in missing))
        return 0 if not missing or not args.strict else 1

    selected = e2e_catalog.select(cases, args.only, args.graph_only, args.process_only)
    if not selected:
        print("e2e: no case matches the selection", file=sys.stderr)
        return 2
    selected_ids = {case.id for case in selected if case.auto}
    graph_ids = [case.id for case in selected if case.auto and case.drive == "graph"]
    process_ids = [case.id for case in selected if case.auto and case.drive == "process"]
    statuses: dict[str, str] = {}
    failures: list[str] = []

    for case in selected:
        if not case.auto:
            statuses[case.id] = "MANUAL"
    if graph_ids:
        try:
            for case_id in graph_ids:
                graph_statuses, graph_failures = run_graph(graph_binary(args.preset), names, [case_id], args.timeout)
                statuses.update(graph_statuses)
                failures.extend(graph_failures)
        except HarnessError as error:
            print(f"e2e: {error}", file=sys.stderr)
            return 2
    proxy_ids = [case_id for case_id in process_ids if case_id not in process and case_id in names.values()]
    if proxy_ids:
        try:
            for case_id in proxy_ids:
                graph_statuses, graph_failures = run_graph(graph_binary(args.preset), names, [case_id], args.timeout)
                statuses.update(graph_statuses)
                failures.extend(graph_failures)
        except HarnessError as error:
            print(f"e2e: {error}", file=sys.stderr)
            return 2
    for case_id in process_ids:
        if case_id in proxy_ids:
            continue
        runner = process.get(case_id)
        if runner is None:
            statuses[case_id] = "MISSING"
            continue
        try:
            from e2e_harness import support  # noqa: PLC0415 — only the process cases need it

            with support.Sandbox(args.preset, args.keep) as sandbox:
                runner(sandbox)
            statuses[case_id] = "PASS"
        except support.HarnessError as error:
            print(f"e2e: {error}", file=sys.stderr)
            support.MOCK.stop()
            return 2
        except Exception:  # the case owns its assertion type; the runner reports and continues
            statuses[case_id] = "FAIL"
            failures.append(f"{case_id}: {traceback.format_exc().strip()}")
    if process_ids:
        from e2e_harness import support  # noqa: PLC0415

        support.MOCK.stop()
    for case_id in selected_ids:
        statuses.setdefault(case_id, "MISSING")

    order = {case.id: index for index, case in enumerate(selected)}
    for case_id in sorted(statuses, key=order.get):
        if args.verbose or statuses[case_id] not in {"PASS", "MANUAL"}:
            print(f"{statuses[case_id]:7} {case_id}")
    executed = [case_id for case_id in selected_ids if statuses[case_id] != "MISSING"]
    passed = [case_id for case_id in selected_ids if statuses[case_id] == "PASS"]
    missing_selected = [case_id for case_id in selected_ids if statuses[case_id] == "MISSING"]
    print(f"e2e: {len(passed)}/{len(executed)} selected cases passed, "
          f"{len(missing_selected)} missing, {len(selected) - len(selected_ids)} manual-live")
    for failure in failures:
        print(f"  FAIL {failure}", file=sys.stderr)
    if failures or (args.strict and (missing_selected or missing)):
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""The E2E catalog grammar: one place that reads `docs/e2e/*.md`, for `docs_check.py` and `scripts/e2e.py`.

A case is a `### E2E-<KIND>-<NN> — title` heading, a `Tag` line holding exactly one of `[auto-e2e]` / `[manual-live]`
and a `drive=` token, and its block up to the next heading. Fences are blanked before any structure is read, so a
snippet's `#` comment is never a heading and its `curl` lines never count. The checker validates the full grammar; the
runner only needs the identity, tag and drive, but both read the same regular expressions.
"""
from __future__ import annotations

import dataclasses
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
E2E_INDEX = "docs/E2E_SCENARIOS.md"
MAX_E2E_LINES = 200
CASE_RE = re.compile(r"^### (E2E-([A-Z]+)-(\d{2})) — (.+)")
TAG_LINE_RE = re.compile(r"^- \*\*Tag:\*\*(.*)$", re.MULTILINE)
DRIVE_RE = re.compile(r"\bdrive=([a-z-]+)\b")
FIELD_RE = re.compile(r"^- \*\*(Tag|Setup|Action|Assert):\*\*", re.MULTILINE)
ASSERT_RE = re.compile(r"^\s+- ([a-z_]+):", re.MULTILINE)
# The surfaces a scenario can assert on, one per observable half of the running bot. A new surface is added here and
# in docs/E2E_SCENARIOS.md together, so a case can never assert on something no runner can read.
ASSERT_SURFACES = ("action", "db", "exit", "health", "log", "metrics", "reply", "trace")
TAGS = ("[auto-e2e]", "[manual-live]")
FENCE_RE = re.compile(r"(?ms)^\s*```.*?^\s*```")
# A test's tag as `TEST_CASE("…", "[e2e][E2E-<KIND>-<NN>]")` spells it in a .cpp: what the text-only coverage read
# counts as an implementation, for a tree that has no build to list.
SOURCE_TAG_RE = re.compile(r"\[(E2E-[A-Z]+-\d{2})\]")


class CatalogError(Exception):
    """The catalog cannot be read as a case list: a real error, never a silent skip."""


class SourceReadError(Exception):
    """The text-only read cannot say what is implemented: a `.cpp` it cannot read, or a registry that does not import.
    `findings` holds one line per cause, for the runner to print instead of a coverage summary."""

    def __init__(self, findings: list[str]):
        super().__init__("; ".join(findings))
        self.findings = findings


def blank(match: re.Match[str]) -> str:
    """The match with its non-newline characters replaced, so line numbers survive the stripping."""
    return re.sub(r"[^\n]", " ", match.group(0))


def relative(path: pathlib.Path, root: pathlib.Path) -> str:
    return str(path.relative_to(root))


@dataclasses.dataclass(frozen=True)
class Case:
    """One catalog case as the runner selects and reports it."""

    id: str
    kind: str
    number: str
    file: str
    title: str
    tag: str  # "auto-e2e" | "manual-live"
    drive: str  # "graph" | "process" | "telegram-live"
    line: int

    @property
    def auto(self) -> bool:
        return self.tag == "auto-e2e"


def e2e_pages(root: pathlib.Path = ROOT) -> list[pathlib.Path]:
    return sorted(root.glob("docs/e2e/*.md"))


def parse_cases(root: pathlib.Path = ROOT) -> list[Case]:
    """Every case in `docs/e2e/*.md`, in file and line order; raises CatalogError on a case without its identity."""
    cases: list[Case] = []
    seen: dict[str, str] = {}
    for path in e2e_pages(root):
        name = relative(path, root)
        body = FENCE_RE.sub(blank, path.read_text(encoding="utf-8")).splitlines()
        starts = [index for index, line in enumerate(body) if line.startswith("#")]
        for position, start in enumerate(starts):
            if not body[start].startswith("### "):
                continue
            heading = CASE_RE.match(body[start])
            if not heading:
                continue  # docs_check reports a `###` heading that is not a case; the runner reads cases only.
            block = "\n".join(body[start:starts[position + 1] if position + 1 < len(starts) else len(body)])
            tag_line = TAG_LINE_RE.search(block)
            if tag_line is None:
                raise CatalogError(f"{name}:{start + 1}: {heading.group(1)} has no Tag line")
            tags = [tag for tag in TAGS if tag in tag_line.group(1)]
            if len(tags) != 1:
                raise CatalogError(
                    f"{name}:{start + 1}: {heading.group(1)} has {len(tags)} tag classes, expected exactly one")
            drive = DRIVE_RE.search(tag_line.group(1))
            if drive is None:
                raise CatalogError(f"{name}:{start + 1}: {heading.group(1)} has no drive=")
            case_id = heading.group(1)
            if (previous := seen.get(case_id)) is not None:
                raise CatalogError(f"{name}:{start + 1}: {case_id} is already defined in {previous}")
            seen[case_id] = name
            cases.append(Case(id=case_id, kind=heading.group(2), number=heading.group(3), file=name,
                              title=heading.group(4).strip(), tag=tags[0][1:-1], drive=drive.group(1),
                              line=start + 1))
    return cases


def select(cases: list[Case], only: str | None, graph_only: bool, process_only: bool) -> list[Case]:
    """The cases a run covers: `--only` is a prefix or a full ID, and the two drive filters compose with it."""
    chosen = cases
    if only:
        chosen = [case for case in chosen if case.id.startswith(only) or case.id == only]
    if graph_only:
        chosen = [case for case in chosen if case.drive == "graph"]
    if process_only:
        chosen = [case for case in chosen if case.drive == "process"]
    return chosen


def coverage(cases: list[Case], implemented: set[str]) -> tuple[list[Case], list[Case], list[Case]]:
    """(auto cases with a test, auto cases missing one, manual-live cases) for the whole catalog."""
    auto = [case for case in cases if case.auto]
    return ([case for case in auto if case.id in implemented],
            [case for case in auto if case.id not in implemented],
            [case for case in cases if not case.auto])


def source_implemented(root: pathlib.Path = ROOT) -> set[str]:
    """The implemented IDs a text-only read finds: every `[E2E-<KIND>-<NN>]` tag in a `.cpp` under `app/` or `lib/`,
    with the registered process cases. The floor under the built binary's listing, which needs a build.

    Raises SourceReadError when a file cannot be read or the registry does not import: a set guessed past either
    reports cases as missing that are not.
    """
    implemented: set[str] = set()
    findings: list[str] = []
    for name in ("app", "lib"):
        folder = root / name
        if not folder.is_dir():
            continue  # a tree without the directory holds no tag
        for path in sorted(folder.rglob("*.cpp")):
            try:
                text = path.read_text(encoding="utf-8")
            except (OSError, UnicodeDecodeError) as error:
                findings.append(f"{path.relative_to(root)}: cannot be read ({error})")
                continue
            implemented.update(SOURCE_TAG_RE.findall(text))
    scripts = str(pathlib.Path(__file__).resolve().parent)
    if scripts not in sys.path:
        sys.path.insert(0, scripts)  # the tests load this module by file path, so the package is not importable yet
    try:
        from e2e_harness.registry import PROCESS_CASES  # noqa: PLC0415 — only a coverage read needs the harness
    except ImportError as error:
        findings.append(f"scripts/e2e_harness/registry.py does not import ({error})")
    if findings:
        raise SourceReadError(findings)
    implemented.update(PROCESS_CASES)
    return implemented

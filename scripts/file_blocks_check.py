#!/usr/bin/env python3
"""Enforces the `/** @file */` block of `docs/CODING_CONVENTIONS.md`, Comments: File role.

Every `.hpp` and `.cpp` under `app/` and `lib/` carries the block — the two source patterns Doxyfile reads under them,
so the check and the generator agree — and Doxygen cannot report a file without one while EXTRACT_ALL is set, so this
guard does: `make docs` runs it first, and `on_pr_push__main_docs` runs it on every pull request, so a file without
its block fails the pull request that adds it instead of the pages job after the merge. The block is the `@file` text
anywhere in the file — the `grep -q` the docs recipe once ran — so `make docs` fails on the tree it always did, and
an unreadable file counts as a missing block. Two edges differ from the `find` the `docs` recipe ran: a symlink named
`.hpp` is checked — `find -P` skipped it, `Path.is_file()` follows it, and Doxygen reads it too — and a file named
exactly `.hpp` or `.cpp` is skipped — `find` matched it and Doxygen reads it too, but `Path.suffix` is empty there,
as it is for `lines_check.py`; the name is not one a source file carries. Run from the repository root:
    python3 scripts/file_blocks_check.py    # make file-blocks-check: one line per file without a block, exit 1
"""
from __future__ import annotations

import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
SOURCE_DIRS = ("app", "lib")
# Doxyfile's FILE_PATTERNS, its two C++ source entries: the source files Doxygen reads under app/ and lib/ are the
# ones checked here.
SOURCE_SUFFIXES = {".hpp", ".cpp"}
BLOCK = b"@file"


def has_block(path: pathlib.Path) -> bool:
    """The block's text anywhere in the file, not a parsed comment; a file that cannot be read has none."""
    try:
        return BLOCK in path.read_bytes()
    except OSError:
        return False


def sources(root: pathlib.Path) -> list[pathlib.Path]:
    """Every .hpp and .cpp under app/ and lib/, sorted — the C++ set Doxygen reads."""
    found = [path for directory in SOURCE_DIRS for path in (root / directory).rglob("*")]
    return sorted(path for path in found if path.is_file() and path.suffix in SOURCE_SUFFIXES)


def main(root: pathlib.Path = ROOT) -> int:
    paths = sources(root)
    missing = [path for path in paths if not has_block(path)]
    if missing:
        for path in missing:
            print(f"{path.relative_to(root).as_posix()}: no @file block", file=sys.stderr)
        return 1
    print(f"file-blocks-check: {len(paths)} files, every one with a @file block")
    return 0


if __name__ == "__main__":
    sys.exit(main())

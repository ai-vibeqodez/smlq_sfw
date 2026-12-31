"""Regression checks for scripts/file_blocks_check.py: the `/** @file */` block every .hpp and .cpp under app/ and
lib/ carries, the extensions it covers, and the tree.

Every case builds a throwaway repository in a temporary directory (`app/` and `lib/` with files of a chosen content)
and drives `main()` — what the script did, never a copy of it.
"""

import contextlib
import importlib.util
import io
import tempfile
import unittest
from pathlib import Path
from unittest import mock

SCRIPT = Path(__file__).parents[1] / "file_blocks_check.py"
SPEC = importlib.util.spec_from_file_location("file_blocks_check", SCRIPT)
file_blocks_check = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(file_blocks_check)

# The two extensions the rule names (CODING_CONVENTIONS, Comments: File role) and Doxyfile reads, restated here so a
# member dropped from the script fails a test.
DOCUMENTED_SUFFIXES = {".hpp", ".cpp"}


def repo(tmp: str, files: dict[str, str]) -> Path:
    """The temporary repository: one file per entry, with the given content."""
    root = Path(tmp)
    for name, content in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
    return root


class FileBlocksCheckTests(unittest.TestCase):
    def run_main(self, root: Path) -> tuple[int, str, str]:
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            status = file_blocks_check.main(root)
        return status, out.getvalue(), err.getvalue()

    def test_a_header_without_the_block_fails_and_is_named(self) -> None:
        files = {"app/main.cpp": "/** @file main.cpp */\n", "lib/core/include/core/anything.hpp": "#pragma once\n"}
        with tempfile.TemporaryDirectory() as tmp:
            status, out, err = self.run_main(repo(tmp, files))
        self.assertEqual((status, out, err), (1, "", "lib/core/include/core/anything.hpp: no @file block\n"))

    def test_a_tree_where_every_file_carries_the_block_passes_with_the_file_count(self) -> None:
        files = {
            "app/main.cpp": "/** @file main.cpp */\n",
            "lib/core/include/core/anything.hpp": "/** @file anything.hpp */\n",
        }
        with tempfile.TemporaryDirectory() as tmp:
            status, out, err = self.run_main(repo(tmp, files))
        self.assertEqual((status, err), (0, ""))
        self.assertEqual(out, "file-blocks-check: 2 files, every one with a @file block\n")

    def test_one_line_per_offender_sorted_by_path(self) -> None:
        files = {"lib/b.cpp": "int b;\n", "app/a.cpp": "int a;\n"}
        with tempfile.TemporaryDirectory() as tmp:
            status, out, err = self.run_main(repo(tmp, files))
        self.assertEqual((status, out), (1, ""))
        self.assertEqual(err.splitlines(), ["app/a.cpp: no @file block", "lib/b.cpp: no @file block"])

    def test_only_hpp_and_cpp_under_app_and_lib_count(self) -> None:
        files = {
            "app/legacy.h": "#pragma once\n",  # not one of the two patterns Doxyfile reads
            "lib/x/legacy.cxx": "int x;\n",
            "lib/notes.md": "# notes\n",
            "cmake/outside.hpp": "#pragma once\n",
            "app/main.cpp": "/** @file main.cpp */\n",
        }
        self.assertEqual(file_blocks_check.SOURCE_SUFFIXES, DOCUMENTED_SUFFIXES)
        with tempfile.TemporaryDirectory() as tmp:
            status, out, err = self.run_main(repo(tmp, files))
        self.assertEqual((status, err), (0, ""))
        self.assertEqual(out, "file-blocks-check: 1 files, every one with a @file block\n")

    def test_the_block_is_the_text_anywhere_in_the_file(self) -> None:
        """The predicate of the `grep -q "@file"` `make docs` once ran: not a parsed comment, not the first line, so
        `make docs` fails on the same tree as before the guard became a script."""
        files = {"lib/x/any.hpp": "// @file\n", "app/main.cpp": "int main() {}\n// @file\n"}
        with tempfile.TemporaryDirectory() as tmp:
            status, out, err = self.run_main(repo(tmp, files))
        self.assertEqual((status, err), (0, ""))
        self.assertEqual(out, "file-blocks-check: 2 files, every one with a @file block\n")

    def test_a_file_that_cannot_be_read_counts_as_blockless(self) -> None:
        """The `grep -q` on an unreadable file, pinned so it holds under root too: a mock refuses that one path and
        lets every other read through, where a chmod would stop nothing."""
        files = {
            "app/main.cpp": "/** @file main.cpp */\n",
            "lib/x/unreadable.hpp": "/** @file unreadable.hpp */\n",
        }
        real_read = Path.read_bytes

        def read_or_refuse(path: Path) -> bytes:
            if path.name == "unreadable.hpp":
                raise PermissionError(13, "Permission denied", str(path))
            return real_read(path)

        unreadable = mock.patch.object(Path, "read_bytes", autospec=True, side_effect=read_or_refuse)
        with tempfile.TemporaryDirectory() as tmp, unreadable:
            status, out, err = self.run_main(repo(tmp, files))
        self.assertEqual((status, out, err), (1, "", "lib/x/unreadable.hpp: no @file block\n"))


if __name__ == "__main__":
    unittest.main()

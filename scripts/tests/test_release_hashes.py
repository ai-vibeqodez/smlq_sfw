"""Regression checks for scripts/release_hashes.py: the report's exact contents, its sidecar, and every way to fail."""

import contextlib
import hashlib
import importlib.util
import io
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

SCRIPT = Path(__file__).parents[1] / "release_hashes.py"
SPEC = importlib.util.spec_from_file_location("release_hashes", SCRIPT)
release_hashes = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(release_hashes)

TDLIB = "8b3e5b7f2c81dd2f9db7d57fa4b0ce33f7d5f91311cb3bdaab72875c1c802781"
MODEL = "4958a5dfc41390e319418e7e6c317bc74d4fe9c3089ed8880394ed3a051292f6"
RECIPE = f'''class TdlibConan(ConanFile):
    version = "1.8.71"
    def source(self):
        get(self, "https://github.com/tdlib/td/archive/{TDLIB}.tar.gz", sha256="{TDLIB}")
'''


def sha(text: str) -> str:
    return hashlib.sha256(text.encode()).hexdigest()


class ReleaseHashesTests(unittest.TestCase):
    def root(self, tmp: str, manifest: str | None = None, recipe: str = RECIPE) -> Path:
        root = Path(tmp)
        (root / "conan" / "recipes" / "tdlib").mkdir(parents=True)
        (root / "docker").mkdir()
        (root / "VERSION").write_text("1.2.3\n", encoding="utf-8")
        (root / "conan" / "conan.lock").write_text("lock\n", encoding="utf-8")
        (root / release_hashes.TDLIB_RECIPE).write_text(recipe, encoding="utf-8")
        (root / release_hashes.MODELS).write_text(
            manifest or f"# a comment\n\n{MODEL}  model.gguf\n", encoding="utf-8")
        return root

    def run_main(self, root: Path, *argv: str) -> tuple[int, str]:
        out, err = io.StringIO(), io.StringIO()
        with (
            patch.object(release_hashes, "ROOT", root),
            patch.object(release_hashes.sys, "argv", ["release_hashes.py", *argv]),
            contextlib.redirect_stdout(out),
            contextlib.redirect_stderr(err),
        ):
            status = release_hashes.main()
        return status, out.getvalue() + err.getvalue()

    def test_the_report_prints_the_version_the_lock_the_tdlib_pin_and_the_models(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = self.root(tmp)
            status, output = self.run_main(root)
        self.assertEqual(status, 0)
        self.assertEqual(
            output,
            "smlq_sfw 1.2.3 release hashes\n"
            "dependencies:\n"
            f"  {sha('lock\n')}  conan/conan.lock\n"
            f"  {TDLIB}  TDLib source archive (conan/recipes/tdlib/conanfile.py)\n"
            "models:\n"
            f"  {MODEL}  model.gguf\n",
        )

    def test_the_output_sidecar_carries_the_same_report(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = self.root(tmp)
            target = Path(tmp) / "hashes.txt"
            status, output = self.run_main(root, "--output", str(target))
            self.assertEqual(status, 0)
            self.assertEqual(target.read_text(encoding="utf-8"), output)

    def test_a_malformed_manifest_exits_two_and_never_zero(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = self.root(tmp, manifest="not-a-hash  model.gguf\n")
            status, output = self.run_main(root)
        self.assertEqual(status, 2)
        self.assertIn("docker/model-hashes.txt:1", output)

    def test_a_recipe_without_a_pinned_source_exits_two(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = self.root(tmp, recipe="class TdlibConan(ConanFile):\n    version = '1.8.71'\n")
            status, output = self.run_main(root)
        self.assertEqual(status, 2)
        self.assertIn(release_hashes.TDLIB_RECIPE, output)

    def test_a_missing_dependency_file_exits_two(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = self.root(tmp)
            (root / release_hashes.LOCK).unlink()
            status, output = self.run_main(root)
        self.assertEqual(status, 2)
        self.assertIn("conan/conan.lock", output)

    def test_the_repository_manifest_pins_all_three_models_and_the_template(self) -> None:
        version, _, models = release_hashes.report(release_hashes.ROOT)
        self.assertTrue(version)
        self.assertEqual(
            {name for _, name in models},
            {"Qwen4-35B-A3B-Uncensored-Heretic-v2-UD-Q4_K_XL-00001-of-00002.gguf",
             "Qwen4-35B-A3B-Uncensored-Heretic-v2-UD-Q4_K_XL-00002-of-00002.gguf",
             "mmproj-Qwen4-35B-A3B-BF16.gguf",
             "nomic-embed-text-v1.5.Q8_0.gguf",
             "bge-reranker-v2-m3-Q8_0.gguf"},
        )


if __name__ == "__main__":
    unittest.main()

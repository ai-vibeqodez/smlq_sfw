"""The release's dependency and model hashes: what the release workflow reports before anything is published.

The dependency side is the locked Conan closure's file and the TDLib archive recipe pin, both read from the checkout.
The model side is `docker/model-hashes.txt`, the manifest of the files the volume serves and the chat template
llama.cpp loads beside them; it is the same list docs/DOCKER.md names. Nothing here reads a model file: the report
states the pins the release is configured to run, so a release without the multi-gigabyte volume still records them.

Exit codes: 0 when the report was written, 2 when a file is missing or a pin cannot be read. It is never a silent 0:
a release with no hash report must not look like one with a report.
"""

import argparse
import hashlib
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
VERSION = "VERSION"
LOCK = "conan/conan.lock"
TDLIB_RECIPE = "conan/recipes/tdlib/conanfile.py"
MODELS = "docker/model-hashes.txt"


def digest(path: pathlib.Path) -> str:
    """The SHA-256 of one file, read in chunks so a lockfile is never loaded whole."""
    hasher = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            hasher.update(block)
    return hasher.hexdigest()


def tdlib_source(recipe: str) -> str:
    """The source archive hash the TDLib recipe pins; a recipe that no longer names one is a failed report."""
    found = re.search(r'sha256="([0-9a-f]{64})"', recipe)
    if found is None:
        raise ValueError(f"{TDLIB_RECIPE} carries no 64-character sha256 literal")
    return found.group(1)


def model_pins(text: str) -> list[tuple[str, str]]:
    """The manifest's `<sha256>  <name>` rows, ignoring blank and `#` comment lines."""
    pins: list[tuple[str, str]] = []
    for number, line in enumerate(text.splitlines(), start=1):
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        parts = stripped.split()
        if len(parts) != 2 or not re.fullmatch(r"[0-9a-f]{64}", parts[0]):
            raise ValueError(f"{MODELS}:{number}: expected `sha256  filename`")
        pins.append((parts[0], parts[1]))
    if not pins:
        raise ValueError(f"{MODELS} carries no model pin")
    return pins


def report(root: pathlib.Path) -> tuple[str, list[tuple[str, str]], list[tuple[str, str]]]:
    """The release version, its dependency hashes and its model pins, read from `root`."""
    version = (root / VERSION).read_text(encoding="utf-8").strip()
    if not version:
        raise ValueError(f"{VERSION} is empty")
    dependency = [
        (digest(root / LOCK), "conan/conan.lock"),
        (tdlib_source((root / TDLIB_RECIPE).read_text(encoding="utf-8")),
         "TDLib source archive (conan/recipes/tdlib/conanfile.py)"),
    ]
    models = model_pins((root / MODELS).read_text(encoding="utf-8"))
    return version, dependency, models


def render(version: str, dependency: list[tuple[str, str]], models: list[tuple[str, str]]) -> str:
    """The report in the order a reader compares it: version, dependency pins, model pins."""
    lines = [f"smlq_sfw {version} release hashes", "dependencies:"]
    lines.extend(f"  {digest}  {name}" for digest, name in dependency)
    lines.append("models:")
    lines.extend(f"  {digest}  {name}" for digest, name in models)
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", metavar="PATH", help="also write the same report to PATH")
    args = parser.parse_args()
    try:
        version, dependency, models = report(ROOT)
        text = render(version, dependency, models)
        if args.output:
            pathlib.Path(args.output).write_text(text, encoding="utf-8")
    except (OSError, ValueError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 2
    print(text, end="")
    return 0


if __name__ == "__main__":
    sys.exit(main())

"""Save a named source/binary snapshot without overwriting prior baselines."""
import argparse
import hashlib
import json
import re
import shutil
import zipfile
from pathlib import Path


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--name", required=True)
    parser.add_argument("--executable", type=Path, required=True)
    args = parser.parse_args()
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", args.name):
        parser.error("name must contain only letters, digits, dot, underscore or hyphen")
    executable = args.executable.resolve()
    if not executable.is_file():
        parser.error("executable does not exist")
    output = root / "baselines" / args.name
    output.mkdir(parents=True, exist_ok=False)
    files = [root / name for name in ("CMakeLists.txt", "README.md", ".gitignore")]
    for name in ("src", "include", "tests", "tools", "data", "docs", "experiments/configs"):
        files.extend(path for path in (root / name).rglob("*")
                     if path.is_file() and "__pycache__" not in path.parts)
    with zipfile.ZipFile(output / "source.zip", "w", zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(files):
            archive.write(path, path.relative_to(root))
    shutil.copy2(executable, output / executable.name)
    manifest = {"id": args.name, "source_files": {str(path.relative_to(root)).replace("\\", "/"): digest(path) for path in sorted(files)},
                "sha256": {"source.zip": digest(output / "source.zip"), executable.name: digest(output / executable.name)}}
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Saved immutable-by-convention snapshot: {output}")
    print(json.dumps(manifest["sha256"], indent=2))


if __name__ == "__main__":
    main()

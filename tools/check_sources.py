#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Source checks for CI: SPDX header (BLD-8), no raw non-ASCII characters outside the catalogs (BLD-7),
and catalogs with the same keys and placeholders, every key used in src/, no percent sign (L10N-4)."""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SPDX = "SPDX-License-Identifier: AGPL-3.0-or-later"
CODE_SUFFIXES = {".cpp", ".hpp", ".h", ".in", ".cmake", ".py", ".sh", ".ps1", ".cmd", ".txt", ".mc", ".wxs"}
CATALOG_DIRS = ("l10n/",)


def tracked_files() -> list[str]:
    out = subprocess.run(["git", "ls-files", "-co", "--exclude-standard"], cwd=ROOT, capture_output=True,
                         text=True, check=True).stdout
    return [line for line in out.splitlines() if line]


def needs_spdx(path: str) -> bool:
    p = Path(path)
    if path.startswith(("src/", "tests/", "tools/", "cmake/", "packaging/", "l10n/")) or p.name == "CMakeLists.txt":
        return p.suffix in CODE_SUFFIXES or p.suffix == ".po" or p.name == "Dockerfile"
    return False


def catalog(path: Path) -> dict[str, str]:
    entries: dict[str, str] = {}
    msgid = None
    for line in path.read_text(encoding="utf-8").splitlines():
        m = re.match(r'^msgid "(.*)"$', line)
        if m:
            msgid = m.group(1)
            continue
        m = re.match(r'^msgstr "(.*)"$', line)
        if m and msgid:
            entries[msgid] = m.group(1)
            msgid = None
    return entries


def main() -> int:
    errors = []
    for path in tracked_files():
        full = ROOT / path
        if not full.is_file():
            continue
        data = full.read_bytes()
        if needs_spdx(path) and SPDX.encode() not in data[:400]:
            errors.append(f"{path}: missing SPDX header")
        if path.startswith(("src/", "tests/", "tools/", "cmake/", "packaging/")) and not path.startswith(CATALOG_DIRS):
            for number, line in enumerate(data.split(b"\n"), 1):
                if any(b > 0x7F for b in line):
                    errors.append(f"{path}:{number}: raw non-ASCII character (use an escape sequence)")
    catalogs = sorted((ROOT / "l10n").glob("*.po"))
    base = catalog(ROOT / "l10n" / "en-US.po")
    for cat in catalogs:
        entries = catalog(cat)
        for key in sorted(set(base) ^ set(entries)):
            errors.append(f"{cat.name}: key {key} missing in {'it' if key in base else 'en-US.po'}")
        for key in sorted(set(base) & set(entries)):
            a = sorted(set(re.findall(r"\{\d\}", base[key])))
            b = sorted(set(re.findall(r"\{\d\}", entries[key])))
            if a != b:
                errors.append(f"{cat.name}: placeholders of {key} differ: {a} vs {b}")
        for key, text in entries.items():
            if key and "%" in text:
                errors.append(f"{cat.name}: {key}: no percent sign (Windows message table syntax)")
    used = set()
    for path in tracked_files():
        if path.startswith("src/") and Path(path).suffix in {".cpp", ".hpp"} and (ROOT / path).is_file():
            used |= set(re.findall(r'"((?:err|msg|help|warn)_[a-z0-9_]*[a-z0-9])"', (ROOT / path).read_text(encoding="utf-8")))
    for key in sorted(used - set(base)):
        errors.append(f"en-US.po: key {key} is used in src/ but missing")
    for e in errors:
        print(e)
    print("source checks ok" if not errors else f"{len(errors)} problems")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Merges Cobertura reports of several platforms per file and line (spec TST-5).

A line counts as covered if any report covers it. Lines marked with
"// coverage: excluded - <reason>" and files marked in their first lines with
"// coverage: excluded file - <reason>" are left out and listed. Lines that hold only closing braces
are not code (compilers attribute epilogues and exception cleanup of return values to them).
Exit code 1 below 100 %.

Every .cpp file under src/ must appear in at least one report; --not-measured <prefix> names
directories that this run cannot measure (e.g. src/platform/macos/ without a Mac).

Usage: coverage_merge.py [--out merged.xml] [--not-measured <prefix>]... report.xml...
"""
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MARKER = re.compile(r"//\s*coverage: excluded - (.+)$")
FILE_MARKER = re.compile(r"//\s*coverage: excluded file - (.+)$")
BRACES = re.compile(r"^\s*[})\]]+;?\s*(//.*)?$")


def normalize(filename: str, source_roots: list[str]) -> str | None:
    """Repository-relative path with forward slashes, only for files under src/."""
    name = filename.replace("\\", "/")
    candidates = [name] + [r.replace("\\", "/").rstrip("/") + "/" + name for r in source_roots]
    for c in candidates:
        m = re.search(r"(?:^|/)(src/.+)$", c)
        if m:
            return m.group(1)
    return None


def read_report(path: Path, lines: dict[str, dict[int, bool]]) -> None:
    tree = ET.parse(path)
    roots = [s.text or "" for s in tree.iter("source")]
    for cls in tree.iter("class"):
        rel = normalize(cls.get("filename", ""), roots)
        if rel is None:
            continue
        file_lines = lines.setdefault(rel, {})
        for line in cls.iter("line"):
            number = int(line.get("number"))
            hit = int(line.get("hits", "0")) > 0
            file_lines[number] = file_lines.get(number, False) or hit


def main(argv: list[str]) -> int:
    out = None
    reports = []
    not_measured: list[str] = []
    it = iter(argv)
    for arg in it:
        if arg == "--out":
            out = next(it)
        elif arg == "--not-measured":
            not_measured.append(next(it))
        else:
            reports.append(Path(arg))
    if not reports:
        print(__doc__)
        return 2

    lines: dict[str, dict[int, bool]] = {}
    for r in reports:
        read_report(r, lines)

    total = covered = 0
    missing: list[str] = []
    excluded: list[str] = []
    for rel in sorted(lines):
        source = (ROOT / rel).read_text(encoding="utf-8").splitlines()
        whole = next((m for m in map(FILE_MARKER.search, source[:5]) if m), None)
        if whole:
            excluded.append(f"{rel}: whole file: {whole.group(1).strip()}")
            continue
        for number, hit in sorted(lines[rel].items()):
            text = source[number - 1] if number <= len(source) else ""
            if BRACES.match(text):
                continue
            m = MARKER.search(text)
            if m:
                excluded.append(f"{rel}:{number}: {m.group(1).strip()}")
                continue
            total += 1
            if hit:
                covered += 1
            else:
                missing.append(f"{rel}:{number}: {text.strip()}")

    unmeasured = []
    for source in sorted((ROOT / "src").rglob("*.cpp")):
        rel = source.relative_to(ROOT).as_posix()
        if rel not in lines and not any(rel.startswith(p) for p in not_measured):
            unmeasured.append(rel)
    for u in unmeasured:
        print(f"not measured {u}")

    percent = 100.0 if total == 0 else 100.0 * covered / total
    for e in excluded:
        print(f"excluded  {e}")
    for m in missing:
        print(f"uncovered {m}")
    print(f"line coverage: {covered}/{total} = {percent:.2f} % ({len(excluded)} excluded lines)")

    if out:
        root = ET.Element("coverage", {"line-rate": f"{percent / 100:.4f}", "version": "switchyard-pipe-merge"})
        classes = ET.SubElement(ET.SubElement(ET.SubElement(root, "packages"), "package", {"name": "switchyard-pipe"}),
                                "classes")
        for rel in sorted(lines):
            cls = ET.SubElement(classes, "class", {"name": rel, "filename": rel})
            lines_el = ET.SubElement(cls, "lines")
            for number, hit in sorted(lines[rel].items()):
                ET.SubElement(lines_el, "line", {"number": str(number), "hits": "1" if hit else "0"})
        ET.ElementTree(root).write(out, encoding="utf-8", xml_declaration=True)

    return 0 if covered == total and not unmeasured else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

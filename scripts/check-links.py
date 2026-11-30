#!/usr/bin/env python3
"""Fails when a link in a tracked Markdown file does not resolve (spec 16).

    scripts/check-links.py [repository]

Checks links to files in the repository and to headings (`file.md#heading`,
`#heading`). Links to other sites are not fetched: tests never leave the
machine (spec 14).
"""

import pathlib
import re
import subprocess
import sys

LINK = re.compile(r"!?\[[^\]]*\]\(\s*<?([^)\s>]+)>?(?:\s+\"[^\"]*\")?\s*\)")
FENCE = re.compile(r"^\s*(```|~~~)")
INLINE_CODE = re.compile(r"`[^`]*`")
HEADING = re.compile(r"^#{1,6}\s+(.*?)\s*#*\s*$")
EXTERNAL = re.compile(r"^[a-zA-Z][a-zA-Z0-9+.-]*:")


def prose_lines(path):
    """Yields (line number, text) outside fenced code blocks, inline code removed."""
    fenced = False
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if FENCE.match(line):
            fenced = not fenced
            continue
        if not fenced:
            yield number, INLINE_CODE.sub("", line), line


def slug(heading):
    """The anchor GitHub gives a heading."""
    text = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", heading)
    text = re.sub(r"[`*_]", "", text).strip().lower()
    text = re.sub(r"[^\w\- ]", "", text)
    return text.replace(" ", "-")


def anchors(path, cache={}):
    if path not in cache:
        found = set()
        for _, _, raw in prose_lines(path):
            match = HEADING.match(raw)
            if match:
                base = slug(match.group(1))
                candidate, count = base, 0
                while candidate in found:
                    count += 1
                    candidate = f"{base}-{count}"
                found.add(candidate)
        cache[path] = found
    return cache[path]


def main():
    root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).parent.parent)
    root = root.resolve()
    listed = subprocess.run(
        ["git", "ls-files", "--", "*.md", ":!reference/"],
        cwd=root, check=True, capture_output=True, text=True,
    ).stdout.splitlines()

    problems = []
    for relative in listed:
        source = root / relative
        if not source.is_file():
            continue
        for number, text, _ in prose_lines(source):
            for target in LINK.findall(text):
                if EXTERNAL.match(target):
                    continue
                file_part, _, anchor = target.partition("#")
                if file_part.startswith("/"):
                    destination = root / file_part.lstrip("/")
                elif file_part:
                    destination = source.parent / file_part
                else:
                    destination = source
                destination = destination.resolve()
                if not destination.exists() or root not in (destination, *destination.parents):
                    problems.append(f"{relative}:{number}: '{target}' does not exist")
                elif anchor and destination.suffix == ".md" and anchor.lower() not in anchors(destination):
                    problems.append(f"{relative}:{number}: '{target}' has no such heading")

    for problem in problems:
        print(f"broken-link: {problem}")
    if problems:
        print(f"check-links: {len(problems)} problem(s)", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

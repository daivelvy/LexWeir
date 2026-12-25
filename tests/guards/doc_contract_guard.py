#!/usr/bin/env python3
"""Repository documentation & pure-Issues contract guard.

Enforces three multi-contributor invariants:
1. Zero broken relative Markdown links across the entire repository.
2. Zero legacy 'aigw' / '__AIGW_SEC_' placeholder drift in tracked docs or C++ code.
3. Pure-Issues Anti-Poisoning Gate: Proposals and task cards live in GitHub Issues,
   NOT inside `docs/rfcs/` in Git. Keep `docs/` strictly for merged `main` truth
   (`docs/subsystems/`) and evergreen contributor/coding guides.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path


def _is_excluded_rel_path(rel_parts: tuple[str, ...]) -> bool:
    for part in rel_parts:
        if part in {".git", ".worktrees", "build"} or part.startswith("build-"):
            return True
    return False


def main() -> int:
    repo = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
    errors: list[str] = []

    link_re = re.compile(r"\[[^\]]+\]\((?!https?://|mailto:|#)([^)]+)\)")

    # 1. Check all Markdown files for broken relative links & legacy 'aigw' drift
    # Filter on repo-relative parts (never absolute Path.parts) so running inside
    # `.worktrees/<branch>/` does not accidentally exclude every file into false-green!
    md_files = [
        p for p in sorted(repo.rglob("*.md"))
        if not _is_excluded_rel_path(p.relative_to(repo).parts)
    ]
    if len(md_files) < 6:
        errors.append(
            f"[EMPTY_SCAN_TRAP] Expected at least 6 Markdown files under {repo}, found {len(md_files)}."
        )

    for md in md_files:
        rel_md = md.relative_to(repo).as_posix()
        text = md.read_text(encoding="utf-8")

        if "aigw" in text.lower():
            errors.append(f"[LEGACY_NAMING] {rel_md}: contains deprecated identifier 'aigw'; use 'lexweir' / '__LEXW_SEC_'.")

        # Strip fenced code blocks before scanning Markdown links
        stripped = re.sub(r"```.*?```", "", text, flags=re.DOTALL)
        for match in link_re.finditer(stripped):
            raw_link = match.group(1).split("#", 1)[0].strip()
            if not raw_link:
                continue
            target_path = (md.parent / raw_link).resolve()
            if not target_path.exists():
                errors.append(f"[BROKEN_DOC_LINK] {rel_md}: relative link '{match.group(1)}' does not exist.")

    # 2. Check C++ sources under src/ and tests/ for legacy 'aigw' drift
    for folder in ("src", "tests"):
        base = repo / folder
        if not base.exists():
            continue
        for cpp in sorted(base.rglob("*")):
            if cpp.suffix in {".hpp", ".h", ".cpp", ".cc"}:
                text = cpp.read_text(encoding="utf-8")
                if "aigw" in text.lower():
                    errors.append(
                        f"[LEGACY_NAMING] {cpp.relative_to(repo).as_posix()}: contains deprecated 'aigw' token."
                    )

    # 3. Forbid committing proposal/RFC specs inside docs/rfcs/ (pure GitHub Issues mode)
    rfcs_dir = repo / "docs" / "rfcs"
    if rfcs_dir.exists():
        errors.append(
            "[PROPOSAL_IN_REPO] docs/rfcs/ exists on disk. Proposals and task cards belong in GitHub Issues "
            "(see docs/contributors.md and scripts/seed_github_issues.sh), not inside the repository."
        )

    if errors:
        print(f"Documentation & Pure-Issues Contract Guard FAILED ({len(errors)} issue(s)):", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    print(f"[DOC GUARD OK] Verified {len(md_files)} Markdown files, pure-Issues layout, and zero legacy naming drift.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

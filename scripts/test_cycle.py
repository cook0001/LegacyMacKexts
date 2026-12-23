#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

"""Per-kext RC test-cycle tracking, release note rendering, and readiness gating."""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any

TAG_RE = re.compile(r"^([A-Za-z0-9_]+)-v([0-9]+\.[0-9]+\.[0-9]+)(?:-([0-9A-Za-z.-]+))?$")
CYCLE_META_RE = re.compile(r"<!--\s*lmk-cycle-meta:(\{.*?\})\s*-->")
CYCLE_TITLE_RE = re.compile(r"^Test Cycle:\s*([A-Za-z0-9_]+-v[0-9]+\.[0-9]+\.[0-9]+-[0-9A-Za-z.-]+)\s*$")
CHECKSUMS_BLOCK_RE = re.compile(
    r"<!--\s*lmk-checksums:start\s*-->\s*```text\s*(.*?)\s*```\s*<!--\s*lmk-checksums:end\s*-->",
    re.DOTALL,
)
IGNORED_LABELS = {"invalid", "duplicate", "wontfix"}


@dataclass(frozen=True)
class ParsedTag:
    tag: str
    kext: str
    version: str
    prerelease: str

    @property
    def is_prerelease(self) -> bool:
        return bool(self.prerelease)

    @property
    def archive_stem(self) -> str:
        return f"{self.kext}-{self.version}" + (f"-{self.prerelease}" if self.prerelease else "")


@dataclass(frozen=True)
class HardwareReport:
    number: int
    author: str
    kext: str
    tag: str
    version: str
    machine: str
    macos: str
    outcome: str
    verified: bool
    state: str


def parse_tag(tag: str) -> ParsedTag:
    m = TAG_RE.match((tag or "").strip())
    if not m:
        raise ValueError(f"Invalid tag '{tag}': expected <KextName>-vX.Y.Z or <KextName>-vX.Y.Z-<prerelease>")
    return ParsedTag(tag=m.group(0), kext=m.group(1), version=m.group(2), prerelease=m.group(3) or "")


def sanitize_md(text: str, max_len: int = 80) -> str:
    cleaned = re.sub(r"[\r\n\t]+", " ", text or "").strip()
    cleaned = cleaned.replace("|", "/").replace("`", "'").replace("<", "").replace(">", "")
    if len(cleaned) > max_len:
        cleaned = cleaned[: max_len - 3] + "..."
    return cleaned


def parse_form_sections(body: str) -> dict[str, str]:
    sections: dict[str, str] = {}
    key: str | None = None
    buf: list[str] = []
    for line in (body or "").splitlines():
        if line.startswith("### "):
            if key is not None:
                sections[key] = "\n".join(buf).strip()
            key = line[4:].strip().lower()
            buf = []
        elif key is not None:
            buf.append(line)
    if key is not None:
        sections[key] = "\n".join(buf).strip()
    return sections


def _clean_form_value(val: str) -> str:
    v = (val or "").strip()
    if v in ("", "_No response_", "None", "N/A"):
        return ""
    return v


def normalize_outcome(raw: str) -> str:
    upper = (raw or "").strip().upper()
    if upper.startswith("PASS"):
        return "PASS"
    if upper.startswith("FAIL"):
        return "FAIL"
    if upper.startswith("PARTIAL"):
        return "PARTIAL"
    return "UNKNOWN"


def extract_report(issue: dict[str, Any]) -> HardwareReport | None:
    labels = {str(lbl.get("name", "")).lower() for lbl in issue.get("labels", []) if isinstance(lbl, dict)}
    if "hardware-test-report" not in labels:
        return None
    if labels & IGNORED_LABELS:
        return None

    sections = parse_form_sections(str(issue.get("body") or ""))
    raw_kext = _clean_form_value(sections.get("kext", ""))
    raw_tag = _clean_form_value(sections.get("release or rc tag", "") or sections.get("tag", ""))
    raw_machine = _clean_form_value(sections.get("mac model and gpu", "") or sections.get("hardware", ""))
    raw_macos = _clean_form_value(sections.get("macos version and build", "") or sections.get("macos", ""))
    raw_outcome = _clean_form_value(sections.get("result", "") or sections.get("boot result", ""))

    kext = raw_kext
    version = ""
    tag = raw_tag
    if raw_tag:
        try:
            parsed = parse_tag(raw_tag)
            if not kext:
                kext = parsed.kext
            version = parsed.version
            tag = parsed.tag
        except ValueError:
            pass

    if not kext:
        for lbl in issue.get("labels", []):
            name = str(lbl.get("name", "")) if isinstance(lbl, dict) else ""
            if name.lower().startswith("kext:"):
                kext = name.split(":", 1)[1].strip()
                break

    if not kext or not version:
        return None

    return HardwareReport(
        number=int(issue["number"]),
        author=sanitize_md(str((issue.get("user") or {}).get("login") or "unknown"), 40),
        kext=kext,
        tag=tag,
        version=version,
        machine=sanitize_md(raw_machine or "Unspecified", 64),
        macos=sanitize_md(raw_macos or "Unspecified", 40),
        outcome=normalize_outcome(raw_outcome),
        verified="verified-report" in labels,
        state=str(issue.get("state") or "open").lower(),
    )


def filter_reports(issues: list[dict[str, Any]], kext: str, version: str) -> list[HardwareReport]:
    out: list[HardwareReport] = []
    for issue in issues:
        if "pull_request" in issue:
            continue
        rep = extract_report(issue)
        if rep is None:
            continue
        if rep.kext.lower() == kext.lower() and rep.version == version:
            out.append(rep)
    out.sort(key=lambda r: r.number)
    return out


def compute_readiness(reports: list[HardwareReport], min_verified: int) -> tuple[str, int, int]:
    verified_pass_machines: set[str] = set()
    verified_fail_count = 0
    for rep in reports:
        if not rep.verified:
            continue
        if rep.outcome == "PASS":
            verified_pass_machines.add(rep.machine.lower())
        elif rep.outcome == "FAIL":
            verified_fail_count += 1

    pass_count = len(verified_pass_machines)
    if verified_fail_count > 0:
        return "BLOCKED", pass_count, verified_fail_count
    if pass_count >= min_verified:
        return "READY", pass_count, verified_fail_count
    return "PENDING", pass_count, verified_fail_count


def render_issue_body(
    parsed: ParsedTag,
    repo: str,
    min_verified: int,
    reports: list[HardwareReport],
    checksums_text: str,
) -> str:
    status, pass_count, fail_count = compute_readiness(reports, min_verified)
    meta = json.dumps(
        {
            "kext": parsed.kext,
            "tag": parsed.tag,
            "version": parsed.version,
            "min_verified": min_verified,
        },
        separators=(",", ":"),
    )
    release_url = f"https://github.com/{repo}/releases/tag/{parsed.tag}"
    report_url = (
        f"https://github.com/{repo}/issues/new"
        f"?template=hardware_test_report.yml&labels=hardware-test-report,kext:{parsed.kext}"
    )

    lines = [
        f"<!-- lmk-cycle-meta:{meta} -->",
        f"## Hardware Test Cycle: `{parsed.tag}`",
        "",
        f"- **Kext:** `{parsed.kext}`",
        f"- **Target Version:** `{parsed.version}` (prerelease `{parsed.prerelease}`)",
        f"- **Prerelease Downloads:** {release_url}",
        f"- **Readiness Gate:** **{status}** ({pass_count}/{min_verified} verified PASS hardware config(s), {fail_count} verified FAIL)",
        f"- **Submit a Test Report:** [Open Hardware Test Report Form]({report_url})",
        "",
        "### Archives and SHA-256 Checksums",
        "",
        "<!-- lmk-checksums:start -->",
        "```text",
        checksums_text.strip() if checksums_text.strip() else "(checksums unavailable)",
        "```",
        "<!-- lmk-checksums:end -->",
        "",
        "### Hardware Test Reports",
        "",
        "| Issue | Reporter | Mac Model & GPU | macOS | Result | Status |",
        "| --- | --- | --- | --- | --- | --- |",
    ]

    if reports:
        for rep in reports:
            badge = "Verified" if rep.verified else "Unverified"
            lines.append(
                f"| #{rep.number} | @{rep.author} | {rep.machine} | {rep.macos} | `{rep.outcome}` | {badge} |"
            )
    else:
        lines.append("| - | - | No reports submitted yet | - | - | Pending |")

    lines.extend(
        [
            "",
            "### Maintainer Promotion",
            "",
            f"Once at least `{min_verified}` hardware report(s) are labeled `verified-report` with `PASS` and zero verified `FAIL` reports remain, tag `{parsed.kext}-v{parsed.version}` to publish the stable release.",
            "",
        ]
    )
    return "\n".join(lines)


def find_previous_kext_tag(repo_root: Path, kext: str, current_tag: str, stable_only: bool) -> str:
    proc = subprocess.run(
        ["git", "-C", str(repo_root), "tag", "--list", f"{kext}-v*", "--sort=-v:refname"],
        check=False,
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        return ""
    for line in proc.stdout.splitlines():
        t = line.strip()
        if not t or t == current_tag:
            continue
        try:
            p = parse_tag(t)
        except ValueError:
            continue
        if stable_only and p.is_prerelease:
            continue
        return t
    return ""


def collect_kext_commits(repo_root: Path, kext: str, prev_tag: str) -> list[str]:
    rev_range = f"{prev_tag}..HEAD" if prev_tag else "HEAD"
    proc = subprocess.run(
        [
            "git",
            "-C",
            str(repo_root),
            "log",
            rev_range,
            "--no-merges",
            "--pretty=format:- %h %s",
            "--",
            f"kexts/{kext}",
        ],
        check=False,
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        return []
    return [ln for ln in proc.stdout.splitlines() if ln.strip()]


def render_release_notes(
    parsed: ParsedTag,
    repo: str,
    repo_root: Path,
    checksums_text: str,
) -> str:
    prev_tag = find_previous_kext_tag(repo_root, parsed.kext, parsed.tag, stable_only=not parsed.is_prerelease)
    commits = collect_kext_commits(repo_root, parsed.kext, prev_tag)
    rel_zip = f"{parsed.archive_stem}-Release.zip"
    dbg_zip = f"{parsed.archive_stem}-Debug.zip"

    lines: list[str] = []
    if parsed.is_prerelease:
        lines.extend(
            [
                "> [!NOTE]",
                f"> **Test Build (`{parsed.tag}`)** for `{parsed.kext}`. Please report real-hardware results using the linked Test Cycle tracking issue before promotion to `{parsed.kext}-v{parsed.version}`.",
                "",
            ]
        )

    lines.extend(
        [
            f"## {parsed.kext} `{parsed.tag}`",
            "",
            f"- **Kext:** `{parsed.kext}` (`CFBundleVersion` `{parsed.version}`)",
            f"- **Archives:** `{rel_zip}`, `{dbg_zip}`, `SHA256SUMS.txt`",
            f"- **Documentation:** [kexts/{parsed.kext}/README.md](https://github.com/{repo}/blob/{parsed.tag}/kexts/{parsed.kext}/README.md)",
            "",
            "### Changes",
            "",
        ]
    )

    if commits:
        lines.extend(commits)
    else:
        lines.append(f"- Release build for `{parsed.kext}` `{parsed.version}`")

    if prev_tag:
        lines.extend(["", f"**Full diff:** https://github.com/{repo}/compare/{prev_tag}...{parsed.tag}"])

    lines.extend(
        [
            "",
            "### SHA-256 Checksums",
            "",
            "```text",
            checksums_text.strip() if checksums_text.strip() else "(checksums unavailable)",
            "```",
            "",
        ]
    )
    return "\n".join(lines)


def parse_cycle_meta(issue: dict[str, Any]) -> dict[str, Any] | None:
    body = str(issue.get("body") or "")
    m = CYCLE_META_RE.search(body)
    if m:
        try:
            obj = json.loads(m.group(1))
            if isinstance(obj, dict) and "kext" in obj and "tag" in obj and "version" in obj:
                return obj
        except ValueError:
            pass
    title = str(issue.get("title") or "")
    tm = CYCLE_TITLE_RE.match(title)
    if tm:
        try:
            parsed = parse_tag(tm.group(1))
            return {"kext": parsed.kext, "tag": parsed.tag, "version": parsed.version, "min_verified": 1}
        except ValueError:
            return None
    return None


def extract_existing_checksums(body: str) -> str:
    m = CHECKSUMS_BLOCK_RE.search(body or "")
    return m.group(1).strip() if m else ""


def cmd_render_issue(args: argparse.Namespace) -> int:
    parsed = parse_tag(args.tag)
    if not parsed.is_prerelease:
        raise ValueError(f"render-issue requires a prerelease tag, got '{args.tag}'")
    reports_raw = json.loads(Path(args.reports_json).read_text(encoding="utf-8"))
    checksums_text = Path(args.checksums).read_text(encoding="utf-8")
    reports = filter_reports(reports_raw, parsed.kext, parsed.version)
    body = render_issue_body(parsed, args.repo, args.min_verified, reports, checksums_text)
    Path(args.out).write_text(body, encoding="utf-8")
    return 0


def cmd_render_notes(args: argparse.Namespace) -> int:
    parsed = parse_tag(args.tag)
    checksums_text = Path(args.checksums).read_text(encoding="utf-8")
    notes = render_release_notes(parsed, args.repo, Path(args.repo_root), checksums_text)
    Path(args.out).write_text(notes, encoding="utf-8")
    return 0


def cmd_sync_cycles(args: argparse.Namespace) -> int:
    cycles_raw = json.loads(Path(args.cycles_json).read_text(encoding="utf-8"))
    reports_raw = json.loads(Path(args.reports_json).read_text(encoding="utf-8"))
    filter_tag = (args.tag or "").strip()

    plan: list[dict[str, Any]] = []
    summary_lines = ["## Test Cycle Sync", ""]

    for issue in cycles_raw:
        if "pull_request" in issue:
            continue
        meta = parse_cycle_meta(issue)
        if not meta:
            continue
        tag = str(meta["tag"])
        if filter_tag and tag != filter_tag:
            continue
        parsed = parse_tag(tag)
        if not parsed.is_prerelease:
            continue
        min_verified = max(1, int(meta.get("min_verified", 1)))
        old_body = str(issue.get("body") or "")
        checksums_text = extract_existing_checksums(old_body)
        reports = filter_reports(reports_raw, parsed.kext, parsed.version)
        new_body = render_issue_body(parsed, args.repo, min_verified, reports, checksums_text)
        changed = new_body.strip() != old_body.strip()
        status, pass_count, fail_count = compute_readiness(reports, min_verified)
        plan.append({"number": int(issue["number"]), "tag": tag, "changed": changed, "body": new_body})
        summary_lines.append(
            f"- `{tag}` (#{issue['number']}): **{status}** ({pass_count}/{min_verified} pass, {fail_count} fail, changed={changed})"
        )

    Path(args.plan_out).write_text(json.dumps(plan, indent=2), encoding="utf-8")
    if args.summary:
        with Path(args.summary).open("a", encoding="utf-8") as fh:
            fh.write("\n".join(summary_lines) + "\n")
    return 0


def cmd_check_gate(args: argparse.Namespace) -> int:
    reports_raw = json.loads(Path(args.reports_json).read_text(encoding="utf-8"))
    reports = filter_reports(reports_raw, args.kext, args.version)
    status, pass_count, fail_count = compute_readiness(reports, args.min_verified)

    msg = (
        f"Hardware test-cycle gate for {args.kext} {args.version}: "
        f"{status} ({pass_count}/{args.min_verified} verified PASS, {fail_count} verified FAIL)"
    )
    if args.summary:
        with Path(args.summary).open("a", encoding="utf-8") as fh:
            fh.write(f"## Release Gate\n\n- {msg}\n")

    if args.skip:
        print(f"SKIPPED ({msg})")
        return 0

    print(msg)
    if status != "READY":
        print(
            f"ERROR: Release gate blocked ({status}). Label at least {args.min_verified} PASS hardware-test-report "
            f"issue(s) for {args.kext} {args.version} with 'verified-report' (with 0 verified FAILs), or dispatch "
            "release.yml with skip_gate=true.",
            file=sys.stderr,
        )
        return 1
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="LegacyMacKexts per-kext test-cycle helper.")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_issue = sub.add_parser("render-issue")
    p_issue.add_argument("--tag", required=True)
    p_issue.add_argument("--repo", required=True)
    p_issue.add_argument("--min-verified", type=int, default=1)
    p_issue.add_argument("--reports-json", required=True)
    p_issue.add_argument("--checksums", required=True)
    p_issue.add_argument("--out", required=True)
    p_issue.set_defaults(func=cmd_render_issue)

    p_notes = sub.add_parser("render-notes")
    p_notes.add_argument("--tag", required=True)
    p_notes.add_argument("--repo", required=True)
    p_notes.add_argument("--repo-root", default=".")
    p_notes.add_argument("--checksums", required=True)
    p_notes.add_argument("--out", required=True)
    p_notes.set_defaults(func=cmd_render_notes)

    p_sync = sub.add_parser("sync-cycles")
    p_sync.add_argument("--repo", required=True)
    p_sync.add_argument("--cycles-json", required=True)
    p_sync.add_argument("--reports-json", required=True)
    p_sync.add_argument("--tag", default="")
    p_sync.add_argument("--plan-out", required=True)
    p_sync.add_argument("--summary", default="")
    p_sync.set_defaults(func=cmd_sync_cycles)

    p_gate = sub.add_parser("check-gate")
    p_gate.add_argument("--kext", required=True)
    p_gate.add_argument("--version", required=True)
    p_gate.add_argument("--min-verified", type=int, default=1)
    p_gate.add_argument("--reports-json", required=True)
    p_gate.add_argument("--summary", default="")
    p_gate.add_argument("--skip", action="store_true")
    p_gate.set_defaults(func=cmd_check_gate)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)

# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

"""Unit tests for scripts/test_cycle.py."""

import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "scripts"))
import test_cycle  # noqa: E402


def make_report_issue(
    number: int,
    *,
    kext: str = "KeplerFixup",
    tag: str = "KeplerFixup-v0.1.0-rc.1",
    machine: str = "MacBookPro11,3 (GT 750M)",
    macos: str = "15.8.4 (24H326)",
    result: str = "PASS",
    verified: bool = True,
    extra_labels: list[str] | None = None,
) -> dict:
    labels = [{"name": "hardware-test-report"}, {"name": f"kext:{kext}"}]
    if verified:
        labels.append({"name": "verified-report"})
    for lbl in extra_labels or []:
        labels.append({"name": lbl})
    body = (
        f"### Kext\n\n{kext}\n\n"
        f"### Release or RC Tag\n\n{tag}\n\n"
        f"### Mac Model and GPU\n\n{machine}\n\n"
        f"### macOS Version and Build\n\n{macos}\n\n"
        f"### Result\n\n{result}\n"
    )
    return {
        "number": number,
        "state": "open",
        "user": {"login": "tester"},
        "labels": labels,
        "body": body,
    }


class TestCycleTests(unittest.TestCase):
    def test_parse_tag_stable_and_rc(self) -> None:
        rc = test_cycle.parse_tag("KeplerFixup-v0.1.0-rc.1")
        self.assertEqual(rc.kext, "KeplerFixup")
        self.assertEqual(rc.version, "0.1.0")
        self.assertEqual(rc.prerelease, "rc.1")
        self.assertTrue(rc.is_prerelease)
        self.assertEqual(rc.archive_stem, "KeplerFixup-0.1.0-rc.1")

        stable = test_cycle.parse_tag("KeplerFixup-v0.1.0")
        self.assertEqual(stable.kext, "KeplerFixup")
        self.assertEqual(stable.version, "0.1.0")
        self.assertEqual(stable.prerelease, "")
        self.assertFalse(stable.is_prerelease)
        self.assertEqual(stable.archive_stem, "KeplerFixup-0.1.0")

        with self.assertRaises(ValueError):
            test_cycle.parse_tag("v0.1.0")

    def test_isolation_between_kexts_and_versions(self) -> None:
        issues = [
            make_report_issue(1, kext="KeplerFixup", tag="KeplerFixup-v0.1.0-rc.1", machine="MacBookPro11,3"),
            make_report_issue(2, kext="OtherFixup", tag="OtherFixup-v0.1.0-rc.1", machine="iMac14,2"),
            make_report_issue(3, kext="KeplerFixup", tag="KeplerFixup-v0.2.0-rc.1", machine="MacPro5,1"),
            make_report_issue(4, kext="KeplerFixup", tag="KeplerFixup-v0.1.0-rc.1", extra_labels=["invalid"]),
        ]
        filtered = test_cycle.filter_reports(issues, "KeplerFixup", "0.1.0")
        self.assertEqual([r.number for r in filtered], [1])

    def test_readiness_pending_ready_blocked(self) -> None:
        unverified = test_cycle.filter_reports(
            [make_report_issue(1, verified=False)], "KeplerFixup", "0.1.0"
        )
        self.assertEqual(test_cycle.compute_readiness(unverified, 1), ("PENDING", 0, 0))

        verified_pass = test_cycle.filter_reports(
            [make_report_issue(1, verified=True, result="PASS")], "KeplerFixup", "0.1.0"
        )
        self.assertEqual(test_cycle.compute_readiness(verified_pass, 1), ("READY", 1, 0))
        self.assertEqual(test_cycle.compute_readiness(verified_pass, 2), ("PENDING", 1, 0))

        blocked = test_cycle.filter_reports(
            [
                make_report_issue(1, verified=True, result="PASS", machine="MacBookPro11,3"),
                make_report_issue(2, verified=True, result="FAIL", machine="iMac14,2"),
            ],
            "KeplerFixup",
            "0.1.0",
        )
        self.assertEqual(test_cycle.compute_readiness(blocked, 1), ("BLOCKED", 1, 1))

    def test_render_and_sync_preserves_checksums(self) -> None:
        parsed = test_cycle.parse_tag("KeplerFixup-v0.1.0-rc.1")
        sums = "aaaa  KeplerFixup-0.1.0-rc.1-Release.zip\nbbbb  KeplerFixup-0.1.0-rc.1-Debug.zip\n"
        initial = test_cycle.render_issue_body(parsed, "cook0001/LegacyMacKexts", 1, [], sums)
        self.assertIn("PENDING", initial)
        self.assertIn("aaaa  KeplerFixup-0.1.0-rc.1-Release.zip", initial)

        extracted = test_cycle.extract_existing_checksums(initial)
        self.assertEqual(extracted, sums.strip())

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            cycles_path = td_path / "cycles.json"
            reports_path = td_path / "reports.json"
            plan_path = td_path / "plan.json"
            cycles_path.write_text(
                json.dumps([{"number": 10, "title": "Test Cycle: KeplerFixup-v0.1.0-rc.1", "body": initial}]),
                encoding="utf-8",
            )
            reports_path.write_text(json.dumps([make_report_issue(11, verified=True)]), encoding="utf-8")

            rc = test_cycle.cmd_sync_cycles(
                type(
                    "Args",
                    (),
                    {
                        "repo": "cook0001/LegacyMacKexts",
                        "cycles_json": str(cycles_path),
                        "reports_json": str(reports_path),
                        "tag": "",
                        "plan_out": str(plan_path),
                        "summary": "",
                    },
                )()
            )
            self.assertEqual(rc, 0)
            plan = json.loads(plan_path.read_text(encoding="utf-8"))
            self.assertEqual(len(plan), 1)
            self.assertTrue(plan[0]["changed"])
            self.assertIn("READY", plan[0]["body"])
            self.assertIn("aaaa  KeplerFixup-0.1.0-rc.1-Release.zip", plan[0]["body"])

    def test_markdown_sanitization(self) -> None:
        dirty = "MacBookPro11,3 | `evil`\n<script>"
        clean = test_cycle.sanitize_md(dirty)
        self.assertNotIn("|", clean)
        self.assertNotIn("`", clean)
        self.assertNotIn("\n", clean)
        self.assertNotIn("<", clean)


if __name__ == "__main__":
    unittest.main()

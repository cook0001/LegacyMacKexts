#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

"""Unit tests for kexts/CoreTrustAnchor/tools/make_anchor_kext.py."""

import importlib.util
import plistlib
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
TOOL_PATH = REPO_ROOT / "kexts/CoreTrustAnchor/tools/make_anchor_kext.py"

spec = importlib.util.spec_from_file_location("make_anchor_kext", TOOL_PATH)
assert spec is not None and spec.loader is not None
make_anchor_kext = importlib.util.module_from_spec(spec)
spec.loader.exec_module(make_anchor_kext)


@unittest.skipUnless(shutil.which("openssl"), "openssl binary not found")
class CoreTrustAnchorToolTests(unittest.TestCase):
    def test_extracts_exact_spki_and_skid_and_builds_codeless_kext(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            key_path = tmp_dir / "root.key.pem"
            cert_path = tmp_dir / "root.cert.pem"
            cnf_path = tmp_dir / "ca.cnf"
            cnf_path.write_text(
                "[req]\n"
                "distinguished_name = dn\n"
                "x509_extensions = v3_ca\n"
                "prompt = no\n"
                "[dn]\n"
                "CN = Test Root CA\n"
                "[v3_ca]\n"
                "basicConstraints = critical, CA:TRUE, pathlen:1\n"
                "keyUsage = critical, keyCertSign, cRLSign\n"
                "subjectKeyIdentifier = hash\n",
                encoding="utf-8",
            )
            subprocess.run(
                ["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048", "-out", str(key_path)],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            subprocess.run(
                [
                    "openssl", "req", "-new", "-x509", "-sha256", "-days", "30",
                    "-key", str(key_path), "-config", str(cnf_path), "-out", str(cert_path),
                ],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )

            # Cross-check extracted SPKI against openssl's own DER pubkey output
            pub_pem = subprocess.check_output(
                ["openssl", "x509", "-in", str(cert_path), "-pubkey", "-noout"]
            )
            expected_spki = subprocess.check_output(
                ["openssl", "pkey", "-pubin", "-outform", "DER"],
                input=pub_pem,
            )

            spki, skid = make_anchor_kext.extract_spki_and_skid(cert_path)
            self.assertEqual(spki, expected_spki)
            self.assertEqual(len(skid), 20)

            out_kext = tmp_dir / "TestAnchor.kext"
            plist_path = make_anchor_kext.generate_anchor_kext(
                [("org.test.root-ca", cert_path)],
                out_kext,
                bundle_id="org.test.TestAnchor",
                version="0.1.0",
            )
            self.assertTrue(plist_path.is_file())
            self.assertFalse((out_kext / "Contents/MacOS").exists())

            pl = plistlib.loads(plist_path.read_bytes())
            self.assertEqual(pl["CFBundleIdentifier"], "org.test.TestAnchor")
            self.assertEqual(pl["OSBundleLibraries"], {"org.legacymackexts.CoreTrustAnchor": "0.1.0"})
            pers = pl["IOKitPersonalities"]["TestAnchor"]
            self.assertEqual(pers["IOClass"], "CoreTrustAnchorProvider")
            self.assertEqual(pers["CFBundleIdentifier"], "org.legacymackexts.CoreTrustAnchor")
            anchors = pers["CoreTrustAnchors"]
            self.assertEqual(len(anchors), 1)
            self.assertEqual(anchors[0]["CoreTrustAnchorID"], "org.test.root-ca")
            self.assertEqual(anchors[0]["CoreTrustRootSPKI"], expected_spki)
            self.assertEqual(anchors[0]["CoreTrustRootSKID"], skid)

    def test_rejects_invalid_anchor_id_and_non_kext_output(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            dummy = Path(tmp) / "dummy.pem"
            dummy.write_bytes(b"not-a-cert")
            with self.assertRaises(ValueError):
                make_anchor_kext.generate_anchor_kext([("bad id", dummy)], Path(tmp) / "Out.kext", "org.test.Out")
            with self.assertRaises(ValueError):
                make_anchor_kext.generate_anchor_kext([("ok.id", dummy)], Path(tmp) / "Out.bundle", "org.test.Out")


if __name__ == "__main__":
    unittest.main()

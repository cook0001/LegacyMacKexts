#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

"""Generate a codeless CoreTrustAnchor injector kext from public Root CA certificates."""

import argparse
import base64
import hashlib
import plistlib
import re
import subprocess
import sys
from pathlib import Path

OID_SUBJECT_KEY_IDENTIFIER = bytes([0x06, 0x03, 0x55, 0x1D, 0x0E])
ANCHOR_ID_RE = re.compile(r"^[A-Za-z0-9._-]{1,63}$")


def _read_der_tlv(buf: bytes, offset: int) -> tuple[int, int, int, int]:
    """Return (tag, value_offset, value_length, next_offset)."""
    if offset >= len(buf):
        raise ValueError("Truncated DER element")
    tag = buf[offset]
    pos = offset + 1
    if pos >= len(buf):
        raise ValueError("Truncated DER length")
    first = buf[pos]
    pos += 1
    if (first & 0x80) == 0:
        length = first
    else:
        n = first & 0x7F
        if n == 0 or n > 4 or pos + n > len(buf):
            raise ValueError("Unsupported or truncated DER length")
        length = int.from_bytes(buf[pos : pos + n], "big")
        pos += n
    end = pos + length
    if end > len(buf):
        raise ValueError("DER element exceeds buffer bounds")
    return tag, pos, length, end


def _pem_to_der(raw: bytes) -> bytes:
    if b"-----BEGIN CERTIFICATE-----" not in raw:
        return raw
    m = re.search(
        rb"-----BEGIN CERTIFICATE-----\s*(.*?)\s*-----END CERTIFICATE-----",
        raw,
        flags=re.DOTALL,
    )
    if not m:
        raise ValueError("Malformed PEM certificate")
    return base64.b64decode(m.group(1))


def extract_spki_and_skid(cert_path: Path) -> tuple[bytes, bytes]:
    """Extract DER SubjectPublicKeyInfo and raw SubjectKeyIdentifier from a public X.509 certificate."""
    der = _pem_to_der(cert_path.read_bytes())

    # Certificate ::= SEQUENCE { tbsCertificate SEQUENCE, signatureAlgorithm, signatureValue }
    tag, v_off, _, end = _read_der_tlv(der, 0)
    if tag != 0x30 or end != len(der):
        raise ValueError("Certificate is not a valid DER SEQUENCE")

    tbs_tag, tbs_off, tbs_len, _ = _read_der_tlv(der, v_off)
    if tbs_tag != 0x30:
        raise ValueError("tbsCertificate is not a DER SEQUENCE")

    tbs_end = tbs_off + tbs_len
    pos = tbs_off

    # Optional explicit [0] version
    t, _, _, nxt = _read_der_tlv(der, pos)
    if t == 0xA0:
        pos = nxt

    # Skip serialNumber, signature, issuer, validity, subject (5 fields)
    for _ in range(5):
        _, _, _, pos = _read_der_tlv(der, pos)

    # Field 6: subjectPublicKeyInfo (full DER SEQUENCE bytes)
    spki_start = pos
    spki_tag, _, _, spki_end = _read_der_tlv(der, spki_start)
    if spki_tag != 0x30:
        raise ValueError("subjectPublicKeyInfo is not a DER SEQUENCE")
    spki = der[spki_start:spki_end]
    pos = spki_end

    # Scan remaining fields in tbsCertificate for explicit [3] extensions
    skid = None
    while pos < tbs_end:
        ftag, foff, flen, fnxt = _read_der_tlv(der, pos)
        if ftag == 0xA3:
            ext_seq_tag, ext_pos, ext_len, _ = _read_der_tlv(der, foff)
            if ext_seq_tag != 0x30:
                raise ValueError("Extensions wrapper is not a DER SEQUENCE")
            ext_end = ext_pos + ext_len
            while ext_pos < ext_end:
                etag, eoff, elen, enxt = _read_der_tlv(der, ext_pos)
                if etag == 0x30:
                    # Extension ::= SEQUENCE { extnID OID, critical BOOLEAN OPTIONAL, extnValue OCTET STRING }
                    oid_start = eoff
                    _, _, _, oid_end = _read_der_tlv(der, oid_start)
                    if der[oid_start:oid_end] == OID_SUBJECT_KEY_IDENTIFIER:
                        val_pos = oid_end
                        vtag, vval_off, vval_len, val_nxt = _read_der_tlv(der, val_pos)
                        if vtag == 0x01:  # optional critical BOOLEAN
                            vtag, vval_off, vval_len, _ = _read_der_tlv(der, val_nxt)
                        if vtag != 0x04:
                            raise ValueError("SKID extnValue is not an OCTET STRING")
                        inner_tag, inner_off, inner_len, inner_end = _read_der_tlv(
                            der[vval_off : vval_off + vval_len], 0
                        )
                        if inner_tag != 0x04 or inner_end != vval_len:
                            raise ValueError("SKID extension content is not a DER OCTET STRING")
                        skid = der[vval_off + inner_off : vval_off + inner_off + inner_len]
                ext_pos = enxt
        pos = fnxt

    if skid is None:
        raise ValueError(f"Certificate {cert_path} lacks a SubjectKeyIdentifier (2.5.29.14) extension")
    if not (20 <= len(skid) <= 32):
        raise ValueError(f"Unsupported SKID length {len(skid)} (expected 20..32 bytes)")
    if not (32 <= len(spki) <= 768):
        raise ValueError(f"Unsupported SPKI length {len(spki)} (expected 32..768 bytes)")

    return spki, skid


def build_codeless_plist(
    bundle_name: str,
    bundle_id: str,
    version: str,
    anchors: list[dict],
) -> dict:
    return {
        "CFBundleDevelopmentRegion": "en",
        "CFBundleIdentifier": bundle_id,
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": bundle_name,
        "CFBundlePackageType": "KEXT",
        "CFBundleShortVersionString": version,
        "CFBundleSignature": "????",
        "CFBundleVersion": version,
        "IOKitPersonalities": {
            bundle_name: {
                "CFBundleIdentifier": "org.legacymackexts.CoreTrustAnchor",
                "CoreTrustAnchors": anchors,
                "IOClass": "CoreTrustAnchorProvider",
                "IOMatchCategory": bundle_id,
                "IOProviderClass": "IOResources",
                "IOResourceMatch": "IOKit",
            }
        },
        "OSBundleCompatibleVersion": version,
        "OSBundleLibraries": {
            "org.legacymackexts.CoreTrustAnchor": "0.1.0",
        },
        "OSBundleRequired": "Root",
    }


def generate_anchor_kext(
    cert_specs: list[tuple[str, Path]],
    output_bundle: Path,
    bundle_id: str,
    version: str = "0.1.0",
) -> Path:
    if not cert_specs:
        raise ValueError("At least one certificate specification is required")
    if output_bundle.suffix != ".kext":
        raise ValueError("Output bundle path must end with .kext")

    anchors: list[dict] = []
    seen_ids: set[str] = set()
    for anchor_id, cert_path in cert_specs:
        if not ANCHOR_ID_RE.match(anchor_id):
            raise ValueError(f"Invalid anchor ID: {anchor_id!r}")
        if anchor_id in seen_ids:
            raise ValueError(f"Duplicate anchor ID: {anchor_id!r}")
        seen_ids.add(anchor_id)
        spki, skid = extract_spki_and_skid(cert_path)
        anchors.append(
            {
                "CoreTrustAnchorID": anchor_id,
                "CoreTrustRootSPKI": spki,
                "CoreTrustRootSKID": skid,
            }
        )

    bundle_name = output_bundle.stem
    plist_data = build_codeless_plist(bundle_name, bundle_id, version, anchors)
    contents_dir = output_bundle / "Contents"
    contents_dir.mkdir(parents=True, exist_ok=True)
    plist_path = contents_dir / "Info.plist"
    plist_path.write_bytes(plistlib.dumps(plist_data, sort_keys=True))
    return plist_path


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Generate a codeless CoreTrustAnchor injector kext from public Root CA certificates."
    )
    parser.add_argument(
        "--anchor",
        action="append",
        required=True,
        metavar="ANCHOR_ID=CERT_PATH",
        help="Anchor identifier and path to public Root CA certificate (PEM or DER). May be repeated.",
    )
    parser.add_argument("--output", required=True, type=Path, help="Output .kext bundle path")
    parser.add_argument("--bundle-id", required=True, help="CFBundleIdentifier for the codeless kext")
    parser.add_argument("--version", default="0.1.0", help="CFBundleVersion (default: 0.1.0)")
    args = parser.parse_args(argv)

    specs: list[tuple[str, Path]] = []
    for raw_spec in args.anchor:
        if "=" not in raw_spec:
            parser.error(f"Expected ANCHOR_ID=CERT_PATH, got: {raw_spec}")
        anchor_id, cert_str = raw_spec.split("=", 1)
        specs.append((anchor_id, Path(cert_str)))

    plist_path = generate_anchor_kext(specs, args.output, args.bundle_id, args.version)
    loaded = plistlib.loads(plist_path.read_bytes())
    entries = loaded["IOKitPersonalities"][args.output.stem]["CoreTrustAnchors"]
    for entry in entries:
        spki_sha = hashlib.sha256(entry["CoreTrustRootSPKI"]).hexdigest()[:16]
        print(
            f"Anchored {entry['CoreTrustAnchorID']}: "
            f"SPKI={len(entry['CoreTrustRootSPKI'])}B (sha256:{spki_sha}...) "
            f"SKID={entry['CoreTrustRootSKID'].hex()}"
        )
    print(f"Wrote {plist_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

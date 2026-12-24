#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

"""Static artifact verifier for AngleMetalFixup Release and Debug deliverables."""

import argparse
import hashlib
import plistlib
import re
import struct
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path, PurePosixPath

CPU_TYPE_X86_64 = 0x01000007
CPU_SUBTYPE_X86_64_H = 8
CPU_SUBTYPE_MASK = 0x00FFFFFF

MH_MAGIC_64 = 0xFEEDFACF
MH_EXECUTE = 0x2
MH_DYLIB = 0x6
MH_KEXT_BUNDLE = 0xB

LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x2
LC_LOAD_DYLIB = 0xC
LC_ID_DYLIB = 0xD
LC_LOAD_WEAK_DYLIB = 0x80000018

VM_PROT_WRITE = 0x2
VM_PROT_EXECUTE = 0x4
N_TYPE = 0x0E
N_UNDF = 0x0
N_SECT = 0x0E
N_STAB = 0xE0

FORBIDDEN_UNSAFE_SYMS = {"_strcpy", "_strcat", "_sprintf", "_vsprintf"}
STACK_CHK_SYM = "___stack_chk_fail"
VERSION_RE = re.compile(r"^\d{1,5}\.\d{1,5}\.\d{1,5}$")

KEXT_PRODUCT = "AngleMetalFixup"
KEXT_BUNDLE_ID = "org.anglemetalfixup.AngleMetalFixup"
COMPAT_FILENAME = "libAngleMetalCompat.dylib"
TOOL_FILENAME = "angle-metal-link"

REQUIRED_KPI_LIBS = {
    "as.vit9696.Lilu",
    "com.apple.kpi.bsd",
    "com.apple.kpi.iokit",
    "com.apple.kpi.libkern",
    "com.apple.kpi.mach",
    "com.apple.kpi.unsupported",
}

ALLOWED_COMPAT_LINKAGE = {
    "/usr/lib/libobjc.A.dylib",
    "/usr/lib/libSystem.B.dylib",
}


def parse_macho64(data: bytes) -> dict:
    if len(data) < 32:
        raise ValueError("Mach-O binary is smaller than 32 bytes")
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, _, _ = struct.unpack_from("<IIIIIIII", data, 0)
    if magic != MH_MAGIC_64:
        raise ValueError(f"Expected 64-bit Mach-O magic, got 0x{magic:08x}")
    if cputype != CPU_TYPE_X86_64:
        raise ValueError(f"Expected x86_64 cputype, got 0x{cputype:08x}")
    if (cpusubtype & CPU_SUBTYPE_MASK) == CPU_SUBTYPE_X86_64_H:
        raise ValueError("Binary is x86_64h-only and will not load on Ivy Bridge Macs")
    if 32 + sizeofcmds > len(data):
        raise ValueError("Mach-O load commands extend past EOF")

    off = 32
    symtab = None
    dylib_id = None
    load_dylibs = []

    for _ in range(ncmds):
        if off + 8 > 32 + sizeofcmds:
            raise ValueError("Truncated load command")
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmdsize < 8 or off + cmdsize > 32 + sizeofcmds:
            raise ValueError(f"Invalid load command size {cmdsize} at 0x{off:x}")
        if cmd == LC_SEGMENT_64:
            if cmdsize < 72:
                raise ValueError("Truncated LC_SEGMENT_64")
            segname, _, _, fileoff, filesize, maxprot, initprot, _, _ = struct.unpack_from(
                "<16sQQQQIIII", data, off + 8
            )
            seg_str = segname.split(b"\x00", 1)[0].decode("ascii", errors="replace")
            if fileoff + filesize > len(data):
                raise ValueError(f"Segment {seg_str} exceeds file length")
            if (initprot & VM_PROT_WRITE) and (initprot & VM_PROT_EXECUTE):
                raise ValueError(f"Segment {seg_str} is W+X (initprot=0x{initprot:x})")
            if (maxprot & VM_PROT_WRITE) and (maxprot & VM_PROT_EXECUTE):
                raise ValueError(f"Segment {seg_str} is W+X (maxprot=0x{maxprot:x})")
        elif cmd == LC_SYMTAB:
            if cmdsize < 24:
                raise ValueError("Truncated LC_SYMTAB")
            symtab = struct.unpack_from("<IIII", data, off + 8)
        elif cmd in (LC_ID_DYLIB, LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB):
            if cmdsize < 24:
                raise ValueError("Truncated dylib load command")
            name_off, = struct.unpack_from("<I", data, off + 8)
            if name_off < 24 or name_off >= cmdsize:
                raise ValueError("Invalid dylib name offset")
            end = data.find(b"\x00", off + name_off, off + cmdsize)
            if end == -1:
                raise ValueError("Unterminated dylib path")
            path = data[off + name_off : end].decode("utf-8", errors="replace")
            if cmd == LC_ID_DYLIB:
                dylib_id = path
            else:
                load_dylibs.append(path)
        off += cmdsize

    undefs: set[str] = set()
    defs: set[str] = set()
    if symtab is not None:
        symoff, nsyms, stroff, strsize = symtab
        if symoff + nsyms * 16 > len(data) or stroff + strsize > len(data):
            raise ValueError("Symbol/string table exceeds file length")
        for i in range(nsyms):
            n_strx, n_type, _, _, _ = struct.unpack_from("<IBBHQ", data, symoff + i * 16)
            if n_type & N_STAB:
                continue
            if n_strx >= strsize:
                raise ValueError("Symbol string offset out of bounds")
            end = data.find(b"\x00", stroff + n_strx, stroff + strsize)
            if end == -1:
                raise ValueError("Unterminated symbol string")
            name = data[stroff + n_strx : end].decode("utf-8", errors="replace")
            kind = n_type & N_TYPE
            if kind == N_UNDF:
                undefs.add(name)
            elif kind == N_SECT:
                defs.add(name)

    return {
        "filetype": filetype,
        "dylib_id": dylib_id,
        "load_dylibs": load_dylibs,
        "undefs": undefs,
        "defs": defs,
    }


def check_kext_macho(data: bytes) -> None:
    info = parse_macho64(data)
    if info["filetype"] != MH_KEXT_BUNDLE:
        raise ValueError(f"Kext filetype is 0x{info['filetype']:x}, expected MH_KEXT_BUNDLE")
    bad = sorted(FORBIDDEN_UNSAFE_SYMS & info["undefs"])
    if bad:
        raise ValueError(f"Kext imports unsafe string functions: {', '.join(bad)}")
    if STACK_CHK_SYM not in info["undefs"]:
        raise ValueError("Kext binary missing stack protector symbol ___stack_chk_fail")
    meta = f"__ZN{len(KEXT_PRODUCT)}{KEXT_PRODUCT}10gMetaClassE"
    if meta not in info["defs"]:
        raise ValueError(f"Kext binary missing IOClass metaclass {meta}")


def check_compat_macho(data: bytes, expected_install_name: str) -> None:
    info = parse_macho64(data)
    if info["filetype"] != MH_DYLIB:
        raise ValueError(f"Compat dylib filetype is 0x{info['filetype']:x}, expected MH_DYLIB")
    if info["dylib_id"] != expected_install_name:
        raise ValueError(f"LC_ID_DYLIB is {info['dylib_id']!r}, expected {expected_install_name!r}")
    bad = sorted(FORBIDDEN_UNSAFE_SYMS & info["undefs"])
    if bad:
        raise ValueError(f"Compat dylib imports unsafe string functions: {', '.join(bad)}")
    unexpected_deps = sorted(set(info["load_dylibs"]) - ALLOWED_COMPAT_LINKAGE)
    if unexpected_deps:
        raise ValueError(f"Compat dylib links unexpected dependencies: {', '.join(unexpected_deps)}")


def check_tool_macho(data: bytes) -> None:
    info = parse_macho64(data)
    if info["filetype"] != MH_EXECUTE:
        raise ValueError(f"CLI tool filetype is 0x{info['filetype']:x}, expected MH_EXECUTE")
    bad = sorted(FORBIDDEN_UNSAFE_SYMS & info["undefs"])
    if bad:
        raise ValueError(f"CLI tool imports unsafe string functions: {', '.join(bad)}")


def check_kext_plist(plist: dict, version: str, build_tag: str | None) -> None:
    expected = {
        "CFBundleExecutable": KEXT_PRODUCT,
        "CFBundleIdentifier": KEXT_BUNDLE_ID,
        "CFBundleName": KEXT_PRODUCT,
        "CFBundlePackageType": "KEXT",
        "CFBundleVersion": version,
        "CFBundleShortVersionString": version,
        "OSBundleCompatibleVersion": version,
        "OSBundleRequired": "Root",
    }
    for k, want in expected.items():
        if plist.get(k) != want:
            raise ValueError(f"Info.plist {k}={plist.get(k)!r}, expected {want!r}")
    if build_tag is not None and plist.get("AngleMetalFixupBuild") != build_tag:
        raise ValueError(f"Info.plist AngleMetalFixupBuild mismatch")
    libs = plist.get("OSBundleLibraries")
    if not isinstance(libs, dict):
        raise ValueError("Info.plist missing OSBundleLibraries")
    missing = sorted(REQUIRED_KPI_LIBS - set(libs))
    if missing:
        raise ValueError(f"OSBundleLibraries missing: {', '.join(missing)}")
    pers = plist.get("IOKitPersonalities", {}).get(KEXT_PRODUCT, {})
    if pers.get("IOClass") != KEXT_PRODUCT or pers.get("CFBundleIdentifier") != KEXT_BUNDLE_ID:
        raise ValueError("IOKitPersonalities IOClass/CFBundleIdentifier mismatch")


def check_codesign(path: Path) -> None:
    res = subprocess.run(
        ["/usr/bin/codesign", "--verify", "--strict", str(path)],
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode != 0:
        raise ValueError(f"codesign verification failed for {path.name}: {res.stderr.strip()}")


def verify_archive(zip_path: Path, version: str, build_tag: str | None, install_name: str) -> dict:
    if not zip_path.is_file():
        raise ValueError(f"Archive missing: {zip_path}")

    plist_rel = f"{KEXT_PRODUCT}.kext/Contents/Info.plist"
    kext_rel = f"{KEXT_PRODUCT}.kext/Contents/MacOS/{KEXT_PRODUCT}"

    with zipfile.ZipFile(zip_path, "r") as zf:
        entries = set()
        for zi in zf.infolist():
            p = PurePosixPath(zi.filename)
            if p.is_absolute() or ".." in p.parts:
                raise ValueError(f"Unsafe zip path: {zi.filename}")
            if (zi.external_attr >> 16) & 0o170000 == 0o120000:
                raise ValueError(f"Symlink disallowed in archive: {zi.filename}")
            entries.add(zi.filename)

        for req in (plist_rel, kext_rel, COMPAT_FILENAME, TOOL_FILENAME, "LICENSE"):
            if req not in entries:
                raise ValueError(f"{zip_path.name} missing required entry {req}")

        plist_obj = plistlib.loads(zf.read(plist_rel))
        check_kext_plist(plist_obj, version, build_tag)
        check_kext_macho(zf.read(kext_rel))
        check_compat_macho(zf.read(COMPAT_FILENAME), install_name)
        check_tool_macho(zf.read(TOOL_FILENAME))

        if not zf.read("LICENSE").strip():
            raise ValueError("LICENSE file in archive is empty")

        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            for fname in (COMPAT_FILENAME, TOOL_FILENAME):
                out = tmp_dir / fname
                out.write_bytes(zf.read(fname))
                check_codesign(out)

        return plist_obj


def verify_sha256sums(build_dir: Path, names: list[str]) -> None:
    sums_file = build_dir / "SHA256SUMS.txt"
    if not sums_file.is_file():
        raise ValueError(f"Missing {sums_file}")
    parsed = {}
    for line in sums_file.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        parts = line.split()
        if len(parts) != 2 or not re.fullmatch(r"[0-9a-fA-F]{64}", parts[0]):
            raise ValueError(f"Malformed checksum line: {line!r}")
        parsed[parts[1].lstrip("*")] = parts[0].lower()
    if set(parsed) != set(names):
        raise ValueError(f"SHA256SUMS.txt mismatch: got {sorted(parsed)}, expected {sorted(names)}")
    for fname in names:
        actual = hashlib.sha256((build_dir / fname).read_bytes()).hexdigest()
        if actual != parsed[fname]:
            raise ValueError(f"Checksum mismatch for {fname}")


def run_self_test() -> int:
    def synth_macho(filetype: int, cpusubtype: int = 3, prot: int = 0x5, undefs=None, defs=None, dylib_id=None):
        undefs = undefs if undefs is not None else [STACK_CHK_SYM]
        defs = defs if defs is not None else [f"__ZN{len(KEXT_PRODUCT)}{KEXT_PRODUCT}10gMetaClassE"]
        strtab = bytearray(b"\x00")
        syms = []
        for s in undefs:
            idx = len(strtab)
            strtab += s.encode() + b"\x00"
            syms.append((idx, N_UNDF | 1, 0, 0, 0))
        for s in defs:
            idx = len(strtab)
            strtab += s.encode() + b"\x00"
            syms.append((idx, N_SECT | 1, 1, 0, 0x1000))

        cmds = bytearray()
        cmds += struct.pack(
            "<II16sQQQQIIII",
            LC_SEGMENT_64, 72, b"__TEXT".ljust(16, b"\x00"), 0, 0x1000, 0, 0, prot, prot, 0, 0
        )
        ncmds = 1
        if dylib_id is not None:
            raw = dylib_id.encode() + b"\x00"
            csz = (24 + len(raw) + 7) & ~7
            cmds += struct.pack("<IIIIII", LC_ID_DYLIB, csz, 24, 2, 0x100, 0x100)
            cmds += raw.ljust(csz - 24, b"\x00")
            ncmds += 1

        symoff = 32 + len(cmds) + 24
        stroff = symoff + len(syms) * 16
        cmds += struct.pack("<IIIIII", LC_SYMTAB, 24, symoff, len(syms), stroff, len(strtab))
        ncmds += 1
        hdr = struct.pack("<IIIIIIII", MH_MAGIC_64, CPU_TYPE_X86_64, cpusubtype, filetype, ncmds, len(cmds), 0, 0)
        sym_blob = b"".join(struct.pack("<IBBHQ", *e) for e in syms)
        return hdr + bytes(cmds) + sym_blob + bytes(strtab)

    check_kext_macho(synth_macho(MH_KEXT_BUNDLE))
    check_compat_macho(synth_macho(MH_DYLIB, defs=[], dylib_id="/tmp/x.dylib"), "/tmp/x.dylib")
    check_tool_macho(synth_macho(MH_EXECUTE, defs=[]))

    for bad_data in (
        synth_macho(MH_KEXT_BUNDLE, cpusubtype=CPU_SUBTYPE_X86_64_H),
        synth_macho(MH_KEXT_BUNDLE, prot=VM_PROT_WRITE | VM_PROT_EXECUTE),
        synth_macho(MH_KEXT_BUNDLE, undefs=[]),
        synth_macho(MH_KEXT_BUNDLE, undefs=[STACK_CHK_SYM, "_strcpy"]),
        synth_macho(MH_KEXT_BUNDLE, defs=[]),
    ):
        try:
            check_kext_macho(bad_data)
        except ValueError:
            continue
        raise AssertionError("Expected check_kext_macho failure")

    print("verify_artifacts.py self-test passed.")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify AngleMetalFixup release artifacts.")
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--repo-root", type=Path)
    ap.add_argument("--build-dir", type=Path)
    ap.add_argument("--version")
    ap.add_argument("--archive-tag", default="")
    ap.add_argument("--build-tag", default=None)
    ap.add_argument("--compat-install-name", default="/System/Library/PrivateFrameworks/libAngleMetalCompat.dylib")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    if not args.version or not VERSION_RE.match(args.version):
        raise ValueError(f"Invalid version: {args.version!r}")
    if (args.repo_root / "VERSION").read_text(encoding="utf-8").strip() != args.version:
        raise ValueError("VERSION file disagrees with --version")

    tag = args.archive_tag.strip()
    stem = f"{KEXT_PRODUCT}-{args.version}" + (f"-{tag}" if tag else "")
    rel_zip = f"{stem}-Release.zip"
    dbg_zip = f"{stem}-Debug.zip"

    rel_plist = verify_archive(args.build_dir / rel_zip, args.version, args.build_tag, args.compat_install_name)
    dbg_plist = verify_archive(args.build_dir / dbg_zip, args.version, args.build_tag, args.compat_install_name)
    if rel_plist != dbg_plist:
        raise ValueError("Release and Debug Info.plist differ")

    verify_sha256sums(args.build_dir, [rel_zip, dbg_zip])
    print(f"Verified {stem} (kext + compat dylib + angle-metal-link + SHA256SUMS).")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)

#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

"""Static verifier for built LegacyMacKexts Release/Debug kext archives."""

import argparse
import hashlib
import plistlib
import re
import struct
import sys
import tempfile
import zipfile
from pathlib import Path, PurePosixPath

CPU_TYPE_X86_64 = 0x01000007
CPU_SUBTYPE_X86_64_H = 8
CPU_SUBTYPE_MASK = 0x00FFFFFF

FAT_MAGIC = 0xCAFEBABE
FAT_CIGAM = 0xBEBAFECA
FAT_MAGIC_64 = 0xCAFEBABF
FAT_CIGAM_64 = 0xBFBAFECA
MH_MAGIC_64 = 0xFEEDFACF
MH_KEXT_BUNDLE = 0xB

LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x2
VM_PROT_WRITE = 0x2
VM_PROT_EXECUTE = 0x4
N_TYPE = 0x0E
N_UNDF = 0x0
N_SECT = 0x0E
N_EXT = 0x01
N_STAB = 0xE0

UNSAFE_STRING_SYMS = {"_strcpy", "_strcat", "_sprintf", "_vsprintf"}
STACK_CHK_SYM = "___stack_chk_fail"
REQUIRED_KPI_LIBS = {
    "as.vit9696.Lilu",
    "com.apple.kpi.bsd",
    "com.apple.kpi.iokit",
    "com.apple.kpi.libkern",
    "com.apple.kpi.mach",
    "com.apple.kpi.unsupported",
}
REQUIRED_LIBRARY_KPI_LIBS = {
    "com.apple.kpi.bsd",
    "com.apple.kpi.iokit",
    "com.apple.kpi.libkern",
    "com.apple.kpi.mach",
}
KEXT_VERSION_RE = re.compile(r"^\d{1,5}\.\d{1,5}\.\d{1,5}$")
ARCHIVE_TAG_RE = re.compile(r"^[0-9A-Za-z][0-9A-Za-z.-]{0,31}$")
BSD3_MARKERS = (
    "Redistribution and use in source and binary forms",
    "Redistributions of source code must retain the above copyright notice",
    "Redistributions in binary form must reproduce the above copyright notice",
    "Neither the name of",
)


def extract_x86_64_slice(data: bytes) -> tuple[bytes, int]:
    if len(data) < 32:
        raise ValueError("Mach-O binary is truncated (< 32 bytes)")

    magic_be, = struct.unpack_from(">I", data, 0)
    magic_le, = struct.unpack_from("<I", data, 0)

    if magic_be in (FAT_MAGIC, FAT_MAGIC_64):
        is_64 = magic_be == FAT_MAGIC_64
        nfat, = struct.unpack_from(">I", data, 4)
        entry_size = 32 if is_64 else 20
        if 8 + nfat * entry_size > len(data):
            raise ValueError("Fat Mach-O header exceeds file length")
        found = []
        for i in range(nfat):
            off = 8 + i * entry_size
            if is_64:
                cputype, cpusubtype, slice_off, slice_sz = struct.unpack_from(">IIQQ", data, off)
            else:
                cputype, cpusubtype, slice_off, slice_sz = struct.unpack_from(">IIII", data, off)
            if cputype == CPU_TYPE_X86_64:
                if slice_off + slice_sz > len(data):
                    raise ValueError("x86_64 fat slice points outside file")
                found.append((data[slice_off : slice_off + slice_sz], cpusubtype & CPU_SUBTYPE_MASK))
        if not found:
            raise ValueError("Fat binary contains no x86_64 slice")
        non_haswell = [s for s in found if s[1] != CPU_SUBTYPE_X86_64_H]
        if not non_haswell:
            raise ValueError("Only x86_64h slice present; pre-Haswell Macs cannot load it")
        return non_haswell[0]

    if magic_le != MH_MAGIC_64:
        raise ValueError(f"Unsupported Mach-O magic 0x{magic_le:08x} (expected 64-bit little-endian)")

    cputype, cpusubtype = struct.unpack_from("<II", data, 4)
    if cputype != CPU_TYPE_X86_64:
        raise ValueError(f"Expected CPU_TYPE_X86_64, got 0x{cputype:08x}")
    if (cpusubtype & CPU_SUBTYPE_MASK) == CPU_SUBTYPE_X86_64_H:
        raise ValueError("Binary is x86_64h-only; pre-Haswell Macs cannot load it")
    return data, cpusubtype & CPU_SUBTYPE_MASK


def inspect_macho(
    data: bytes,
    product: str,
    *,
    kind: str = "lilu",
    require_exports: list[str] | None = None,
) -> None:
    slice_data, _ = extract_x86_64_slice(data)
    if len(slice_data) < 32:
        raise ValueError("x86_64 Mach-O slice is truncated")

    magic, _, _, filetype, ncmds, sizeofcmds, _, _ = struct.unpack_from("<IIIIIIII", slice_data, 0)
    if magic != MH_MAGIC_64:
        raise ValueError(f"x86_64 slice has unexpected magic 0x{magic:08x}")
    if filetype != MH_KEXT_BUNDLE:
        raise ValueError(f"Expected MH_KEXT_BUNDLE (0x{MH_KEXT_BUNDLE:x}), got 0x{filetype:x}")
    if 32 + sizeofcmds > len(slice_data):
        raise ValueError("Mach-O load commands extend past end of file")

    off = 32
    symtab = None
    for _ in range(ncmds):
        if off + 8 > len(slice_data):
            raise ValueError("Truncated load command")
        cmd, cmdsize = struct.unpack_from("<II", slice_data, off)
        if cmdsize < 8 or off + cmdsize > 32 + sizeofcmds:
            raise ValueError(f"Invalid load command size {cmdsize} at offset {off}")
        if cmd == LC_SEGMENT_64:
            if cmdsize < 72:
                raise ValueError("Truncated LC_SEGMENT_64")
            segname, _, _, fileoff, filesize, maxprot, initprot, _, _ = struct.unpack_from(
                "<16sQQQQIIII", slice_data, off + 8
            )
            seg_label = segname.split(b"\x00", 1)[0].decode("ascii", errors="replace")
            if fileoff + filesize > len(slice_data):
                raise ValueError(f"Segment {seg_label} extends past end of file")
            if (initprot & VM_PROT_WRITE) and (initprot & VM_PROT_EXECUTE):
                raise ValueError(f"Segment {seg_label} violates W^X (initprot=0x{initprot:x})")
            if (maxprot & VM_PROT_WRITE) and (maxprot & VM_PROT_EXECUTE):
                raise ValueError(f"Segment {seg_label} violates W^X (maxprot=0x{maxprot:x})")
        elif cmd == LC_SYMTAB:
            if cmdsize < 24:
                raise ValueError("Truncated LC_SYMTAB")
            symtab = struct.unpack_from("<IIII", slice_data, off + 8)
        off += cmdsize

    if symtab is None:
        raise ValueError("Missing LC_SYMTAB load command")

    symoff, nsyms, stroff, strsize = symtab
    if symoff + nsyms * 16 > len(slice_data) or stroff + strsize > len(slice_data):
        raise ValueError("Symbol or string table extends past end of file")

    undef_syms: set[str] = set()
    defined_syms: set[str] = set()
    defined_ext_syms: set[str] = set()
    for i in range(nsyms):
        n_strx, n_type, _, _, _ = struct.unpack_from("<IBBHQ", slice_data, symoff + i * 16)
        if n_type & N_STAB:
            continue
        if n_strx >= strsize:
            raise ValueError(f"Symbol {i} string offset {n_strx} out of range")
        end = slice_data.find(b"\x00", stroff + n_strx, stroff + strsize)
        if end == -1:
            raise ValueError(f"Unterminated symbol name at offset {n_strx}")
        name = slice_data[stroff + n_strx : end].decode("utf-8", errors="replace")
        sym_kind = n_type & N_TYPE
        if sym_kind == N_UNDF:
            undef_syms.add(name)
        elif sym_kind == N_SECT:
            defined_syms.add(name)
            if n_type & N_EXT:
                defined_ext_syms.add(name)

    unsafe = sorted(UNSAFE_STRING_SYMS & undef_syms)
    if unsafe:
        raise ValueError(f"Unsafe unbounded string imports found: {', '.join(unsafe)}")

    if STACK_CHK_SYM not in undef_syms:
        raise ValueError(f"Missing {STACK_CHK_SYM}; build does not appear to have stack protector enabled")

    if kind == "lilu":
        metaclass_sym = f"__ZN{len(product)}{product}10gMetaClassE"
        if metaclass_sym not in defined_syms:
            raise ValueError(f"Missing IOClass metaclass symbol {metaclass_sym}")

    for sym in require_exports or []:
        if sym not in defined_ext_syms:
            raise ValueError(f"Missing required exported symbol {sym}")


def verify_license_text(text: str) -> None:
    squashed = re.sub(r"\s+", " ", text).strip()
    if not re.search(r"Copyright\s*(\(c\)|©)?\s*\d{4}", text, re.IGNORECASE):
        raise ValueError("LICENSE is missing a copyright notice")
    for marker in BSD3_MARKERS:
        if marker not in squashed:
            raise ValueError(f"LICENSE is missing BSD-3-Clause text: {marker}")


def verify_plist(
    plist: dict,
    product: str,
    bundle_id: str,
    version: str,
    build_tag: str | None,
    *,
    kind: str = "lilu",
) -> None:
    expected = {
        "CFBundleExecutable": product,
        "CFBundleIdentifier": bundle_id,
        "CFBundleName": product,
        "CFBundlePackageType": "KEXT",
        "CFBundleVersion": version,
        "CFBundleShortVersionString": version,
        "OSBundleCompatibleVersion": version,
    }
    for key, want in expected.items():
        got = plist.get(key)
        if got != want:
            raise ValueError(f"Info.plist {key}={got!r}, expected {want!r}")

    if build_tag is not None and plist.get("LegacyMacKextsBuild") != build_tag:
        raise ValueError(
            f"Info.plist LegacyMacKextsBuild={plist.get('LegacyMacKextsBuild')!r}, expected {build_tag!r}"
        )

    libs = plist.get("OSBundleLibraries")
    if not isinstance(libs, dict):
        raise ValueError("Info.plist missing OSBundleLibraries")
    required_libs = REQUIRED_LIBRARY_KPI_LIBS if kind == "library" else REQUIRED_KPI_LIBS
    missing_libs = sorted(required_libs - set(libs))
    if missing_libs:
        raise ValueError(f"OSBundleLibraries missing required entries: {', '.join(missing_libs)}")

    for lib_name, lib_ver in libs.items():
        if lib_name.startswith("com.apple.kpi."):
            major = int(str(lib_ver).split(".", 1)[0])
            if major > 12:
                raise ValueError(f"{lib_name} version {lib_ver} exceeds 12.0.0 baseline")

    personalities = plist.get("IOKitPersonalities")
    if kind == "library":
        if isinstance(personalities, dict):
            for pname, pentry in personalities.items():
                if isinstance(pentry, dict) and "IOUserClientClass" in pentry:
                    raise ValueError(f"Library kext personality {pname} must not expose IOUserClientClass")
    else:
        if not isinstance(personalities, dict) or product not in personalities:
            raise ValueError(f"Info.plist missing IOKitPersonalities/{product}")
        entry = personalities[product]
        if entry.get("IOClass") != product or entry.get("CFBundleIdentifier") != bundle_id:
            raise ValueError(f"IOKitPersonalities/{product} IOClass or CFBundleIdentifier mismatch")


def verify_zip(
    zip_path: Path,
    product: str,
    bundle_id: str,
    version: str,
    build_tag: str | None,
    *,
    kind: str = "lilu",
    require_exports: list[str] | None = None,
) -> dict:
    if not zip_path.is_file():
        raise ValueError(f"Missing archive: {zip_path}")

    plist_rel = f"{product}.kext/Contents/Info.plist"
    bin_rel = f"{product}.kext/Contents/MacOS/{product}"
    license_rel = "LICENSE"

    with zipfile.ZipFile(zip_path, "r") as zf:
        names = set()
        for info in zf.infolist():
            p = PurePosixPath(info.filename)
            if p.is_absolute() or ".." in p.parts:
                raise ValueError(f"Unsafe zip entry path: {info.filename}")
            if (info.external_attr >> 16) & 0o170000 == 0o120000:
                raise ValueError(f"Symlink not allowed in kext archive: {info.filename}")
            names.add(info.filename)

        for required in (plist_rel, bin_rel, license_rel):
            if required not in names:
                raise ValueError(f"{zip_path.name} missing required entry {required}")

        plist_data = plistlib.loads(zf.read(plist_rel))
        verify_plist(plist_data, product, bundle_id, version, build_tag, kind=kind)
        verify_license_text(zf.read(license_rel).decode("utf-8"))
        inspect_macho(zf.read(bin_rel), product, kind=kind, require_exports=require_exports)
        return plist_data


def verify_checksums(build_dir: Path, expected_files: list[str]) -> None:
    sums_path = build_dir / "SHA256SUMS.txt"
    if not sums_path.is_file():
        raise ValueError(f"Missing checksum file: {sums_path}")

    parsed: dict[str, str] = {}
    for line in sums_path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        parts = line.split()
        if len(parts) != 2 or not re.fullmatch(r"[0-9a-fA-F]{64}", parts[0]):
            raise ValueError(f"Malformed SHA256SUMS.txt line: {line!r}")
        parsed[parts[1].lstrip("*")] = parts[0].lower()

    if set(parsed) != set(expected_files):
        raise ValueError(f"SHA256SUMS.txt entries {sorted(parsed)} != expected {sorted(expected_files)}")

    for fname in expected_files:
        actual = hashlib.sha256((build_dir / fname).read_bytes()).hexdigest()
        if actual != parsed[fname]:
            raise ValueError(f"SHA256 mismatch for {fname}: {actual} != {parsed[fname]}")


def run_self_test() -> int:
    """Build synthetic Mach-O / archive fixtures to verify checker logic on any OS."""
    def make_macho(
        *,
        cpusubtype: int = 3,
        filetype: int = MH_KEXT_BUNDLE,
        seg_prot: int = 0x5,
        undefs: list[str] | None = None,
        defs: list[str] | None = None,
    ) -> bytes:
        undefs = undefs if undefs is not None else [STACK_CHK_SYM]
        defs = defs if defs is not None else ["__ZN11KeplerFixup10gMetaClassE"]
        strtab = bytearray(b"\x00")
        syms = []
        for s in undefs:
            idx = len(strtab)
            strtab += s.encode() + b"\x00"
            syms.append((idx, N_UNDF | 0x01, 0, 0, 0))
        for s in defs:
            idx = len(strtab)
            strtab += s.encode() + b"\x00"
            syms.append((idx, N_SECT | 0x01, 1, 0, 0x1000))

        seg_cmd_size = 72
        sym_cmd_size = 24
        sizeofcmds = seg_cmd_size + sym_cmd_size
        symoff = 32 + sizeofcmds
        stroff = symoff + len(syms) * 16

        header = struct.pack(
            "<IIIIIIII", MH_MAGIC_64, CPU_TYPE_X86_64, cpusubtype, filetype, 2, sizeofcmds, 0, 0
        )
        seg = struct.pack(
            "<II16sQQQQIIII",
            LC_SEGMENT_64, seg_cmd_size, b"__TEXT".ljust(16, b"\x00"),
            0, 0x1000, 0, symoff, seg_prot, seg_prot, 0, 0
        )
        symcmd = struct.pack("<IIIIII", LC_SYMTAB, sym_cmd_size, symoff, len(syms), stroff, len(strtab))
        sym_bytes = b"".join(struct.pack("<IBBHQ", *entry) for entry in syms)
        return header + seg + symcmd + sym_bytes + bytes(strtab)

    inspect_macho(make_macho(), "KeplerFixup")
    inspect_macho(
        make_macho(defs=["_HDAReadLocalResources", "_HDACancelResourceOp"]),
        "AppleHDAResourceProvider",
        kind="library",
        require_exports=["_HDAReadLocalResources", "_HDACancelResourceOp"],
    )

    try:
        inspect_macho(
            make_macho(defs=["_HDAReadLocalResources"]),
            "AppleHDAResourceProvider",
            kind="library",
            require_exports=["_HDAReadLocalResources", "_HDACancelResourceOp"],
        )
    except ValueError:
        pass
    else:
        raise AssertionError("Self-test expected failure for missing required export")

    for label, bad_kwargs in [
        ("x86_64h", {"cpusubtype": CPU_SUBTYPE_X86_64_H}),
        ("wx", {"seg_prot": VM_PROT_WRITE | VM_PROT_EXECUTE}),
        ("no-stack-chk", {"undefs": []}),
        ("unsafe-strcpy", {"undefs": [STACK_CHK_SYM, "_strcpy"]}),
        ("missing-ioclass", {"defs": []}),
    ]:
        try:
            inspect_macho(make_macho(**bad_kwargs), "KeplerFixup")
        except ValueError:
            continue
        raise AssertionError(f"Self-test expected failure for {label}")

    repo_root = Path(__file__).resolve().parent.parent
    license_text = (repo_root / "LICENSE").read_text(encoding="utf-8")
    verify_license_text(license_text)

    with tempfile.TemporaryDirectory() as tmp:
        tmp_dir = Path(tmp)
        plist_obj = plistlib.loads((repo_root / "kexts/KeplerFixup/Info.plist").read_bytes())
        plist_obj["LegacyMacKextsBuild"] = "selftest"
        raw_plist = plistlib.dumps(plist_obj)
        raw_bin = make_macho()
        for variant in ("Release", "Debug"):
            zp = tmp_dir / f"KeplerFixup-0.1.0-rc.1-{variant}.zip"
            with zipfile.ZipFile(zp, "w") as zf:
                zf.writestr("KeplerFixup.kext/Contents/Info.plist", raw_plist)
                zf.writestr("KeplerFixup.kext/Contents/MacOS/KeplerFixup", raw_bin)
                zf.writestr("LICENSE", license_text)
        sums = []
        for variant in ("Release", "Debug"):
            fn = f"KeplerFixup-0.1.0-rc.1-{variant}.zip"
            sums.append(f"{hashlib.sha256((tmp_dir / fn).read_bytes()).hexdigest()}  {fn}\n")
        (tmp_dir / "SHA256SUMS.txt").write_text("".join(sums), encoding="utf-8")
        for variant in ("Release", "Debug"):
            verify_zip(tmp_dir / f"KeplerFixup-0.1.0-rc.1-{variant}.zip", "KeplerFixup", "org.legacymackexts.KeplerFixup", "0.1.0", "selftest")
        verify_checksums(tmp_dir, ["KeplerFixup-0.1.0-rc.1-Release.zip", "KeplerFixup-0.1.0-rc.1-Debug.zip"])

    print("verify_kext.py self-test passed.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify built LegacyMacKexts archives.")
    parser.add_argument("--self-test", action="store_true", help="Run built-in unit self-test")
    parser.add_argument("--kext-dir", type=Path)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--product")
    parser.add_argument("--bundle-id")
    parser.add_argument("--version")
    parser.add_argument("--kind", choices=("lilu", "library"), default="lilu")
    parser.add_argument("--require-export", action="append", default=[])
    parser.add_argument("--archive-tag", default="")
    parser.add_argument("--build-tag", default=None)
    args = parser.parse_args()

    if args.self_test:
        return run_self_test()

    for req in ("kext_dir", "build_dir", "product", "bundle_id", "version"):
        if getattr(args, req) is None:
            parser.error(f"--{req.replace('_', '-')} is required unless --self-test is passed")

    if not KEXT_VERSION_RE.match(args.version):
        raise ValueError(f"Invalid kext version format: {args.version!r}")

    archive_tag = (args.archive_tag or "").strip()
    if archive_tag and not ARCHIVE_TAG_RE.match(archive_tag):
        raise ValueError(f"Invalid archive tag format: {archive_tag!r}")

    version_file = (args.kext_dir / "VERSION").read_text(encoding="utf-8").strip()
    if version_file != args.version:
        raise ValueError(f"{args.kext_dir / 'VERSION'} ({version_file}) != --version ({args.version})")

    stem = f"{args.product}-{args.version}" + (f"-{archive_tag}" if archive_tag else "")
    release_name = f"{stem}-Release.zip"
    debug_name = f"{stem}-Debug.zip"

    rel_plist = verify_zip(
        args.build_dir / release_name,
        args.product,
        args.bundle_id,
        args.version,
        args.build_tag,
        kind=args.kind,
        require_exports=args.require_export,
    )
    dbg_plist = verify_zip(
        args.build_dir / debug_name,
        args.product,
        args.bundle_id,
        args.version,
        args.build_tag,
        kind=args.kind,
        require_exports=args.require_export,
    )
    if rel_plist != dbg_plist:
        raise ValueError("Release and Debug Info.plist contents differ")

    verify_checksums(args.build_dir, [release_name, debug_name])
    print(f"Verified {stem} (CFBundleVersion {args.version}, Release + Debug + SHA256SUMS).")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)

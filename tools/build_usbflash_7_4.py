#!/usr/bin/env python3
"""Build a U-disk flash package for the EC6109-U with the 7.4 mainline kernel.

Reuses the proven `usbflash-debian11` package (DDR blobs already patched for
the mv2dma board, Debian 11 rootfs in the backup partition) and swaps only
`mv200/hi_kernel.bin` for the 7.4 kernel image.

Why the rootfs stays Debian 11: the backup partition is 512 MB and the
recovery script gunzips `/backup/backup-64.gz` into p9.  The Debian 11
rootfs compresses to 322 MB and fits; the fnOS rootfs compresses to ~1.7 GB
and does not.  Putting fnOS on eMMC therefore needs a different partition
layout, which is not what this package does.

Usage:
    python3 build_usbflash_7_4.py --kernel /path/to/kernelA.bin \
                                 [--base /home/guigui/usbflash-debian11] \
                                 [--out /home/guigui/usbflash-7.4]

The kernel must already carry the right bootargs: for the Debian 11 rootfs
on eMMC p9 that is `root=/dev/mmcblk0p9 rootfstype=ext4`.  Verify with:

    dtc -I dtb -O dts <kernel> 2>/dev/null | grep -o 'root=[^ ]*'
"""
from __future__ import annotations

import argparse
import hashlib
import shutil
import struct
import sys
import zlib
from pathlib import Path

# kernel partition: `flashpartitionk=mmc write 0x0 0x1000000 0x7000 0x14000`
KERNEL_PART_SECTORS = 0x14000
KERNEL_PART_BYTES = KERNEL_PART_SECTORS * 512      # 40 MiB

# bootargs images carry a CRC32 in their first four bytes, little-endian,
# covering everything after them.  U-Boot checks this before flashing:
#   loadfileb=... fatload ... bootargs.bin; crc32 1000000 10000
BOOTARGS_SIZE = 65536


def digest(path: Path) -> str:
    """SHA-256 of a file, printed so the built kernel can be identified."""
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def check_bootargs_crc(path: Path) -> bool:
    data = path.read_bytes()
    if len(data) != BOOTARGS_SIZE:
        print(f"  {path.name}: size {len(data)} != {BOOTARGS_SIZE}")
        return False
    stored = struct.unpack("<I", data[0:4])[0]
    calc = zlib.crc32(data[4:]) & 0xFFFFFFFF
    ok = stored == calc
    print(f"  {path.name}: crc stored={stored:#010x} calc={calc:#010x} "
          f"{'OK' if ok else 'MISMATCH'}")
    return ok


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--kernel", required=True,
                    help="7.4 kernel image (hi_kernel.bin layout, ~30MB)")
    ap.add_argument("--base", default="/home/guigui/usbflash-debian11",
                    help="source package to clone (default: usbflash-debian11)")
    ap.add_argument("--out", default="/home/guigui/usbflash-7.4",
                    help="output directory")
    args = ap.parse_args(argv[1:])

    kernel = Path(args.kernel)
    base = Path(args.base)
    out = Path(args.out)

    if not kernel.is_file():
        print(f"kernel not found: {kernel}", file=sys.stderr)
        return 1
    if not (base / "fastboot.bin").is_file():
        print(f"base package incomplete: {base}", file=sys.stderr)
        return 1

    ksize = kernel.stat().st_size
    if ksize > KERNEL_PART_BYTES:
        print(f"kernel {ksize} bytes exceeds the {KERNEL_PART_BYTES}-byte "
              f"partition by {ksize - KERNEL_PART_BYTES}", file=sys.stderr)
        return 1

    print(f"kernel: {kernel}  {ksize} bytes  sha256={digest(kernel)[:16]}")
    print(f"  fits in the 40 MiB kernel partition "
          f"({KERNEL_PART_BYTES - ksize} bytes spare)")

    # Guard the destructive step.  `--out` is user-supplied, so refuse
    # anything that could delete something we did not build: the base
    # package, its ancestors, the home directory, or /.
    out_r = out.resolve()
    base_r = base.resolve()
    if out_r == base_r or base_r.is_relative_to(out_r):
        print(f"refusing to delete {out_r}: it contains the base package "
              f"{base_r}", file=sys.stderr)
        return 1
    if out_r == Path.home().resolve() or out_r == Path("/"):
        print(f"refusing to delete {out_r}", file=sys.stderr)
        return 1
    if out.exists():
        # Only remove a directory that looks like a previous build of ours.
        if not (out / "mv200" / "hi_kernel.bin").is_file() and any(out.iterdir()):
            print(f"refusing to delete {out_r}: it exists but does not look "
                  f"like a package built by this script", file=sys.stderr)
            return 1
        try:
            shutil.rmtree(out)
        except OSError as exc:
            print(f"cannot remove {out}: {exc}", file=sys.stderr)
            return 1

    # 413 MB of files: expect real I/O errors here (ENOSPC on a tmpfs /tmp
    # is the common one), so report them instead of dumping a traceback.
    try:
        shutil.copytree(base, out)
        print(f"cloned {base} -> {out}")
        shutil.copy2(kernel, out / "mv200" / "hi_kernel.bin")
    except (OSError, shutil.Error) as exc:
        print(f"copy failed: {exc}", file=sys.stderr)
        return 1
    print(f"replaced mv200/hi_kernel.bin  sha256={digest(out / 'mv200' / 'hi_kernel.bin')[:16]}")

    print("checking bootargs CRCs:")
    bad = [p for p in (out / "bootargs.bin", out / "mv200" / "bootargs.bin")
           if not check_bootargs_crc(p)]
    if bad:
        print("bootargs CRC mismatch -- the flash would abort", file=sys.stderr)
        return 1

    print("\npackage ready:")
    for p in sorted(out.rglob("*")):
        if p.is_file():
            print(f"  {p.relative_to(out)!s:45} {p.stat().st_size:>10} bytes")
    print(f"\ncopy the CONTENTS of {out}/ to the root of a FAT32 USB stick,")
    print("keeping the mv200/ directory structure.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

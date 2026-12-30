#!/usr/bin/env python3
"""Patch q2-librespot's __clock_gettime64 shim for Linux 4.4 (FiiO K15).

Background:
  DiamondBond/q2-librespot targets the Ingenic X2000 (MIPS32r2, o32, FP64, NaN-2008)
  on Linux 5.10 + glibc 2.28, and links a small __clock_gettime64 shim that invokes
  MIPS o32 syscall 4403 (__NR_clock_gettime64, added in Linux 5.1).

  The FiiO K15 uses the same Ingenic X2000 CPU and a compatible glibc 2.29
  (/lib/ld-linux-mipsn8.so.1), but runs Linux 4.4.94, where syscall 4403 returns
  ENOSYS (errno 89), causing Rust's std::time to panic on startup.

  This script locates the exact __clock_gettime64 instruction sequence and replaces
  it in-place with a 14-instruction MIPS32 o32 shim that invokes syscall 4263
  (__NR_clock_gettime) and widens the 32-bit struct timespec into a 64-bit
  __timespec64 (sign-extended tv_sec + zero-extended tv_nsec).
"""
import struct
import sys
from pathlib import Path

# Signature of q2-librespot's __clock_gettime64 (from contrib/shanlingq2/nonshared.c):
#   addiu $v0, $zero, 4403  (0x24021133)
#   syscall                 (0x0000000c)
#   beqz  $a3, +13          (0x10e0000d)
#   nop                     (0x00000000)
SYSCALL_SIG = struct.pack("<4I", 0x24021133, 0x0000000C, 0x10E0000D, 0x00000000)

# Tail check (final 2 words of __clock_gettime64: jr $ra; addiu $v0, $zero, 0)
TAIL_SIG = struct.pack("<2I", 0x03E00008, 0x24020000)

# 14-instruction replacement + 7 NOPs = 21 words (84 bytes), matching original function size
PATCH_WORDS = [
    0x240210A7,  # addiu $v0, $zero, 4263 (__NR_clock_gettime, MIPS o32)
    0x0000000C,  # syscall
    0x14E00009,  # bnez  $a3, err (+9 -> idx 12)
    0x00000000,  # nop
    0x8CA80004,  # lw    $t0, 4($a1)      ; 32-bit tv_nsec
    0x8CA90000,  # lw    $t1, 0($a1)      ; 32-bit tv_sec
    0x00094FC3,  # sra   $t1, $t1, 31     ; sign-extend tv_sec
    0xACA90004,  # sw    $t1, 4($a1)      ; tv_sec high 32 bits
    0xACA80008,  # sw    $t0, 8($a1)      ; tv_nsec low 32 bits
    0xACA0000C,  # sw    $zero, 12($a1)   ; tv_nsec high 32 bits
    0x03E00008,  # jr    $ra
    0x24020000,  # addiu $v0, $zero, 0    ; return 0
    0x03E00008,  # err: jr $ra
    0x2402FFFF,  # addiu $v0, $zero, -1   ; return -1
    0x00000000,
    0x00000000,
    0x00000000,
    0x00000000,
    0x00000000,
    0x00000000,
    0x00000000,
]


def main():
    if len(sys.argv) != 3:
        sys.exit(f"usage: {sys.argv[0]} <q2-librespot-in> <librespot-k15-out>")

    src = Path(sys.argv[1])
    dst = Path(sys.argv[2])
    data = bytearray(src.read_bytes())

    pos = data.find(SYSCALL_SIG)
    if pos == -1:
        sys.exit("Could not find __clock_gettime64 (syscall 4403) signature in input binary")
    if data.find(SYSCALL_SIG, pos + 4) != -1:
        sys.exit("Multiple matches for syscall 4403 signature; refusing to patch")

    # Function starts 3 words (12 bytes) before addiu $v0, 0, 4403 (3-word PIC GP prologue)
    fn_start = pos - 12
    fn_end = fn_start + len(PATCH_WORDS) * 4

    # Sanity-check the PIC GP prologue (lui $v0; addiu $v0; addu $gp, $v0, $t9) and success tail
    w0, w1, w2 = struct.unpack("<3I", data[fn_start:pos])
    if (w0 >> 16) != 0x3C02 or (w1 >> 16) != 0x2442 or w2 != 0x0059E021:
        sys.exit(f"Unexpected prologue at 0x{fn_start:x}: {w0:08x} {w1:08x} {w2:08x}")
    if bytes(data[fn_end - 8 : fn_end]) != TAIL_SIG:
        sys.exit(f"Unexpected function epilogue at 0x{fn_end - 8:x}; refusing to patch")

    patch_bytes = b"".join(struct.pack("<I", w) for w in PATCH_WORDS)
    data[fn_start:fn_end] = patch_bytes
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(data)
    print(f"Patched __clock_gettime64 at 0x{fn_start:x} ({len(patch_bytes)} bytes): {src} -> {dst}")


if __name__ == "__main__":
    main()

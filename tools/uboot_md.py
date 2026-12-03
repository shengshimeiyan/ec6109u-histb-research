#!/usr/bin/env python3
"""Grab the U-Boot prompt over serial and dump VDP/CRG registers.

The vendor fastboot shows a boot logo, so the VDP block is alive at that
point.  Reading its registers there gives the working-state reference to
compare against what the mainline driver sees.

Usage: sudo python3 uboot_md.py
"""
import re
import time

import serial

PORT = "/dev/ttyUSB0"
OUT = "/home/guigui/uboot_md.log"
PROMPTS = (r"hisilicon\s*#", r"fastboot\s*#", r"U-Boot>", r"uboot\s*#")
CLAIM_TIMEOUT = 90
ANSI = re.compile(r"\x1b\[[0-9;?]*[a-zA-Z]")

COMMANDS = (
    # --- simple-framebuffer 所需：VDP 图形层 0 的帧缓冲地址与行跨度 ---
    # G0_ADDR   = VDP基址 0xf8cc0000 + 0x7010
    # G0_STRIDE = VDP基址 0xf8cc0000 + 0x701c
    ("VDP G0_ADDR（图形层0帧缓冲物理地址）", "md.l 0xf8cc7010 1"),
    ("VDP G0_STRIDE（行跨度，可反推宽度）", "md.l 0xf8cc701c 1"),
    ("VDP 窗口头 0xf8cc0000-0x1c（VOCTRL 等）", "md.l 0xf8cc0000 8"),
    ("VDP GFX 区域 0x7000-0x7040", "md.l 0xf8cc7000 16"),
    # --- GPU 提频所需：vdd-gpu 调压器当前值 ---
    ("vdd-gpu 调压器 0xf8a23020", "md.l 0xf8a23020 8"),
    ("CRG GPU 时钟区（0xd4 附近）", "md.l 0xf8a220d4 4"),
    # --- 原有：VDEC / CRG30 ---
    ("CRG 0x70-0x8c（CRG30 区域）", "md.l 0xf8a22070 8"),
    ("VDH 窗口起始", "md.l 0xf8c30000 8"),
    ("VDH CLKSEL/RESET/RST_STATE 区域", "md.l 0xf8c30f00 32"),
    ("SCD 窗口 0xf8c3c000", "md.l 0xf8c3c000 8"),
)


def claim_prompt(ser, out):
    """Spam Ctrl+C until a U-Boot prompt shows up; return True on success."""
    buf = ""
    deadline = time.time() + CLAIM_TIMEOUT
    while time.time() < deadline:
        ser.write(b"\x03")
        time.sleep(0.12)
        data = ser.read(8192)
        if not data:
            continue
        text = data.decode("utf-8", "replace")
        buf += text
        out.write(text)
        out.flush()
        tail = ANSI.sub("", buf)[-400:]
        if any(re.search(p, tail, re.M) for p in PROMPTS):
            return True
    return False


def send(ser, out, cmd):
    for ch in cmd:
        ser.write(ch.encode())
        time.sleep(0.02)
    ser.write(b"\r")
    time.sleep(1.2)
    data = ser.read(65536)
    out.write(f"\n===== {cmd} =====\n")
    if data:
        out.write(ANSI.sub("", data.decode("utf-8", "replace")))
    out.flush()


def main():
    with serial.Serial(PORT, 115200, timeout=0.1) as ser, \
            open(OUT, "w", errors="replace") as out:
        print(f"持续发送 Ctrl+C 抢占 U-Boot（最多 {CLAIM_TIMEOUT}s）…", flush=True)
        claimed = claim_prompt(ser, out)
        print(f"提示符: {'已抢到' if claimed else '未抢到'}", flush=True)
        for title, cmd in COMMANDS:
            print(f"  读 {title}", flush=True)
            send(ser, out, cmd)
    print("完成，日志: " + OUT, flush=True)


if __name__ == "__main__":
    main()

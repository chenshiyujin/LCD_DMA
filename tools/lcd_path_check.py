#!/usr/bin/env python3
"""LCD 显示通路静态检查：不开板判断"方向 B 的改造是否到位"。

检查五件事：
  C1 板级 defconfig 是否打开 SPI DMA
  C2 描述符容量是否足以让一帧只用少数几次 DMA 事务
  C3 DMA 阈值是否合理（命令类小传输仍走轮询）
  C4 ST7789 驱动是否保留"整块发送"快速路径
  C5 传输统计是否可用（Kconfig + 驱动）

用法：
    python3 tools/lcd_path_check.py --openvela ~/openvela
    python3 tools/lcd_path_check.py --openvela ~/openvela --json

退出码：0 = 改造到位；1 = 有未满足项；2 = 源码路径不可用。

AI-assisted: 初版由 AI 生成，已人工核对每个判据对应的源码位置与常量。
"""

import argparse
import json
import os
import re
import sys

EYE_DEFCONFIG = "vendor/espressif/boards/esp32s3/esp32s3-eye/configs/openvela/defconfig"
KCONFIG_LCD = "nuttx/drivers/lcd/Kconfig"
ST7789 = "nuttx/drivers/lcd/st7789.c"

DMA_BUFLEN_MAX = 0x1000 - 1
DEFAULT_BUFSIZE = 2048


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


def defconfig_value(text, sym):
    m = re.search(r"^%s=(.+)$" % re.escape(sym), text, re.M)
    return m.group(1).strip() if m else None


def kconfig_default(root, path, sym):
    try:
        text = read(os.path.join(root, path))
    except OSError:
        return None
    m = re.search(r"^config\s+%s\s*\n(?:.*\n)*?\s*default\s+(\d+)" % re.escape(sym), text, re.M)
    return int(m.group(1)) if m else None


def desc_count(bufsize):
    return bufsize // DMA_BUFLEN_MAX + (1 if bufsize % DMA_BUFLEN_MAX else 0)


def main():
    ap = argparse.ArgumentParser(description="LCD 显示通路静态检查")
    ap.add_argument("--openvela", default=os.environ.get("OPENVELA_DIR", os.path.expanduser("~/openvela")))
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    root = os.path.abspath(os.path.expanduser(args.openvela))
    df_path = os.path.join(root, EYE_DEFCONFIG)
    if not os.path.isfile(df_path):
        print("找不到板级配置：%s" % EYE_DEFCONFIG, file=sys.stderr)
        return 2

    df = read(df_path)
    results = []

    def num(sym, fallback):
        v = defconfig_value(df, sym)
        if v is not None:
            return int(v)
        d = kconfig_default(root, KCONFIG_LCD, sym)
        return d if d is not None else fallback

    xres = num("CONFIG_LCD_ST7789_XRES", 240)
    yres = num("CONFIG_LCD_ST7789_YRES", 240)
    bpp = num("CONFIG_LCD_ST7789_BPP", 16)
    frame_bytes = xres * yres * bpp // 8

    dma = defconfig_value(df, "CONFIG_ESP32S3_SPI_DMA")
    ok = (dma == "y")
    results.append({"id": "C1", "item": "SPI DMA 已启用", "status": "PASS" if ok else "FAIL",
                    "detail": "defconfig: CONFIG_ESP32S3_SPI_DMA=%s（Kconfig 默认 n）" % (dma or "未设置"),
                    "fix": "在板级 defconfig 增加 CONFIG_ESP32S3_SPI_DMA=y"})

    buf = defconfig_value(df, "CONFIG_ESP32S3_SPI_DMA_BUFSIZE")
    bufsize = int(buf) if buf and buf.isdigit() else DEFAULT_BUFSIZE
    descs = desc_count(bufsize)
    single = descs * DMA_BUFLEN_MAX
    tx = (frame_bytes + single - 1) // single
    ok = tx <= 4
    results.append({"id": "C2", "item": "描述符容量足以减少事务数", "status": "PASS" if ok else "FAIL",
                    "detail": ("BUFSIZE=%d -> 描述符 %d 个，单事务约 %d 字节；一帧 %d 字节需 %d 次事务"
                               % (bufsize, descs, single, frame_bytes, tx)),
                    "fix": "把 CONFIG_ESP32S3_SPI_DMA_BUFSIZE 调到 49152（13 个描述符，一帧 3 次事务）"})

    th = defconfig_value(df, "CONFIG_ESP32S3_SPI_DMATHRESHOLD")
    thv = int(th) if th and th.isdigit() else 64
    ok = 0 < thv < frame_bytes
    results.append({"id": "C3", "item": "DMA 阈值合理", "status": "PASS" if ok else "FAIL",
                    "detail": "THRESHOLD=%d：小于该值的传输走轮询（命令字节仍走轮询）" % thv,
                    "fix": "保持 64 左右；过大会让整帧退回轮询"})

    try:
        st = read(os.path.join(root, ST7789))
    except OSError:
        st = ""
    ok = bool(re.search(r"if\s*\(\s*stride\s*==\s*row_size\s*\)", st))
    results.append({"id": "C4", "item": "ST7789 整块发送路径存在", "status": "PASS" if ok else "FAIL",
                    "detail": "st7789_putarea(): stride == row_size 时整帧一次 SPI_SNDBLOCK" if ok else "未找到整块快速路径",
                    "fix": "确认驱动未被改成逐行发送；局部更新才会走逐行路径"})

    try:
        kc = read(os.path.join(root, KCONFIG_LCD))
    except OSError:
        kc = ""
    has_k = "config LCD_ST7789_STATS" in kc
    has_c = "g_xferstats" in st or "st7789_stat_xfer" in st
    ok = has_k and has_c
    results.append({"id": "C5", "item": "传输统计可用", "status": "PASS" if ok else "FAIL",
                    "detail": "Kconfig 选项：%s；驱动埋点：%s" % ("有" if has_k else "无", "有" if has_c else "无"),
                    "fix": "应用 patches/nuttx/0001-st7789-transfer-stats.patch 并打开 CONFIG_LCD_ST7789_STATS"})

    if args.json:
        print(json.dumps({"openvela": root, "frame_bytes": frame_bytes, "results": results},
                         ensure_ascii=False, indent=2))
    else:
        print("openvela 源码：%s" % root)
        print("一帧字节数：%d（%dx%d，%d bpp）" % (frame_bytes, xres, yres, bpp))
        print("=" * 76)
        for r in results:
            print("%s  %-26s %s" % (r["id"], r["item"], r["status"]))
            print("      %s" % r["detail"])
            if r["status"] != "PASS":
                print("      修法：%s" % r["fix"])
        bad = [r["id"] for r in results if r["status"] != "PASS"]
        print("=" * 76)
        print("未满足：%s" % (", ".join(bad) if bad else "无，改造到位"))

    return 1 if any(r["status"] != "PASS" for r in results) else 0


if __name__ == "__main__":
    sys.exit(main())

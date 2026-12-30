#!/usr/bin/env python3
"""静态核对 ESP32-S3-EYE 实验的默认组合。不能代替运行验证。"""
import argparse
import json
import os
from pathlib import Path
import re
import sys

EYE = Path("vendor/espressif/boards/esp32s3/esp32s3-eye")
CHIP = Path("nuttx/arch/xtensa/src/esp32s3")


def check(root, effective):
    def read(name):
        return (root / name).read_text(encoding="utf-8")

    config = Path("nuttx/.config") if effective else EYE / "configs/openvela/defconfig"
    cfg = dict(re.findall(r"^CONFIG_(\w+)=(.*)$", read(config), re.M))
    spi = read(CHIP / "esp32s3_spi.c")
    dma = read(CHIP / "esp32s3_dma.c")
    lcd = read("nuttx/drivers/lcd/st7789.c")
    cam = read(CHIP / "esp32s3_cam.c")
    sensor = read(EYE / "src/esp32s3_board_camera.c")
    video = read("nuttx/drivers/video/v4l2_cap.c")
    app = read("apps/examples/eyecam/eyecam_main.c")
    results = []

    def add(name, ok, detail):
        results.append(dict(id=f"C{len(results)+1}", item=name,
                            status="PASS" if ok else "FAIL", detail=detail))

    def enabled(*keys):
        return all(cfg.get(k) == "y" for k in keys)

    def num(key, default=0):
        return int(cfg[key], 0) if key in cfg else (0 if effective else default)

    add("显示设备与 SPI DMA", enabled("LCD_ST7789", "LCD_DEV", "ESP32S3_SPI_DMA"),
        str(config))
    size = num("ESP32S3_SPI_DMA_BUFSIZE")
    desc = (size + 4094) // 4095
    cap = min(32768, desc * 4032)
    frame = num("LCD_ST7789_XRES", 240) * num("LCD_ST7789_YRES", 240) * num("LCD_ST7789_BPP", 16) // 8
    trans = (frame + cap - 1) // cap if cap > 0 else 0
    bounded = ("(SPI_MS_DATA_BITLEN_V + 1) / 8" in spi and
               "SPI_DMA_DESC_NUM * (4096 - 64)" in spi and "if (i == num)" in dma)
    add("SPI 长度与 GDMA 链尾保护", bounded and cap == 32768 and frame == 115200 and trans == 4,
        f"{desc} 个描述符，分块上限 {cap} B，整帧 {frame} B 预计 {trans} 次像素事务")
    threshold = num("ESP32S3_SPI_DMATHRESHOLD")
    add("小传输轮询", 0 < threshold <= 64, f"DMA 阈值 {threshold}")
    add("RGB565 连续区域", "stride == row_size" in lcd and enabled("LCD_ST7789_DATA_ENDIAN_LITTLE"),
        "连续行走整块发送，面板使用小端数据")
    add("驱动统计", "st7789_stat_xfer" in lcd and enabled("LCD_ST7789_STATS")
        and num("LCD_ST7789_STATS_PERIOD") > 0, "统计周期以像素写调用计")
    add("异步写屏", enabled("LCD_ST7789_ASYNC") and all(s in lcd for s in
        ("ST7789IOC_SUBMIT", "ST7789IOC_DRAIN", "memcpy(slot->pixels", "work_queue_create")),
        "提交前复制，支持等待完成")
    clock = enabled("ESP32S3_CAM", "ESP32S3_CAM_XCLK_LEDC", "ESP32S3_LEDC_TIM0")
    add("OV2640 时钟与探测", clock and num("ESP32S3_LEDC_CHANNEL0_PIN") == 15
        and num("ESP32S3_CAM_XCLK_PIN", 15) == 15 and "pid != 0x26" in sensor
        and "20000000" in sensor, "GPIO15，20 MHz，打开时校验 PID")
    add("连续采集", enabled("VIDEO_STREAM", "SCHED_LPWORK") and "esp32s3_cam_arm(priv)" in cam
        and "work_cancel_sync(LPWORK" in cam and "ret = change_capture_state" in video,
        "V4L2 传递启动错误，完成回调后重启采集")
    add("预览与拍照", enabled("EXAMPLES_EYECAM", "FS_TMPFS") and not enabled("EXAMPLES_CAMERA")
        and all(s in app for s in ("/dev/video0", "VIDIOC_STREAMOFF", "O_EXCL", "CAM_BYTES")),
        "板级 camera，三缓冲、停流与独占新建照片")
    add("调度实验", enabled("EXAMPLES_LCDBENCH", "EXAMPLES_LOADGEN", "SCHED_CPULOAD_SYSCLK"),
        "lcdbench、loadgen 与系统负载计数")
    if effective:
        add("实际构建参数", enabled("ESP32S3_RT_TIMER", "BUILD_FLAT", "SMP") and
            num("VIDEO_REQBUFS_COUNT_MAX") >= 3 and num("EXAMPLES_EYECAM_STACKSIZE") >= 8192
            and cfg.get("LIBC_TMPDIR") == '"/tmp"', "平坦构建，硬件计时，SMP，视频队列与 /tmp")
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--openvela", type=Path, default=os.getenv("OPENVELA_DIR", "~/openvela"))
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--effective", action="store_true", help="使用已生成的 nuttx/.config")
    args = parser.parse_args()
    try:
        rows = check(args.openvela.expanduser(), args.effective)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 2
    if args.json:
        print(json.dumps(rows, ensure_ascii=False, indent=2))
    else:
        for row in rows:
            print("{status} {id} {item}  {detail}".format(**row))
    return int(any(row["status"] != "PASS" for row in rows))


if __name__ == "__main__":
    sys.exit(main())

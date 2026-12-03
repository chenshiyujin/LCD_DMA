# LCD_DMA —— ESP32-S3-EYE 显示通路（方向 B）

课题一的深度优化方向 B：把 LCD 显示通路从"处理器轮询传图"改成"SPI DMA 传图"，并给出可复现的前后对比数据。

本仓库是**驱动部分**的工作区：走查记录、驱动补丁、测量应用与验收方法。

## 目录

```
docs/     显示通路走查、改造设计、验收方法、AI 使用说明
patches/  三份补丁（nuttx / vendor-espressif / apps），按仓库分开
tools/    显示通路静态检查（无板可用，也可作 CI 判据）
```

## 补丁清单

| 补丁 | 目标仓库 | 内容 |
|---|---|---|
| `patches/vendor-espressif/0001-enable-spi-dma.patch` | vendor/espressif | 板级 defconfig 启用 SPI DMA 并设定描述符容量、阈值；打开 ST7789 统计与 lcdbench |
| `patches/nuttx/0001-st7789-transfer-stats.patch` | nuttx | ST7789 传输统计（次数/字节/累计耗时/单次最大），定期打一行日志 |
| `patches/apps/0001-add-lcdbench.patch` | apps | `lcdbench` 测量应用：三类图案 + 整屏刷新计时 |

## 无板可做的验证

```bash
# 1) 静态检查：DMA 是否开启、描述符容量够不够、驱动是否整块发送
python3 tools/lcd_path_check.py --openvela "$HOME/openvela"

# 2) 编译验证（不需要硬件）
cd "$HOME/openvela"
./build.sh "$(pwd)/vendor/espressif/boards/esp32s3/esp32s3-eye/configs/openvela" -j"$(nproc)"
```

## 需要硬件的验证（待板卡到位）

```bash
nsh> lcdbench          # 三类图案的整屏刷新耗时与带宽
```

判据见 `docs/03-验收与测量方法.md`：颜色正确、棋盘格对齐、方向标记不翻转、平均耗时与带宽较改造前下降。

## 关键结论（改造前）

- 板级 defconfig **没有** `CONFIG_ESP32S3_SPI_DMA`，整帧 115200 字节全部由 CPU 轮询搬运。
- SPI 驱动里 DMA 通路是现成的（`esp32s3_spi.c` 的 `esp32s3_spi_dma_exchange`），打开开关即可用。
- 但描述符容量由 `CONFIG_ESP32S3_SPI_DMA_BUFSIZE` 决定，默认 2048 只能放出 1 个描述符，单次事务最多 4095 字节，一帧要切成 29 次。
- DMA 访问 PSRAM 缓冲时按外部内存块大小要求 **64 字节对齐**，帧缓冲必须满足。
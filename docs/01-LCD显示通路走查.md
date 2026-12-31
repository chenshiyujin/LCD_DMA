# LCD 显示通路走查（改造前）

> **历史记录**　本文保留原仓库的早期记录。补丁文件名、传输分块、测试状态及操作步骤以[当前说明](../README.md)和[验证报告](08-代码检查与验证报告.md)为准。

目的：在动手之前把"一帧图从应用走到屏幕"的每一步定位清楚，找出真正的瓶颈在哪里、改哪个文件才有用。本文所有行号对应基线版本（nuttx `76354c63`、vendor_espressif `9c31c8d`）。

## 一、调用链

```
应用 / LVGL
  └─ lcddev ioctl(LCDDEVIO_PUTAREA)            nuttx/drivers/lcd/lcd_dev.c
      └─ st7789_putarea()                      nuttx/drivers/lcd/st7789.c
          ├─ st7789_setarea()                  设窗口（CASET/RASET 命令）
          └─ st7789_wrram()                    发像素
              └─ SPI_SNDBLOCK()                nuttx/drivers/lcd/st7789.c
                  └─ esp32s3_spi_exchange()    nuttx/arch/xtensa/src/esp32s3/esp32s3_spi.c
                      ├─ 长度 > 阈值 → esp32s3_spi_dma_exchange()   （DMA）
                      └─ 否则      → esp32s3_spi_poll_exchange()   （轮询）
```

板级初始化：`nuttx/boards/xtensa/esp32s3/esp32s3-eye/src/esp32s3_board_lcd.c` 第 88 行 `esp32s3_spibus_initialize()` 取 SPI 总线，第 96 行 `st7789_lcdinitialize()` 注册面板。

## 二、四个事实

### 事实 1：整帧本来就走"一次 SPI 调用"

`st7789_putarea()` 里有一条快速路径：

```c
if (stride == row_size)
  {
    ginfo("Using full screen/full row mode\n");
    st7789_wrram(priv, buffer, rows * row_size, 0, 1);   /* count = 1，skip = 0 */
  }
```

`st7789_wrram()` 在非三线制分支里按 `count` 循环发送。整屏更新时 `count = 1`，所以整帧 115200 字节是**一次** `SPI_SNDBLOCK()`。这意味着驱动层不需要"自己拼大块"——瓶颈不在调用次数，而在这一次调用内部是轮询还是 DMA。

（局部更新 `stride != row_size` 时才会退回逐行发送，每行 480 字节。）

### 事实 2：DMA 通路是现成的，但开关没开

`esp32s3_spi_exchange()`：

```c
#ifdef CONFIG_ESP32S3_SPI_DMA
  size_t thld = CONFIG_ESP32S3_SPI_DMATHRESHOLD;

  if ((nwords * priv->nbits) / 8 > thld)
    {
      esp32s3_spi_dma_exchange(priv, txbuffer, rxbuffer, nwords);
    }
  else
#endif
    {
      esp32s3_spi_poll_exchange(priv, txbuffer, rxbuffer, nwords);
    }
```

而 EYE 的板级 `defconfig` 里**没有** `CONFIG_ESP32S3_SPI_DMA`（Kconfig 第 1210 行，默认 n）。所以整帧 115200 字节走的是 `esp32s3_spi_poll_exchange()` —— CPU 逐字搬运，这是方向 B 的主要改进空间。

### 事实 3：描述符容量决定单次 DMA 事务大小

- `ESP32S3_DMA_BUFFER_MAX_SIZE = 0x1000 - 1 = 4095`（`esp32s3_dma.h` 第 59 行）
- `SPI_DMA_DESC_NUM = CONFIG_ESP32S3_SPI_DMA_BUFSIZE / 4095 (+1)`（`esp32s3_spi.c` 第 79-82 行）
- `CONFIG_ESP32S3_SPI_DMA_BUFSIZE` 默认 2048 → 描述符数 **1** → 单次事务最多 **4095 字节**
- 一帧 115200 字节 → `esp32s3_spi_dma_exchange()` 内部循环 **29 次**，每次都要等 DMA 完成

也就是说：只打开 DMA 开关不够，还要把 `SPI_DMA_BUFSIZE` 调大，让一次事务能覆盖更大块，减少等待次数。

### 事实 4：DMA 访问 PSRAM 有 64 字节对齐要求

`esp32s3_dma_setup()` 里会判断源缓冲是否在外部内存：

```c
bool buffer_in_psram = esp32s3_ptr_extram(pdata);
...
if (!tx && buffer_in_psram) { ... alignment = 64 ... }
```

帧缓冲在 PSRAM 里（本板 `CONFIG_ESP32S3_SPIRAM=y`），因此缓冲地址、每行长度都要按对齐要求处理，否则轻则错位、重则传输失败。这一点必须写进验收项，真机上用图案验证。

## 三、字节序

`nuttx/drivers/lcd/Kconfig` 里有 `CONFIG_LCD_ST7789_DATA_ENDIAN_LITTLE`（默认 n，即 MSB first）。真机若出现红蓝互换或颜色错乱，先查这一项，而不是去改驱动代码。

## 四、结论

| 项 | 现状 | 改造动作 |
|---|---|---|
| DMA 开关 | 关闭（轮询传图） | defconfig 打开 |
| 描述符容量 | 2048 → 1 个 → 单事务 4095 B | 调到 49152 → 13 个 → 单事务约 53 KB，一帧 3 次事务 |
| 传输调用次数 | 整帧 1 次（已最优） | 不改 |
| 对齐 | 未检查 | 写进验收项，真机用图案验证 |
| 统计数据 | 无 | 加驱动内统计 + lcdbench 测量 |
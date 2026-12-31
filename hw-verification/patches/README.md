# 补丁说明与来源

所有补丁路径均为 git 标准 `a/<path>`、`b/<path>` 格式，在对应仓库根目录用 `git apply`（默认 `-p1`）即可按文件名序号顺序干净应用。

## 来源区分

- **成员设计包原补丁（未修改一字节，收录进来方便一键按序打齐）**：
  - `nuttx/0001-st7789-transfer-stats.patch`
  - `nuttx/0002-st7789-async-dma.patch`
  - `apps/0001-add-lcdbench.patch`
  - `apps/0002-lcdbench-throughput-sched.patch`
  - `apps/0003-add-loadgen.patch`
- **本次实板测试新增修复补丁（AI 辅助测试定位与代码编写，已实板/主机 ASan 验证）**：
  - `nuttx/0003`–`0005`
  - `apps/0004`–`0006`
  - `vendor-espressif/0001`

> 为什么没有收录成员原 `vendor-espressif/0001`、`0002`？
> 成员 `vendor/0001` 会把 `BUFSIZE=49152` 写进 defconfig（实板导致花屏残缺与假高速），`vendor/0002` 写的 `CONFIG_SCHED_CPULOAD=y` 不是有效 Kconfig 符号（开了也不会让 `ps` 出现 CPU%）。本包 `vendor-espressif/0001-enable-verified-spi-dma-lcd.patch` 直接基于**未改动的板级干净 `defconfig`**（git HEAD）生成，一次性给出经过实板验证的正确配置。若工作树里已经打过成员 `vendor/0001`/`0002`，请先 `git checkout -- boards/esp32s3/esp32s3-eye/configs/openvela/defconfig` 还原干净后再打本包补丁。

## 各补丁作用速查

### nuttx 仓库
| 补丁 | 作用 |
|---|---|
| `0001`（成员） | 新增 `LCD_ST7789_STATS` Kconfig 与统计结构（无调用点） |
| `0002`（成员） | 补上 `wrram` 统计调用点；新增 `LCD_ST7789_ASYNC` 工作队列双槽位异步发送 |
| `0003`（新增） | `esp32s3_dma_setup()` TX 描述符最大长度由 4095 B 改为 `ESP32S3_DMA_BUFLEN_MAX_4B_ALIGNED`（4092 B），保证描述符长度与 `pbuf` 偏移 4 字节对齐 |
| `0004`（新增） | `esp32s3_spi_dma_exchange()` 每块装载前复位 `SPI_DMA_AFIFO_RST`，清除 SPI TX AFIFO 残余字节 |
| `0005`（新增） | 在 `0002` 基础上加固异步驱动：统计输出 `lcdinfo` 改 `syslog(LOG_INFO)`；槽位轮转加临界区保护；非整行 stride 回退同步路径；新增 `st7789_close` 排空在飞槽位并挂到 `lcd_dev_s.close` |

### apps 仓库
| 补丁 | 作用 |
|---|---|
| `0001`–`0003`（成员） | 新增 `lcdbench`、吞吐/优先级/绑核参数与 `loadgen` 工具 |
| `0004`（新增） | `lcdbench` 计时改用 Xtensa `CCOUNT` 微秒级时钟，`avg` 改 `double`，修正 `-s` 带宽多乘 `1e6` 的单位错误 |
| `0005`（新增） | `lcdbench` 在 `run_pattern` 末尾等待在飞异步帧完成，退出时改为**先 `close(fd)` 再 `free(buf)`** |
| `0006`（新增） | `loadgen` 参数校验：非法 `-m`（非 0/1）报错退出（修空指针段错误），`-t < 0` 归一为 `0`（修意外死循环语义） |

### vendor-espressif 仓库
| 补丁 | 作用 |
|---|---|
| `0001-enable-verified-spi-dma-lcd.patch` | 基于干净板级 `openvela` defconfig 开启并配置：SPI DMA（`BUFSIZE=12288`、`THRESHOLD=64`）、像素小端 `DATA_ENDIAN_LITTLE=y`、统计、异步、正确的 `SCHED_CPULOAD_SYSCLK=y`（注释掉 `NONE`）、`lcdbench`/`loadgen`，并将 `RR_INTERVAL` 原地从 200 改为 1 |

## 回滚方式

- 全部补丁按反向顺序 `git apply -R` 回滚（`PKG` 为本提交包解压后的绝对路径）：
  ```bash
  PKG=/path/to/LCD_DMA-verified-fixes
  for p in $(ls -r "$PKG"/patches/nuttx/*.patch); do (cd /path/to/nuttx && git apply -R "$p"); done
  for p in $(ls -r "$PKG"/patches/apps/*.patch);  do (cd /path/to/apps  && git apply -R "$p"); done
  (cd /path/to/vendor/espressif && git apply -R "$PKG/patches/vendor-espressif/0001-enable-verified-spi-dma-lcd.patch")
  ```
- 若只想临时关闭 DMA 做轮询基线对比（保留源码改动）：
  - `CONFIG_ESP32S3_SPI_DMA=n`
  - `CONFIG_LCD_ST7789_DATA_ENDIAN_LITTLE=n`（必须同步关掉）
  - `CONFIG_LCD_ST7789_ASYNC=n`

# LCD_DMA 实板验证与修复补丁包（ESP32-S3-EYE）

本提交包是对《LCD_DMA — ESP32-S3-EYE 显示通路（方向 B）》及《LCD_DMA 驱动与内核系统补充》设计包在**真实 ESP32-S3-EYE 开发板（COM5）**上完成完整测试、问题定位与修复后的成果汇总，可直接并入仓库。

## 测试结论摘要

1. **原补丁原样烧录不能正确显示**：
   - 默认 `BUFSIZE=49152` 使单次 DMA 装载量（53,235 B）超过 SPI `MS_DLEN` 18 位位宽上限（32,768 B），硬件每次只发出约 20,467 B，整帧只发出 **43.1%** 的像素字节，导致画面**明显残缺/条纹乱屏**；此前测出的“10 ms / 65 fps”是少传了 57% 数据造成的假高速。
   - 仅改为 `BUFSIZE=24576` 不溢出 `MS_DLEN`，但由于 GDMA 路径缺少 CPU 轮询路径的 16 位像素字节交换、4095 B 描述符非 4 字节对齐以及 SPI TX AFIFO 未复位，出现颜色错误（绿变紫红）或色带。
2. **底层与异步修复后达到设计预期**（目视判据 1–3 全部通过）：
   - 同步 DMA（对比轮询基线，同一 HR 微秒计时）：单帧均值 **30.15 ms → 23.48 ms（-22.1%）**，带宽 **3.83 → 4.90 MB/s（+28%）**，乒乓吞吐 **27.5 → 34.9 fps**。
   - 异步双缓冲重叠：乒乓吞吐进一步提升至 **39.1–40.1 fps**（较轮询 **+42%~+46%**，已达 40 MHz 线速理论上限的 ~92%）。
   - 120 s 连续压测 5,108 帧 0 失败；**30 分钟连续长稳压测**与**摄像头并发测试**实测结果见 [`../docs/10-实板测试报告.md`](../docs/10-实板测试报告.md)。
3. **系统与工具链问题**：定位并实测复现了 `RR_INTERVAL=200`（2 秒时间片）导致的同优先级负载竞争崩盘（调至 `RR_INTERVAL=1` 后竞争吞吐提升 4 倍以上）、无效的 `CONFIG_SCHED_CPULOAD=y` 符号、统计 `lcdinfo` 静默、异步 `close`/`free` 生命周期竞态、`loadgen` 参数越界空指针段错误，以及 openvela 当前 SMP 下 **`sched_setaffinity` 绑核到 CPU1 即系统冻结**的既有内核问题（与 DMA 无关）。

## 目录结构

```
├── README.md                                  # 本文件
├── docs/
│   （报告已放在仓库根目录 docs/10、docs/11）
│   └── 11-修复补丁与验收操作指南.md           # 打补丁、编译烧录、复测、回滚与注意事项
├── patches/
│   ├── README.md                              # 补丁来源与编号顺序说明
│   ├── nuttx/0001..0005-*.patch               # nuttx 仓库补丁（成员 0001/0002 + 新增 0003–0005）
│   ├── apps/0001..0006-*.patch                # apps 仓库补丁（成员 0001–0003 + 新增 0004–0006）
│   └── vendor-espressif/0001-*.patch          # 基于干净板级 defconfig 的合并推荐配置补丁
├── tools/                                     # 打补丁脚本与全部串口自动化测试脚本
└── test-results/                              # 真机原始串口日志、汇总指标、ASan 与 SMP 复现记录
```

## 快速开始（三步）

1. **打补丁**：在干净的 `nuttx`、`apps`、`vendor/espressif` 仓库上，使用包内脚本一键按序打补丁（自动逐个 `git apply --check` 校验）：
   ```bash
   bash tools/apply_patches.sh <nuttx仓库路径> <apps仓库路径> <vendor/espressif仓库路径>
   ```
   详细前提与手工命令见 [`patches/README.md`](patches/README.md)。
2. **编译烧录**：编译 openvela（**不要运行 `make distclean`**，避免第三方包联网重下），用 esptool 将生成的 `nuttx.bin` 写入 `0x0`：
   ```bash
   esptool --chip esp32s3 --port COM5 --baud 460800 --before default_reset --after hard_reset write_flash 0x0 nuttx.bin
   ```
3. **跑测试**：安装 `pyserial` 后按 [`tools/README.md`](tools/README.md) 运行对应套件（常规对比、异步专项、摄像头并发、30 分钟长稳）。

## 重要提醒（打补丁前必读）

- **SMP `-a` 绑核勿用**：当前内核下任何任务调用 `sched_setaffinity` 绑到 **CPU1（`-a 2`）会立即冻结系统**（已最小复现），测试脚本默认已绕开所有 `-a` 绑核用例。
- **`loadgen` 勿用 `-p 150`**：`loadgen` 全忙模式不让出 CPU，优先级高于 NSH(100) 会导致 shell 长时间饥饿。
- **纯轮询回退**：若需回滚验证纯轮询基线，将 `CONFIG_ESP32S3_SPI_DMA` 设为 `n`，同时把 `CONFIG_LCD_ST7789_DATA_ENDIAN_LITTLE` 设回 `n`（屏幕像素小端配置专用于匹配 GDMA 字节序，CPU 轮询自带字节交换，两者需配套开关）。

# 测试与打补丁工具使用说明

依赖：Python 3 + `pyserial`（`pip install pyserial`），烧录工具 `esptool`。

## 一键打补丁脚本

`apply_patches.sh` 会在每个仓库内**逐个补丁先 `git apply --check` 再 `git apply`**，按文件名序号顺序执行，遇到冲突立即停止：

```bash
bash tools/apply_patches.sh <nuttx仓库> <apps仓库> <vendor/espressif仓库>
```

## 串口测试脚本（默认串口 COM5，115200）

| 脚本 | 用途 | 运行示例（在解压包根目录运行） |
|---|---|---|
| `nsh_session.py` | 通用 NSH 串口会话封装，可单独跑少量命令 | `python tools/nsh_session.py --port COM5 --cmd "uname -a" --cmd "lcdbench -t 10"` |
| `run_board_suite.py` | 基础套件（图案 r30、吞吐 t15、压测 s20、CPU/BW 竞争） | `python tools/run_board_suite.py --port COM5 --out results/basic` |
| `run_safe_suite.py` | HR 安全扩展套件（含 `ps` CPU% 采样、100%/50% CPU 竞争、带宽竞争；`--no-smp` 避开绑核） | `python tools/run_safe_suite.py --port COM5 --no-smp --out results/safe` |
| `run_async_test.py` | 异步专项（含 `xfer` 统计行提取、5 次背靠背生命周期压力测试、异步 CPU 占用） | `python tools/run_async_test.py --port COM5 --visual --out results/async` |
| `run_camera_concurrency.py` | 摄像头持续采集（`camera 0` 不存文件模式）与 LCD DMA 并发测试 | `python tools/run_camera_concurrency.py --out results/camera_conc` |
| `run_soak_30min.py` | 长稳压测（默认 1800 s，支持 `--seconds` 自定义），每 15 s 写一次 `status.json` 进度，完成后追加一次 `r30` 复测 | `python tools/run_soak_30min.py --port COM5 --seconds 1800 --out results/soak_30min` |

## 注意事项

1. **测试前确认无其它程序占用串口**（如串口助手、VS Code 串口监视器）；脚本打开串口后会关闭 DTR/RTS 以免误复位，退出时正常关闭句柄。
2. **硬卡死恢复**：若测试中途遇到异常断电/USB-JTAG 掉线导致板子停在下载模式（无 `nsh>` 提示符），用下面命令做一次 USB-JTAG 硬复位即可恢复正常 Flash 启动：
   ```bash
   esptool --chip esp32s3 --port COM5 --after hard_reset chip_id
   ```
   尽量避免直接强制结束正在占用串口的 Python 进程（会导致 USB-JTAG DTR/RTS 状态残留）。
3. **统计行 `xfer` 格式**：`xfer n=<累计次数> avg=<平均tick数> max=<最大tick数> bytes=<累计字节> maxbytes=<单次最大字节>`。本板 1 tick = 10 ms，正常整帧 `avg≈2`、`maxbytes=115200`。

# LCD_DMA · ESP32-S3-EYE 显示与摄像头实验

在 openVela / NuttX 上用 OV2640 采集 320×240 RGB565 图像，通过 ST7789 预览，或把完整图像保存在 BMP 文件里。保留 `lcdbench` 和 `loadgen`，可独立测量 SPI DMA、异步写屏和调度竞争。

**当前验证状态**　已完成备份、烧录和实机预览。OV2640 完整视野连续预览 120 帧，实测 8.32 FPS，现场确认画面、颜色和朝向正常。ROM 启动摘要告警及验证范围见[检查报告](docs/08-代码检查与验证报告.md)。

## 板上先跑这四条命令

在已运行本版固件的板子上，每条命令结束后再运行下一条。

```sh
lcdbench -r 30
camera 10 -q
camera 120 -f
camera 1 -o /tmp/eye.bmp
```

第一条验证屏幕，第二条只测采集，第三条预览完整视野，第四条保留一张 320×240 照片。正常时 `ls -l /tmp` 能看到 230454 字节的文件。重名会报错，重启会清除内存盘。详见[板卡验收与排障](docs/05-板卡到位后的操作与数据回传.md)。

| 命令 | 用途 |
|---|---|
| `camera` 或 `camera 120` | 丢弃两帧预热画面后预览 120 个有效帧，居中裁掉左右各 40 列 |
| `camera 1` | 显示一帧并退出，屏幕保留最后一次写入的内容 |
| `camera 120 -f -m` | 完整视野缩放至 240×180，上下各留 30 行黑边，水平镜像预览 |
| `camera 10 -q` | 不打开 LCD，单独检查采集 |
| `camera 30 -o /tmp/last.bmp` | 保存最后一个完整帧，预览的裁剪、缩放与镜像不影响照片 |
| `camera 30 -b` | 对调 RGB565 高低字节，影响预览和照片，供排查颜色异常 |
| `lcdbench -s 120` | 同步连续写屏压测 |
| `lcdbench -t 30` | 双缓冲填充和提交，统计到最后一帧写完为止 |

`camera` 的帧数允许 1 至 100000。只指定 `-o` 时默认采一帧。使用板级应用 `EXAMPLES_EYECAM`，保留 NSH 命令名 `camera`。同一时刻只允许一个采集任务。

## 在完整的 openVela 工作区集成

本仓库包含应用源码、按目标仓库拆分的七份补丁、工具和文档。SDK、工具链与依赖需在原 openVela 开发环境中提供。基于 [LCD_DMA 的 9cea245](https://github.com/jituo2006/LCD_DMA/commit/9cea2454f3f534a50720b86850b6f65e51eac495) 和组员压缩包合并修订。**七份补丁已经包含旧版功能，请从未装过本组补丁的 SDK 副本开始。** 已有实验改动的工作区请保留，先用另一份干净副本比对。

在此仓库根目录运行，调整 `SDK` 到实际路径。先检查三个目标目录，全部匹配后再写入。

```sh
LAB="$PWD"
SDK="$HOME/openvela"
python3 tools/apply.py --openvela "$SDK" --check
python3 tools/apply.py --openvela "$SDK"
python3 tools/lcd_path_check.py --openvela "$SDK"
```

`apps/examples/` 供直接查阅，内容已包含在补丁中，无需再复制。`tools/apply.py` 只处理 `patches/`。撤回本版可先执行 `python3 tools/apply.py --openvela "$SDK" --reverse --check`，确认无本地冲突后去掉 `--check`。脚本只改源码，不清理编译产物或修改 Git 历史。

### 编译

在 Linux x86_64 环境中准备项目匹配的 Xtensa 工具链、Kconfig 工具、HAL 子模块和 esptool.py。首次配置前先核对[依赖兼容条件](compat/README.md)。本次构建使用了单独列出的两个兼容补丁，其他版本按需处理。

```sh
cd "$SDK"
export PATH="$SDK/prebuilts/gcc/linux-x86_64/xtensa-esp32s3-elf/bin:$PATH"
./build.sh "$SDK/vendor/espressif/boards/esp32s3/esp32s3-eye/configs/openvela" -j6
python3 "$LAB/tools/lcd_path_check.py" --openvela "$SDK" --effective
esptool.py --chip esp32s3 image_info nuttx/nuttx.bin
```

首次运行可能在自动下载 HAL 之后暴露旧版依赖的错误。应用所需兼容修正后，在已按 EYE 配置的 SDK 根目录可用 `make -C nuttx -j6 EXTRAFLAGS="-Wno-cpp -Wno-deprecated-declarations"` 继续构建。本次镜像采用这一构建流程。静态检查针对默认组合，刻意关闭 DMA 或异步功能做对照会触发相应的 FAIL。

## 代码入口

| 路径 | 关注点 |
|---|---|
| [eyecam](apps/examples/eyecam/eyecam_main.c) · [像素处理](apps/examples/eyecam/eyecam_pixels.h) | V4L2、缓冲管理、预览、保存及错误清理 |
| [lcdbench](apps/examples/lcdbench/lcdbench_main.c) · [loadgen](apps/examples/loadgen/loadgen_main.c) | 性能测量与可控竞争负载 |
| [NuttX 补丁](patches/nuttx/) | SPI/GDMA、ST7789 和摄像头连续采集 |
| [板级补丁](patches/vendor-espressif/) | EYE 配置、引脚、时钟、传感器探测 |
| [异步写屏设计](docs/06-异步发送与双缓冲设计.md) · [调度实验](docs/07-调度与并发实验手册.md) | 接口契约、对照组和测量口径 |
| [验证证据](docs/verification/) | 已链接符号、实际配置、测试记录、源码校验清单 |

原仓库的 00 至 04 和 09 文档保留早期设计与分工记录。现行操作以本页及 05 至 08 为准。

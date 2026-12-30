# 构建依赖的版本差异

以下补丁位于实验源码之外。只在所列版本和错误特征吻合时应用。切换 SDK 或重建自动下载目录后需重新核对。命令假定 `LAB` 指向本仓库，`SDK` 指向 openVela 根目录。

## Espressif HAL

本次使用 `esp-hal-3rdparty` 的 `9fc713a95b1ff150dd0b0647e465d3c624056bb1`。当 SMP 构建在 `clk_ctrl_os.c` 对 `lock_type_t` 报 `invalid initializer` 时，使用 NuttX 的 `SP_UNLOCKED` 初始化结构体锁。

```sh
HAL="$SDK/nuttx/arch/xtensa/src/esp32s3/esp-hal-3rdparty"
git -C "$HAL" apply --check "$LAB/compat/esp-hal-spinlock.patch" &&
git -C "$HAL" apply "$LAB/compat/esp-hal-spinlock.patch"
```

HAL 还需按该版 SDK 的构建规则准备蓝牙控制器、共存、PHY、Wi-Fi 和 mbedTLS 子模块以及配套的六份 mbedTLS 补丁。此处的兼容补丁仅处理锁初始化。

## 100ask 定制 LVGL

本次隔离构建复用了已安装 SDK 中的 LVGL 依赖。`src/core/lv_refr.c` 中有 100ask 添加的 `lvgl_lock` 与 `lvgl_unlock`，EYE 的 `CONFIG_LV_USE_OS=0` 构建没有相应实现，最终链接会失败。补丁在这份专用副本中去掉该扩展，并处理 NuttX 图像缓存代码的 `gettid` 声明和未定义的 `CONFIG_MM_BACKTRACE`。

**仅适用于上述无 OS 锁的实验副本。** 含有这些锁实现的其他板级工程、并发使用 LVGL 的程序及标准上游 LVGL 请跳过。请勿改动共用的 T113 工程。

```sh
LV="$SDK/apps/graphics/lvgl/lvgl"
git -C "$LV" apply --check "$LAB/compat/lvgl-100ask.patch" &&
git -C "$LV" apply "$LAB/compat/lvgl-100ask.patch"
```

两个补丁均已在实际构建副本中通过反向检查。需要撤回时对各自的补丁用 `git apply --reverse --check` 预检，确认后再执行 `git apply --reverse`。

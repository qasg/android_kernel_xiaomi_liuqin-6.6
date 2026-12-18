# Xiaomi Pad 6 Pro (`liuqin`) Linux 6.6.144 Kernel

Linux **6.6.144** kernel source, out-of-tree modules, and `s215` ramdisk configuration for **Xiaomi Pad 6 Pro (`liuqin` / SM8475 `cape`)**, forked from and built upon [QPRS-6/android_kernel_xiaomi_liuqin-6.6](https://github.com/QPRS-6/android_kernel_xiaomi_liuqin-6.6) (originally based on [tgiraud2007/android_kernel_xiaomi_sm8450-6.6](https://github.com/tgiraud2007/android_kernel_xiaomi_sm8450-6.6)).

> 预编译正式版 `boot.img` 请直接前往本仓库 [Releases](https://github.com/qasg/android_kernel_xiaomi_liuqin-6.6/releases) 页面下载。

---

## 分支说明 / Branches

| 分支 / Branch | 说明 / Description |
| --- | --- |
| **`liuqin-6.6-susfs`** *(默认 / Default)* | 集成 **SukiSU-Nova** + **SUSFS v2.4.0** + **KPM 0.14.0**，包含全部驱动修复、树外自定义模块源码与 `s215` ramdisk 配置 |
| **`liuqin-6.6-noksu`** | 纯无 Root 基线（不含 KernelSU / SUSFS Hook），包含全部驱动修复、树外自定义模块源码与 `s215` ramdisk 配置 |
| `liuqin-6.6` | 上游 `QPRS-6/android_kernel_xiaomi_liuqin-6.6` 原始分支 |

---

## 核心特性与修复亮点（截至 `s215`）

- **SukiSU-Nova + SUSFS `v2.4.0` + KPM `0.14.0`**（`liuqin-6.6-susfs` 分支）：11 项 `CONFIG_KSU_SUSFS*` 全开，零 KMI 破坏，兼容 `liuqin-6.6-noksu` 同批编译的 `.ko` 模块。
- **双屏触控与手写笔稳定**（`custom-oot/nt36532-mod/`）：
  - 兼容华星（`m81_42_02_0b`）与天马（`m81_36`）双面板自动识别；
  - 恢复成功后清零 `recovery_attempts` 防永久断触、灭屏 `early_trigger` 同步挂起、压感毛刺滤波（`pen_pressure_deglitch`）、锁屏亮屏 DSI PLL SSC 干扰修复。
- **官方触控键盘套完整支持**（`custom-oot/nanosic-mod/`）：
  - 修复打字角度 Hall 双高误拦截，恢复原厂 5.10 触控板 `94×56 mm` HID 描述符与 PMIC 供电配置。
- **ColorOS 深度适配与内存/调度引擎**（`custom-oot/oplus-tidal-mod/`、`custom-oot/zram-hybrid-mod/`、`custom-oot/ovnet-mod/`）：
  - `oplus_tidal_bridge` v5（16 槽位多 TID 定时衰减）桥接潮汐引擎 / 风驰 `game_opt`；
  - 真 HybridSwap `zram.ko` 双向回写与内存拓展；
  - `oplus_network_vnet` 通讯共享网络支持。
- **USB / MTP / RNDIS & 蓝牙音频修复**：
  - 修复 `dwc3-msm-core` OTG/Type-C 耳机切换与 `soft-LPM`、`usb_f_rndis` USB 网络共享；
  - 修复 `btfm_slim` 蓝牙 A2DP 播放无声，支持 LHDC V5 192kHz；
  - `s215` 由原生 `init` (`u:r:init:s0`) 在 `on early-fs` 前置挂载 `configfs` / `functionfs`（`mtp`/`ptp`/`adb`），彻底解决 SUSFS `mnt_id` 隐藏导致的 MTP 失效。
- **功耗、温控与全局流畅度优化**：
  - `qti_battery_charger` 分级读缓存 + `rc=514` 负缓存，大幅降低亮屏 `PMIC-GLINK` 中断与静置 CPU 占用；
  - 完整 59 路 `thermal_zone` / 18 路 ThermalHAL 温控；
  - `s215` 静置唤醒与连续打断流畅度优化（核心 UI/动画/合成线程亲和性、WALT / uclamp / GPU / VM 参数调优、热路径日志静默）。
- **零数据直开 & DSU 完整支持**：
  - 真实 `/mnt/vendor/persist`、`/dev/ufs-bsg`、前置 VINTF 幽灵 HAL 剔除、清数据首次开机与 DSU 阶段二完整适配（`liuqin-ramdisk/tools/liuqin-dsu-fixlp.c`）。

---

## 目录结构 / Repository Layout

```text
.
├── arch/, drivers/, fs/, kernel/, security/, ...  # Linux 6.6.144 内核源码
├── KernelSU/kernel/                               # SukiSU-Nova 内核模块（仅 liuqin-6.6-susfs 分支）
├── custom-oot/                                    # 树外自定义内核模块源码
│   ├── nt36532-mod/                               # NT36532 触控与手写笔驱动
│   ├── nanosic-mod/                               # Nanosic WN8030 官方键盘驱动
│   ├── oplus-tidal-mod/                           # 潮汐引擎 / game_opt 桥接模块
│   ├── zram-hybrid-mod/                           # HybridSwap zram 驱动
│   └── ovnet-mod/                                 # Oplus 通讯共享虚拟网卡驱动
├── liuqin-ramdisk/                                # s215 ramdisk 脚本、init rc、SELinux 规则与 DSU 工具源码
│   ├── init
│   ├── cam_sepolicy.rule
│   ├── modules.order.{early,late,wifi}
│   ├── metadata/                                  # liuqin-bootdevice.rc、liuqin-*.sh 等
│   └── tools/liuqin-dsu-fixlp.c
└── configs/                                       # 内核构建配置参考
    ├── liuqin-6.6-noksu.config
    └── liuqin-6.6-susfs.config                    # （仅 liuqin-6.6-susfs 分支）
```

---

## 刷入说明 / Flashing Prebuilt `boot.img`

从 [Releases](https://github.com/qasg/android_kernel_xiaomi_liuqin-6.6/releases) 下载最新 `boot-liuqin-stable-s215-nolog.img` 及 `SHA256SUMS.txt`：

1. **校验 SHA-256**，确认镜像完整无损。
2. **先备份当前 `boot` 分区**，建议先临时引导测试后再刷入：
   ```bash
   # 临时测试启动（不写入分区，重启即恢复）
   fastboot boot boot-liuqin-stable-s215-nolog.img

   # 确认正常后正式刷入当前槽位（例如 boot_a）
   fastboot flash boot_a boot-liuqin-stable-s215-nolog.img
   fastboot reboot
   ```
3. **注意事项**：
   - 严禁刷入来历不明的 `persist.img`（会破坏本机 Widevine L1 与传感器校准）。
   - 刷机有风险，请务必提前备份重要数据与原厂 `boot` 镜像。

---

## 编译参考 / Building from Source

准备 Android Clang 工具链（如 `clang-r510928`）与目标分支对应的配置文件（`configs/liuqin-6.6-susfs.config` 或 `configs/liuqin-6.6-noksu.config`）：

```bash
# 1. 编译内核镜像与内置模块
mkdir -p out
cp configs/liuqin-6.6-susfs.config out/.config
make -j$(nproc) O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 olddefconfig
make -j$(nproc) O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 Image modules

# 2. 编译树外自定义模块（以 nanosic-mod / oplus-tidal-mod 为例）
make -j$(nproc) -C . O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 \
  M=$(pwd)/custom-oot/nanosic-mod modules
make -j$(nproc) -C . O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 \
  M=$(pwd)/custom-oot/oplus-tidal-mod modules
```

更多原始硬件适配细节可同时参考上游文档 [README-LIUQIN.md](README-LIUQIN.md) 与 [BUILD-LIUQIN.md](BUILD-LIUQIN.md)。

---

## 致谢 / Credits

- [QPRS-6/android_kernel_xiaomi_liuqin-6.6](https://github.com/QPRS-6/android_kernel_xiaomi_liuqin-6.6) — Xiaomi Pad 6 Pro (`liuqin`) Linux 6.6 bring-up 基线
- [tgiraud2007/android_kernel_xiaomi_sm8450-6.6](https://github.com/tgiraud2007/android_kernel_xiaomi_sm8450-6.6) — SM8450 Linux 6.6 上游树
- SukiSU-Nova & SUSFS 项目贡献者

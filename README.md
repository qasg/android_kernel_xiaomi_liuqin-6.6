# Xiaomi Pad 6 Pro (`liuqin`) Linux 6.6.144 Kernel

Linux **6.6.144** kernel source, out-of-tree modules, and `v2` ramdisk configuration for **Xiaomi Pad 6 Pro (`liuqin` / SM8475 `cape`)**, forked from and built upon [QPRS-6/android_kernel_xiaomi_liuqin-6.6](https://github.com/QPRS-6/android_kernel_xiaomi_liuqin-6.6) (originally based on [tgiraud2007/android_kernel_xiaomi_sm8450-6.6](https://github.com/tgiraud2007/android_kernel_xiaomi_sm8450-6.6)).

> 预编译正式版 `boot.img` 与双版线卡一体包请直接前往本仓库 [Releases](https://github.com/qasg/android_kernel_xiaomi_liuqin-6.6/releases) 页面下载。

---

## 分支说明 / Branches

| 分支 / Branch | 说明 / Description |
| --- | --- |
| **`liuqin-6.6-susfs`** *(默认 / Default)* | 集成 **SukiSU-Nova** + **SUSFS v2.4.0** + **KPM 0.14.0**，包含全部驱动修复、树外自定义模块源码与 `v2` ramdisk 配置 |
| **`liuqin-6.6-noksu`** | 纯无 Root 基线（不含 KernelSU / SUSFS Hook），包含全部驱动修复、树外自定义模块源码与 `v2` ramdisk 配置 |
| `liuqin-6.6` | 上游 `QPRS-6/android_kernel_xiaomi_liuqin-6.6` 原始分支 |

---

## 核心特性与更新亮点（`v2`）

- **SukiSU-Nova + SUSFS `v2.4.0` + KPM `0.14.0`**（`liuqin-6.6-susfs` 分支）：11 项 `CONFIG_KSU_SUSFS*` 全开，ThinLTO + TCP BBR 构建，224 颗驱动模块 ABI/CRC 零破坏。
- **潮汐调度桥 `oplus_tidal_bridge` (`v11`) 与全局流畅度优化**：
  - 统一 UX / IM / Binder / QoS / FrameBoost / GameOpt / FUSE 多路 `uclamp` 合并与精准撤销；
  - 新增 UX 前台同步 BIO 提权（`android_vh_check_set_ioprio` 无锁快路径）、异步事务级 Binder UX 优先级传播与撤销、受温控约束的 GPU 短时按需提档；
  - 回移 EEVDF `place_entity()` 128 位防溢出修复、EROFS 4 页同步内联解压、Per-VMA Lock 缺页单次重试、FUSE 前台提权与 SELinux AVC 缓存扩容（`512 -> 4096`）。
- **USB 3.0 Gen1 (5Gbps)、DP AUX 与蓝牙 LHDC**：
  - 打通 QMP SS PHY + DWC3 USB 3.0 安全链路（开机默认 `super-speed`，实测 `126.4 MB/s`，兼容 USB 2.0 回退与全深度休眠 LPM）；
  - 修复 `msm_drm` DP AUX 注册警告（见 `patches/msm-drm-v2-dp-aux-and-backlight-shutdown.patch`）；
  - 恢复 ColorOS 原生蓝牙 LHDC V5/V3（192kHz）及 offload 编码支持。
- **ZRAM 二级重压缩、内存/存储调优与极致深睡**：
  - 启用 `ZRAM_MULTI_COMP` + `ZRAM_TRACK_ENTRY_ACTIME` + `ZRAM_MEMORY_TRACKING`，自动注册 LZ4 + ZSTD 冷页二级重压缩（息屏/低负载事件驱动，零轮询）；
  - 联合优化 MGLRU (`min_ttl_ms=2000`)、水位缩放、`swappiness=120`、F2FS 锁优先级与 UFS `mq-deadline` (`async_depth=32`)；
  - 默认启用 `RCU_LAZY`、`KFENCE_DEFERRABLE`、`WQ_POWER_EFFICIENT`，修复触控唤醒中断配对与官方键盘卸载时序，稳守 DDR 99.7% / CXSD 99.6% / AOSD 91.0% 硬件深睡基线。
- **重启体验与系统兼容完善**：
  - 持久化挂载 `/metadata/opex` 与 `/metadata/boot_monitor` 根治每次开机“正在优化应用”，保留 `/metadata` 防误格护栏；
  - 驱动层（`msm_lastclose` / `dsi_bridge_disable` / `dsi_panel_disable` / 硬重启全通道放电）+ `rbootanim` 淡出后自动切断 IPS 背光双重防护，消除重启/关机灰屏；
  - 保留 `v1` 全部双屏触控（华星/天马）、手写笔、官方触控键盘套、59 路温控、MTP/RNDIS、清数据直开与 DSU 适配。

---

## 目录结构 / Repository Layout

```text
.
├── arch/, drivers/, fs/, kernel/, security/, ...  # Linux 6.6.144 内核源码
├── KernelSU/kernel/                               # SukiSU-Nova 内核模块（仅 liuqin-6.6-susfs 分支）
├── custom-oot/                                    # 树外自定义内核模块源码
│   ├── nt36532-mod/                               # NT36532 触控与手写笔驱动
│   ├── nanosic-mod/                               # Nanosic WN8030 官方键盘驱动
│   ├── oplus-tidal-mod/                           # 潮汐引擎 / game_opt / Binder / BIO / GPU 桥接模块 (v11)
│   ├── zram-hybrid-mod/                           # HybridSwap + LZ4/ZSTD 二级重压缩 zram 驱动
│   └── ovnet-mod/                                 # Oplus 通讯共享虚拟网卡驱动
├── patches/                                       # 树外 msm_drm 显示驱动补丁参考
├── liuqin-ramdisk/                                # v2 ramdisk 脚本、init rc、SELinux 规则与 DSU 工具源码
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

从 [Releases](https://github.com/qasg/android_kernel_xiaomi_liuqin-6.6/releases) 下载最新 `boot-liuqin-6.6-v2.img`（KSU 版）、`boot-liuqin-6.6-v2-noksu.img`（无 Root 版）或 `liuqin-6.6-v2-hybrid.zip`（线卡一体包）及 `SHA256SUMS.txt`：

1. **校验 SHA-256**，确认镜像完整无损。
2. **先备份当前 `boot` 分区**，建议先临时引导测试后再刷入：
   ```bash
   # 临时测试启动（不写入分区，重启即恢复）
   fastboot boot boot-liuqin-6.6-v2.img

   # 确认正常后正式刷入当前槽位（例如 boot_a）
   fastboot flash boot_a boot-liuqin-6.6-v2.img
   fastboot reboot
   ```
3. **注意事项**：
   - 严禁刷入来历不明的 `persist.img`（会破坏本机 Widevine L1 与传感器校准）。
   - 刷机有风险，请务必提前备份重要数据与原厂 `boot` 镜像。

---

## 编译参考 / Building from Source

准备 Android Clang 工具链（如 Clang 22 + LLD）与目标分支对应的配置文件（`configs/liuqin-6.6-susfs.config` 或 `configs/liuqin-6.6-noksu.config`）：

```bash
# 1. 编译内核镜像与内置模块
mkdir -p out
cp configs/liuqin-6.6-susfs.config out/.config
make -j$(nproc) O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 LOCALVERSION= olddefconfig
make -j$(nproc) O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 LOCALVERSION= Image modules

# 2. 编译树外自定义模块（以 oplus-tidal-mod / zram-hybrid-mod 为例）
make -j$(nproc) -C . O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 LOCALVERSION= \
  M=$(pwd)/custom-oot/oplus-tidal-mod modules
make -j$(nproc) -C . O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 LOCALVERSION= \
  M=$(pwd)/custom-oot/zram-hybrid-mod modules
```

更多原始硬件适配细节可同时参考上游文档 [README-LIUQIN.md](README-LIUQIN.md) 与 [BUILD-LIUQIN.md](BUILD-LIUQIN.md)。

---

## 致谢 / Credits

- [QPRS-6/android_kernel_xiaomi_liuqin-6.6](https://github.com/QPRS-6/android_kernel_xiaomi_liuqin-6.6) — Xiaomi Pad 6 Pro (`liuqin`) Linux 6.6 bring-up 基线
- [tgiraud2007/android_kernel_xiaomi_sm8450-6.6](https://github.com/tgiraud2007/android_kernel_xiaomi_sm8450-6.6) — SM8450 Linux 6.6 上游树
- SukiSU-Nova & SUSFS 项目贡献者

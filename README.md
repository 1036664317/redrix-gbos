# Googlebook OS (Android 17) for HP Elite Dragonfly Chromebook (`redrix`)

面向 **HP Elite Dragonfly 13.5" Chromebook (`redrix`, Intel Core i5-1245U / `brya`, 16GB RAM, 256GB NVMe)** 的 **Googlebook OS (Android 17)** 完整硬件移植、深度功耗调优与**系统内无损差分 OTA** 工程。

> **核心设计原则**
> - **零风险引导**：基于原厂 coreboot + depthcharge + `kexec` trampoline，**无需刷 MrChromebox / 不改主板 SPI**，随时可一键恢复 ChromeOS。
> - **无损 OTA 升级**：内置 HDiffPatch 差分引擎与自动滚动 `baseline` CI，每次更新仅几 MB～十几 MB，**全程不碰 `userdata`**。
> - **日用级调优**：从四扬声器 B&O DSP、12 核大小核调度、500 nit 屏幕自动亮度校准到 80% 充电保护与 S0ix 深度休眠，全链路按 `redrix` 真机实测调校。

---

## 1. 硬件适配与功能状态

### ✅ 已完整适配并真机验证
| 子系统 | 硬件 / 方案 | 实现与调优说明 |
|---|---|---|
| **存储与分区** | 256GB NVMe SSD (`/dev/nvme0n1`) | 满血识别 `224.8 GiB` `userdata`（`install_to_ssd.sh` 自动清零旧加密头确保扩容） |
| **核显与图形** | Intel Iris Xe (`8086:46a8`) | `i915` + Mesa `iris` (GLES / `skiagl`) + Intel `ANV` Vulkan (`androidboot.churro.vulkan=intel`) |
| **视频硬解 / 编码** | Intel VAAPI (`cros-codecs`) | **AV1 / HEVC(H.265) / VP9 / H.264 / VP8** 全格式硬件编解码 |
| **显示与护眼省电** | BOE `2678` 13.5" 2256×1504 500 nit | 专属 [power/display_id_4614471226077136640.xml](power/display_id_4614471226077136640.xml) 500 nit 标定 + 室内柔和自动亮度曲线 + `i915.enable_psr=1` 面板自刷新 + `60Hz↔40Hz` 空闲降频 |
| **四扬声器与音频** | `sof-rt5682` + 4× `MAX98390` + DMIC | 内核加载原厂 `dsm_param_*Google_Redrix.bin` + [audio/dsp.ini](audio/dsp.ini) B&O 3 频段 DRC & 8 频段 EQ + [audio/volume_curves.xml](audio/volume_curves.xml) 原厂音量曲线 + 4 路 HDMI/DP 音频；禁用多余 CS35L56 `sound_card_init` |
| **CPU 调度与能耗** | i5-1245U（2P + 8E = 12 线程） | [power/powerhint.json](power/powerhint.json) 解锁全部 12 核（前台 `0-11`、后台与全屏视频 `4-11` 全 E-core）、`top-app uclamp.min=0`、全局 Intel HWP `EPP=balance_power`（省电模式 `power`） |
| **温控遥测** | `ThermalHAL AIDL v3` | [power/thermal_info_config.json](power/thermal_info_config.json) 接入 `x86_pkg_temp` 与 Intel RAPL `package-0`（风扇与功耗继续由原生 ChromeOS EC 平滑管理） |
| **80% 充电保护** | ChromeOS EC (`/dev/cros_ec`) | 恢复 `IDesktopPowerChargeControl/default` HAL（[power/hal_desktop_charge_control_default.rc](power/hal_desktop_charge_control_default.rc)），系统设置内「电池优化」开关实测 80% 停充直供主板 |
| **休眠与唤醒** | S0ix (`[s2idle]`) | 支持合盖深度休眠与开盖秒唤醒 |
| **指纹识别** | ChromeOS FP MCU (`/dev/cros_fp`) | 独立原生 C++ `IFingerprint` V3 AIDL HAL（[fingerprint/crosfp_redrix_hal.cpp](fingerprint/crosfp_redrix_hal.cpp)），支持录入与锁屏解锁 |
| **前置摄像头** | Intel IPU6 + Hi556 | [camera/redrix_ipu6_camd.cpp](camera/redrix_ipu6_camd.cpp) SoftISP + `g_webcam`/`dummy_hcd` 桥接，支持预览、拍照与 1080p30 硬件录像 |
| **传感器与变形** | 7 颗 EC IIO 硬件传感器 | 360° 铰链角度、双加速度计、陀螺仪、环境光、RGB 色温、方向传感器全在线，支持平板模式自动旋转（[overlay/](overlay/)） |
| **触控板与手写笔** | ELAN2703 压感触控板 + ELAN2513 触屏/笔 | [touchpad/Vendor_04f3_Product_323b.idc](touchpad/Vendor_04f3_Product_323b.idc) 优化轻触点击压力阈值与防慢速漂移；支持 USI 手写笔 |
| **无线与虚拟化** | Intel AX211 + KVM | Wi-Fi 6E（5GHz 节能模式正常）、蓝牙、`/dev/kvm` + 内置 Linux 终端（VmTerminal） |
| **无损增量 OTA** | RedrixUpdater + `redrix_otad` + Trampoline | GitHub Actions 自动构建发布 + 滚动 `baseline` 几 MB 差分更新 |

### ⚠️ 已知硬件 / 架构边界
- **Widevine DRM 与 Play Integrity**：`redrix` 主板为上一代 **Cr50** 安全芯片（非新款 Googlebook 的 Ti50），且系统运行于解锁开发者模式与自定义分区下，因此 Widevine 为 **L3**（YouTube / B 站 / 爱优腾等正常 1080p/4K 硬解，Netflix / Disney+ 受限），不支持硬件级 Play Integrity `STRONG`。
- **键盘背光开机状态**：快捷键开关与亮度调节正常，但重启后由 ChromeOS EC 恢复默认状态（为保持零后台常驻开销，未启用轮询守护进程）。
- **Cast your phone's apps（跨设备应用投射）**：需手机端具备系统特权版 `com.google.ambient.streaming` 及完整 Google 跨设备信任链；第三方 ROM 手机建议在 Linux 终端使用 `scrcpy --new-display` 替代。

---

## 2. 仓库目录结构

```text
redrix-gbos/
├── .github/workflows/
│   ├── build-ota.yml               # 自动编译、打包全量/差分 .gota、发布 Release 并滚动更新 baseline
│   └── check-upstream.yml          # 定时检查上游 project-churro 更新
├── audio/
│   ├── dsp.ini                     # redrix 原厂 B&O 3 频段 DRC + 8 频段 EQ（适配 dras）
│   ├── volume_curves.xml           # 映射自 ChromeOS sof-rt5682.card_settings 的扬声器音量曲线
│   └── redrix-audio-disable-sci.rc # 禁用 lapis 专用的 CS35L56 sound_card_init
├── camera/
│   ├── redrix_ipu6_camd.cpp        # IPU6 ISYS + Hi556 SoftISP -> UVC Gadget 桥接守护进程
│   └── redrix-camera.rc            # 相机服务 init 配置
├── fingerprint/
│   ├── crosfp_redrix_hal.cpp       # 直连 /dev/cros_fp 的 IFingerprint V3 AIDL HAL
│   └── android.hardware.biometrics.fingerprint-service.redrix.rc
├── ota/
│   ├── redrix_otad.cpp             # 系统内按需启动的 OTA 暂存与校验守护进程
│   ├── redrix-ota.rc               # redrix_otad 服务配置
│   ├── redrix-ota-trigger.rc       # system_ext 属性触发器（空闲零常驻内存）
│   └── sepolicy_*.cil              # redrix_otad 与 RedrixUpdater SELinux 策略
├── overlay/                        # 360° 翻转平板模式与传感器权限 RRO
├── patches/kernel/                 # dummy_hcd 与 webcam 内核补丁（用于 IPU6 相机桥接）
├── power/
│   ├── powerhint.json              # 12 核 Alder Lake (2P+8E) 调度、uclamp=0 与 EPP=balance_power
│   ├── thermal_info_config.json    # x86_pkg_temp + Intel RAPL package-0 温控遥测
│   ├── display_id_4614471226077136640.xml # BOE 2678 500 nit 屏幕标定与自动亮度曲线
│   ├── hal_desktop_charge_control_default.rc
│   └── com.android.desktop.power.charge_control.xml
├── scripts/
│   ├── apply_churro_redrix_patch.py # 为上游 project-churro 注入 LXC 无 loop 构建 + redrix 全套适配
│   ├── build_trampoline_kernel_auto.sh / build_kexec_trampoline.sh
│   ├── ci_build_ota.sh             # 纯用户态编译 + EROFS 增量修补 + 全量/差分 .gota 打包脚本
│   ├── redrix_ota_pack.py          # REDRIX_OTA_V1 格式与 HDiffPatch 打包器
│   └── upgrade_gbos_release.py     # 上游大版本恢复镜像一键分卷无损升级工具
├── touchpad/
│   └── Vendor_04f3_Product_323b.idc # ELAN2703 压感触控板轻点与防漂移配置
├── trampoline/
│   ├── init                        # kexec 跳板引导、0.5s 静默救援 Shell 与无损 OTA 合并引擎
│   └── install_to_ssd.sh           # 从 U 盘一键无损安装至内置 256GB NVMe SSD
└── updater-app/                    # Chromebook 桌面端「Googlebook 更新」特权 App 源码
```

---

## 3. 从零打包完整镜像与刷入教程

> 适用环境：Debian / Ubuntu / WSL2 或无特权 LXC 容器（全程纯用户态操作，无需 `losetup` / `mount`）。

### 前置准备
1. **Chromebook 端开启开发者模式并允许 USB 启动**：
   - 进入开发者模式（`Esc + Refresh + Power` → `Ctrl+D`）。
   - 在 ChromeOS 终端（`Ctrl+Alt+T` → `shell` 或 VT2 `Ctrl+Alt+F2`）中执行一次：
     ```bash
     sudo crossystem dev_boot_usb=1
     ```
2. **准备构建机依赖与源码**：
   ```bash
   git clone https://github.com/1036664317/redrix-gbos.git
   cd redrix-gbos
   # 安装基础构建工具（或参考 scripts/wsl2_setup_deps.sh）
   sudo apt-get update && sudo apt-get install -y \
     bc bison flex libssl-dev libelf-dev dwarves cpio xz-utils gawk kmod \
     busybox-static kexec-tools gdisk cgpt dosfstools mtools util-linux \
     vboot-kernel-utils erofs-utils attr zip unzip curl python3 pigz
   ```
3. **准备上游 Googlebook OS 恢复镜像**：获取 `lapis` 官方签名恢复镜像（`android-desktop_signed_recovery_image.bin`）。

---

### 步骤 1：编译跳板内核（`trampoline.kpart`）
自动下载 Linux 6.6.68 LTS 内核、打包内置 BusyBox + `kexec` + `hpatchz` + `install_to_ssd` 的 initramfs，并用 ChromeOS 开发测试密钥签名为 `out/trampoline.kpart`：

```bash
bash scripts/build_trampoline_kernel_auto.sh
```

### 步骤 2：克隆上游 `project-churro` 并打包完整 `redrix` 镜像
```bash
# 1. 拉取上游 project-churro 并注入 redrix 硬件适配 + LXC 无 loop 补丁
source upstream_version.env
git clone --depth 1 --branch "$UPSTREAM_BRANCH" "$UPSTREAM_REPO" project-churro
python3 scripts/apply_churro_redrix_patch.py project-churro

# 2. 使用 REDRIX_KPART 模式构建完整可启动镜像（约 26–28 GiB）
export REDRIX_KPART="$PWD/out/trampoline.kpart"
export REDRIX_AUDIO_DIR="$PWD/audio"
export REDRIX_POWER_DIR="$PWD/power"
export REDRIX_FP_SRC="$PWD/fingerprint/crosfp_redrix_hal.cpp"
export REDRIX_DUMP_TAR="$PWD/scripts/redrix-hw-dump-20261223-194501.tar.gz"

bash project-churro/churro.sh \
  --image /path/to/android-desktop_signed_recovery_image.bin \
  --out out/redrix_churro_gbos.img
```

> **提示**：如果需要把最新的 `RedrixUpdater.apk`、`redrix_otad`、`redrix_ipu6_camd`、`audio/`、`power/` 等组件同步打进新镜像，可从 `out/redrix_churro_gbos.img` 提取 `vendor_a` 和 `system_ext_a` 后运行 `scripts/ci_build_ota.sh` 生成 `.gota`，或直接在刷机进系统后通过 **RedrixUpdater** 在线更新到最新 GitHub Release。

### 步骤 3：将完整镜像写入启动 U 盘（≥ 32GB）
- **Windows**：使用 **Rufus** 或 **balenaEtcher**，选择 `out/redrix_churro_gbos.img` 直接写入 U 盘（DD 镜像模式）。
- **Linux / macOS**：
  ```bash
  sudo dd if=out/redrix_churro_gbos.img of=/dev/sdX bs=4M status=progress conv=fsync
  sync
  ```
  > 写完后 U 盘上的 `GBOS_BOOT`（第 5 分区）为 FAT32，可在 Windows 下直接看到并编辑 `gbos_cmdline.txt`。

### 步骤 4：U 盘启动并一键安装到内置 256GB SSD
1. 插入 U 盘，开机在开发者模式界面按 **`Ctrl+U`** 从 U 盘启动。
2. **先测试 U 盘直接进系统（可选）**：不按任何键，约 15 秒后会直接进入 Googlebook OS 桌面，可先确认硬件一切正常。
3. **刷入内置 NVMe SSD**：
   - 重启按 **`Ctrl+U`**，在黑屏静默窗口（**0.5 秒内**）迅速按 **空格键 / 任意键** 进入 BusyBox 救援 Shell；
   - 执行内置的一键安装脚本（会清空内置 SSD 原有 ChromeOS 数据，并自动将 `userdata` 扩展至全盘 `224.8 GiB`、重写随机 GUID 与内部启动 `PARTUUID`）：
     ```sh
     install_to_ssd
     ```
   - 确认目标盘为 `/dev/nvme0n1` 后输入 **`YES`** 回车，等待拷贝完成并自动同步；
   - 输入 `poweroff -f` 关机，**拔掉 U 盘**；
   - 再次开机按 **`Ctrl+D`**，即可从内置 256GB SSD 高速启动 Googlebook OS！

---

## 4. 无损差分 OTA 工作流

```text
GitHub Push (main)
        │
        ▼  GitHub Actions (.github/workflows/build-ota.yml)
1. 下载 baseline Release 中的上一版 vendor_a.img.gz / system_ext_a.img.gz
2. 纯用户态解包 EROFS → 注入最新编译产物与配置 → 重打包 EROFS（保留 SELinux xattr）
3. 用 HDiffPatch 生成几 MB 级 -delta.gota（未改动分区自动跳过）+ 完整 .gota
4. 发布新 GitHub Release，并自动将新版分区回写覆盖到 baseline（滚动基线）
        │
        ▼
Chromebook「Googlebook 更新」App (RedrixUpdater)
  ├── 在线检查 GitHub 最新 Release → 一键流式写入 super 尾部 3 GiB 暂存区
  └── 回读 SHA-256 校验通过 → 优雅重启
        │
        ▼
Trampoline (KERN-A / p2)
  └── 二次校验 → HDiffPatch 无损合入目标分区 → 回读验签 → 清空暂存头 → kexec 启动新系统
        ★ 全程不碰 userdata，保留全部应用与个人数据 ★
```

### 首次启用 CI 增量构建（初始化 `baseline`）
只需在**首次建仓**或**更换上游 Googlebook OS 底包大版本**时，将基础 `vendor_a.img.gz` 与 `system_ext_a.img.gz` 上传到名为 `baseline` 的 GitHub Release：

```bash
gh release create baseline \
  out/baseline/vendor_a.img.gz \
  out/baseline/system_ext_a.img.gz \
  --title "Baseline Partitions for CI OTA" \
  --notes "Base vendor_a and system_ext_a EROFS images for rolling delta OTA"
```

此后每次向 `main` 分支推送代码，CI 都会自动：
- 基于 `baseline` 生成极小体积的 `-delta.gota`（与上一版已安装系统精确匹配）；
- 发布完成后自动滚动更新 `baseline`，保证下一次推送继续命中几 MB 差分更新。

> **注**：如果机器跳过了中间版本导致差分基线哈希不一致，RedrixUpdater 会提示改用全量包——刷一次最新全量 `.gota`（同样不碰 `userdata`）重新对齐基线即可，之后恢复几 MB 差分更新。

---

## 5. 上游 Googlebook OS 大版本升级

当 Google 发布新版 Googlebook OS 恢复镜像时，通过 `project-churro` + `scripts/apply_churro_redrix_patch.py` 生成新版镜像后，执行一条命令即可自动提取变更分区、嵌入跨版本 `lp_metadata`、按 1.8 GiB 自动分卷并发布：

```bash
python3 scripts/upgrade_gbos_release.py \
  --new-img out/redrix_churro_gbos.img \
  --old-img out/redrix_churro_gbos.prev.img \
  --build-id v20270115-gbos-new \
  --desc "Googlebook OS upstream upgrade" \
  --include-boot \
  --include-kpart out/trampoline.kpart \
  --out-dir out/gbos_ota_release \
  --publish --update-baseline
```

---

## 6. 日常维护与排错速查

- **进入救援 Shell**：按 `Ctrl+D` 后的静默 `0.5s` 窗口内按空格/任意键，可进入 BusyBox 救援终端（支持 `lsblk`、`blkid`、`dmesg`、查看 `/tmp/boot.log`）。
- **常用 ADB 自检命令**（连接无线调试后）：
  ```bash
  # 1. 验证 80% 充电保护（80% 时 status=4 NOT_CHARGING）
  adb shell dumpsys battery

  # 2. 验证 12 核调度、uclamp=0 与 EPP=balance_power
  adb shell 'for d in top-app foreground background system-background; do echo "$d=$(cat /dev/cpuset/$d/cpus)"; done; echo "uclamp=$(cat /dev/cpuctl/top-app/cpu.uclamp.min)"; echo "epp=$(cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference)"'

  # 3. 验证 ThermalHAL 与实时 CPU 封装温度
  adb shell dumpsys thermalservice | grep -E "HAL Ready|Temperature\{|CoolingDevice\{"

  # 4. 验证 B&O dsp.ini 与 BOE 2678 500 nit 屏幕配置已加载
  adb shell logcat -d | grep "Got DSP filter params"
  adb shell dumpsys display | grep "mLoadedFrom="
  ```
- **换电池参考型号**：`redrix` 原装电池为 **4 芯 7.7V 50Wh**，型号丝印 **`HSTNN-DB9W` / `DK04XL` / `L93559-005`**（与 HP Elite c1030 通用；注意区分 14c 的 11.55V `BC03XL` 以及 Windows Dragonfly 的 15.4V 电池）。

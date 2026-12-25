# Googlebook OS (Android 17) for HP Elite Dragonfly Chromebook (`redrix`)

基于原厂 coreboot + depthcharge + kexec trampoline（**无需刷 MrChromebox / 不改 SPI**）的 Googlebook OS (Android 17) 完整移植与**系统内无损 OTA** 工程。

## 已验证硬件支持
- **256GB 内置 NVMe SSD**（满血 224.8 GiB `userdata`）
- **核显硬件加速 + Intel ANV Vulkan**（i915 46A8 + Mesa iris/anv）+ Linux 终端（VmTerminal）
- **四扬声器音频 + 耳机 + DMIC**（`sofrt5682` + 4x `MAX98390` + 原厂 DSM 校准）
- **原生指纹录入与锁屏解锁**（`fingerprint/crosfp_redrix_hal.cpp`）
- **IPU6 + Hi556 前置摄像头（预览/拍照/1080p30 硬件录像）**（`camera/redrix_ipu6_camd.cpp` + `patches/kernel/{dummy_hcd,webcam}.patch`）
- **360° 翻转平板模式 + 四方向自动旋转 + 环境光传感器**（`overlay/`）
- **压感触控板轻点 + 防慢速漂移**（`touchpad/Vendor_04f3_Product_323b.idc`）
- **系统内无损 OTA 增量更新**（`ota/` + `updater-app/` + `trampoline/` + `.github/workflows/`）

## 无损 OTA 工作流

```
GitHub Push / 每日自动检查上游 project-churro
        │
        ▼  GitHub Actions (.github/workflows/)
自动编译 NDK 原生守护进程 / RRO / trampoline.kpart / RedrixUpdater.apk
        │  打包 .gota + manifest.json → 发布 GitHub Release
        ▼
Chromebook「Googlebook 更新」App（走系统代理/VPN）
  ├── 在线检查 GitHub Release → 一键流式下载写入 super 尾部 3 GiB 暂存区
  └── 或手动下载 .gota → 本地文件选择写入暂存区
        │  SSD 回读 SHA-256 校验通过 → 优雅重启
        ▼
Trampoline (p2) 自动二次校验 → 逐分区刷入 + 回读验签 → 清暂存头 → kexec 启动新系统
  ★ 全程不碰 userdata，保留全部用户数据 ★
```

## 推送到你的 GitHub 仓库

```bash
cd /root/gbos/chromebook
git remote add origin https://github.com/<你的用户名>/<你的仓库名>.git
git push -u origin main
```

### 启用完整增量分区 CI（推荐）
在 GitHub 上创建一个 tag 为 `baseline` 的 Release，上传当前的 `vendor_a_patch_ota1.img.gz`（重命名为 `vendor_a.img.gz`）和 `system_ext_patch_rot2.img.gz`（重命名为 `system_ext_a.img.gz`）：
```bash
gh release create baseline \
  out/vendor_a_patch_ota1.img.gz#vendor_a.img.gz \
  out/system_ext_patch_rot2.img.gz#system_ext_a.img.gz \
  --title "Redrix OTA Baseline Partitions" \
  --notes "Base vendor_a and system_ext_a EROFS images for CI incremental patching"
```
此后每次 `git push` 或上游更新，GitHub Actions 都会自动重编并打包完整可用的 `.gota` 发布到 GitHub Releases，在 Chromebook 桌面打开 **「Googlebook 更新」** App 填入 `<你的用户名>/<你的仓库名>` 即可一键在线检查更新、自动下载刷入或下载本地手动更新。

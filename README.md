# AstroDX NX — Nintendo Switch Native Loader

基于 Switch Android `.so` 原生加载器架构移植的 **AstroDX**（Nintendo Switch 自制 `.nro` 加载器）。  
本仓库**仅包含纯开源加载器源码与构建脚本**，不包含任何 AstroDX 闭源二进制（`.so`）、Unity 游戏资源或谱面文件（BYO-APK）。

- **当前默认分支 (`unity6-2.2`)**：适配 **AstroDX `2.2.0.0023`**（Unity `6000.3.18f1` / Unity 6.3）
- **旧版分支 (`master`)**：适配 **AstroDX `2.0.0-b4`**（Unity 2022），与 2.2 独立共存

---

## 核心特性（v2.2 / `unity6-2.2`）

- **Unity 6.3 (6000.3.18f1) 原生适配**：完整重定位 21 处动态分配器站点、GC/VM/Video 偏移、ALooper 管线、60 Hz VSync 驱动与 `Class.forName` 触控 JNI。
- **完整支持简体中文显示**：首次启动自动提取 Switch 系统内置 `pl:u` 简体中文字体至 `sysfonts/`，并重写 SFNT `name` 表以完美匹配 Unity DynamicOS TextMeshPro 回退链。
- **原生 `libnx` `audout` 三缓冲音频引擎**：彻底绕开 devkitPro `libSDL2.a` 的 `SWITCHAUDIO_PlayDevice` 死循环缺陷，打歌、暂停、重试、切歌全程稳定发声。
- **FFmpeg H.264 视频 PV / BGA 播放**：基于 Switch FFmpeg 7.1 实现 MediaNDK shim 与 `VideoMediaMemoryOutput`，支持谱面 MP4 背景视频流畅播放。
- **内存与重试稳定性优化**：重平衡堆布局（~2.4 GB newlib 堆 + 768 MB 连续 GPU 缓冲池 + 512 MB mmap arena + 768 MB 连续位图 OC 内存池），彻底解决反复重试导致的 `0xCE01` (`KMemoryBlock`) 崩溃与 4K 贴图 OOM。
- **同时兼容 Title Override（39-bit）与桌面 NSP 前端（36-bit）**：支持最多 4 个 64 MB 对齐 OC 栈区窗口、`svcQueryMemory` 内核 `ThreadLocal` 页避让，以及安全的 `mmap_fallback` 局部 `munmap` 计数，修复桌面前端黑屏与调 Mod 开歌崩溃。
- **首次启动开箱即用**：首次无存档启动时自动设置默认界面缩放 `ui_scale_factor = 0.8`（已有存档绝不覆盖）；文件系统 shim 完整适配 HOS FAT32（`sendfile` 回退、目录 `rename` 拷贝回退、控制字符/非法字符清洗），内置教学谱 `AstroDX Tutorial` 与 `AstroDX Liftoff__ (Believing)` 零报错自动解压。

---

## 安装与使用（自备原版 APK）

### 1. 准备游戏文件（BYO-APK）
从官方发布的 Android **AstroDX `2.2.0.0023`** APK 中解压以下文件，连同编译好的 `astrodx_nx.nro` 按如下目录结构放入 Switch TF 卡：

```text
SD:\switch\astrodx220\
├── astrodx_nx.nro              # 本仓库编译出的主程序（含图标与版本号）
├── libmain.so                  # 来自 APK: lib/arm64-v8a/
├── libunity.so                 # 来自 APK: lib/arm64-v8a/
├── libil2cpp.so                # 来自 APK: lib/arm64-v8a/
├── lib_burst_generated.so      # 来自 APK: lib/arm64-v8a/
├── libbass.so                  # 来自 APK: lib/arm64-v8a/
├── libbassmix.so               # 来自 APK: lib/arm64-v8a/
├── libbassopus.so              # 来自 APK: lib/arm64-v8a/
├── assets\                     # 来自 APK: assets/（含 aa/ 与 bin/Data/）
└── levels\                     # 谱面目录（自行放入谱面文件夹）
```

> 谱面格式与安卓版完全一致：将谱面文件夹（内含 `maidata.txt`、`track.mp3/.ogg/.opus`、`bg.jpg/.png`、可选 `pv.mp4`）直接放入 `SD:\switch\astrodx220\levels\` 即可，支持中文/日文目录名。

### 2. 启动方式（重要）
必须使用**完整内存模式**启动（切勿使用相册 Applet 模式）：
- **方式一（Title Override）**：在 Switch 主界面**按住 R 键不放**打开任意已安装游戏进入 hbmenu，再启动 **AstroDX 2.2**。
- **方式二（桌面 NSP 前端）**：支持直接通过 Sphaira 或自制 Forwarder 安装到桌面启动。

---

## 编译指南

### 工具链要求
- **devkitPro devkitA64 r23**（`gcc 13.2.0` / `ld 2.32`）
- **libnx `4.5.0`**（重要：切勿升级至 4.12，该组合在 HOS 23.0.1 下 `__libnx_init` 会硬故障）
- **switch-mesa 20.1.0** + **SDL2 2.28.5** + **Switch FFmpeg 7.1**（置于 `third_party/ffmpeg/`）
- Python 3（用于链接后 3 项 ELF 修补：`strip_textrel.py`、`tls_abi_patch.py`、`stub_symbols.py`）

### 构建命令（Windows PowerShell）
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
```
编译产物为根目录下的 `astrodx_nx.nro`。如需打开诊断日志排查问题，可将 [source/config.h](source/config.h) 中的 `#define DEBUG_LOG 0` 改为 `1` 后重新编译。

---

## 版本更新记录（Branches & Tags）

本仓库通过分支与 Git Tag 完整记录了 2.0 与 2.2 的每一次关键里程碑迭代：

### AstroDX 2.2（`unity6-2.2` 分支，Unity 6.3 / 6000.3.18f1）
| Tag | 说明 |
| --- | --- |
| `v2.2.0-u6-p1-bringup` | Unity 6.3 初始适配：入口符号、21 处分配器站点、GC/VM/Video 偏移、AChoreographer |
| `v2.2.0-u6-p2-manifest` | 更新资源清单以匹配 `data.unity3d` + `catalog.bin` |
| `v2.2.0-u6-p3-enoent` | 空路径返回 POSIX `ENOENT`，避免 `il2cpp.usym` 全卡递归 |
| `v2.2.0-u6-p4-alooper` | 补齐 UI 线程 `ALooper` 与 `ALooper_addFd` fakefd 管道分发 |
| `v2.2.0-u6-p5-choreographer` | 禁用 Java Choreographer 与 Swappy 帧节奏器 |
| `v2.2.0-u6-p6-vsync60` | UI 线程驱动 60 Hz VSync 回调（`libunity+0x780010`），成功出图 |
| `v2.2.0-u6-p7-touch-jni` | 实现 `Class.forName` 补齐 `MotionEvent` / `InputDevice` / `PackageManager` / `Build`，修复触控 |
| `v2.2.0-u6-p8-sysfonts` | 提取 Switch 内置 `pl:u` CJK 字体映射为 `/system/fonts` + `/etc/fonts.xml` |
| `v2.2.0-u6-p9-scfont-bass` | SFNT `name` 表重命名修复简中缺字乱码；屏蔽 `BASS_ATTRIB_NOBUFFER` 阻塞 |
| `v2.2.0-u6-p10-heap-rebalance` | 内存重平衡（~2.4 GB newlib 堆 / 768 MB GPUA / 512 MB mmap arena），修复 4K 贴图/视频/线程 OOM |
| `v2.2.0-u6-p11-oc-bitmap` | 连续位图 OC 内存池（768 MB），消除暂停重试 `0xCE01` (`KMemoryBlock`) 崩溃 |
| `v2.2.0-u6-p12-native-audout` | 原生 `libnx` `audout` 三缓冲高优先级音频线程替换 `SDL_switchaudio`，消除切歌/重开卡死 |
| `v2.2.0-0023-r1` | 首个关闭 `DEBUG_LOG` 的 2.2 正式 Release 构建 |
| `v2.2.0-0023-r2-aslr-fix` | 移除泄漏 8 GB `virtmem` 预留的旧探测逻辑，修复桌面前端偶发黑屏 |
| `v2.2.0-u6-p13-forwarder-tls` | OC 槽位分配前通过 `svcQueryMemory` 避让 36-bit 前端内核 `ThreadLocal` 页（修 `rc=0xd401`） |
| `v2.2.0-u6-p14-forwarder-uaf` | 扩展至 4 个 OC 栈区窗口；修复 `mmap_fallback` 局部 `munmap` UAF 与未清零缺陷，解决调 Mod 后开歌崩溃 |
| `v2.2.0-u6-p15-fs-rename-copy` | 修复 `sendfile_stub` `errno=EINVAL`、`rename_fake` 覆盖与拷贝回退、`getcwd_fake`、`getExternalCacheDir`、线程安全 `readdir` |
| `v2.2.0-u6-p16-tutorial-crlf` | `normalize_sdmc_path` 自动剔除 `\r\n` 控制字符并清洗 FAT32 非法字符，彻底解决内置教学谱解压失败 |
| `v2.2.0-0023-r3` / `v2.2.0-0023-release` | 首次启动默认种子 `ui_scale_factor = 0.8` + `DEBUG_LOG 0` 最终正式版 |

### AstroDX 2.0（`master` 分支，Unity 2022）
| Tag | 说明 |
| --- | --- |
| `v2.0.0-p1-sharing-fix` | 合成确定性 `(st_dev, st_ino)` 修复 `ERROR_SHARING_VIOLATION` |
| `v2.0.0-p2-touch-bass` | 注册触屏 `InputDevice`、修复 `BASS_PluginLoadW` 与 `AudioManager` 音量 |
| `v2.0.0-p3-opensl-ui` | 修复 OpenSL FLOAT 格式、延迟加载 BASS 插件与 160/240 dpi UI 缩放 |
| `v2.0.0-p5-clock-abi` | 修复 `clock_gettime`/条件变量时钟与 Linux `ETIMEDOUT` ABI 映射 |
| `v2.0.0-p6-ffmpeg-pv` | 基于 FFmpeg 实现 MediaNDK shim 与 MP4 PV 视频播放（含独立 fd 修复 2 秒截断） |
| `v2.0.0-b4p7-release` | 2.0 正式 Release 构建（`DEBUG_LOG 0`、增量 GC、图标与 NACP 元数据） |

---

## 开发说明（AI 协同开发声明）

本项目在移植、逆向定位、代码编写与实机排障过程中，使用 **DeepSeek V4.1 Flash** 与 **Gemini 4 Neon** 模型协同开发完成。

---

## 免责声明与版权说明

1. **原作归属**：AstroDX（原 MaipadDX）为 Reflektone（GitHub: `2394425147/astrodx`）开发并免费发布的社区项目，本项目仅提供 Nintendo Switch 平台下的原生运行加载器适配，并非官方发布版本。
2. **免费与开源声明**：AstroDX 官方及本移植加载器均永久完全免费，严禁用于任何形式的商业售卖、付费打包或盈利性分发。加载器代码沿用上游 Switch `.so` 加载器开源生态的 MIT 许可（详见 [LICENSE.ref](LICENSE.ref)）。
3. **版权与使用范围**：本仓库不包含任何原版游戏二进制、资源文件或谱面。用户需自行获取原版 APK 资源用于个人学习与自用体验，切勿未经授权公开再分发原版游戏资源或受版权保护的谱面/音视频文件。
4. **风险提示**：使用自制系统及第三方加载器可能存在设备稳定性、存档或数据丢失风险，使用本软件产生的一切后果由使用者自行承担；如原版权方认为本项目存在不妥，请联系移除。

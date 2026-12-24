# AstroDX NX

> 在 Nintendo Switch 上原生运行 **[AstroDX](https://github.com/2394425147/astrodx)** Android ARM64 版本的 Homebrew 兼容层 / Loader。

**当前默认分支 (`unity6-2.2`)：AstroDX `2.2.0.0023`（Unity `6000.3.18f1` / Unity 6.3）— `v2.2.0-pad3.6`**  
**旧版维护分支 (`master`)：AstroDX `2.0.0-b4`（Unity 2022），与 2.2 独立共存**

本仓库**仅包含纯开源加载器源码与构建脚本**，不包含任何 AstroDX 闭源二进制（`.so`）、Unity 游戏资源或谱面文件（BYO-APK）。  
自 `v2.2.0-0023-pad*` 起，双摇杆环形触控增强（原 Pad+）、ADOFAI 风格发光拖尾与 512 KB 零开销内存黑匣子已直接合入主迭代线 `unity6-2.2`，**同时完整保留掌机原生 10 指多点触屏体验**。

[English](#english)

---

## 项目状态

当前已适配并经过 Switch 实机验证：

- [x] **AstroDX `2.2.0.0023` / Unity 6.3 (`6000.3.18f1`) 原生加载**：重定位 21 处动态分配器站点、GC/VM/Video 偏移、ALooper 管线、60 Hz VSync 驱动与 `Class.forName` 触控 JNI
- [x] **完整简体中文显示**：首次启动自动提取 Switch 系统 `pl:u` 简体中文字体至 `sysfonts/`，并重写 SFNT `name` 表匹配 Unity DynamicOS TextMeshPro 回退链
- [x] **原生 `libnx` `audout` 三缓冲音频引擎**：绕开 `libSDL2.a` 的 `SWITCHAUDIO_PlayDevice` 死循环缺陷，打歌、暂停、重试、切歌稳定发声
- [x] **FFmpeg H.264 视频 PV / BGA 播放**：基于 Switch FFmpeg 7.1 实现 MediaNDK shim 与 `VideoMediaMemoryOutput`
- [x] **双摇杆圆形判定环虚拟触控**：左摇杆蓝点（`L`/`ZL`）与右摇杆红点（`R`/`ZR`）独立双指映射，与实体 10 指触屏零冲突并存，支持底座 Pro 手柄游玩
- [x] **ADOFAI 风格双层辉光渐变拖尾**：支持关闭 / 短 / 中 / 长 4 档，推摇杆即见柔和光晕与渐细尾迹
- [x] **原生中文悬浮设置面板**：按 `-` 减号键呼出，带判定环校准参考圈，实时预览并持久化至 `gamepad.cfg`
- [x] **512 KB 零开销内存黑匣子日志**：正常游玩零 TF 卡写入，崩溃 / 卡死自动落盘，`L3 + R3` 一键导出快照
- [x] **Title Override（39-bit）与桌面 NSP 前端（36-bit）双兼容**：预锁定 8 个 Horizon `KThreadLocalPage` + 12 个 OC 栈区窗口，彻底消除启动随机 `rc=0xd401` 与反复重试 `0xCE01` 崩溃
- [x] **切 `HOME` / 休眠唤醒干净挂起与稳态时钟**：补全 `hosversion` 启动初始化，改用 `NoSuspend` 回调，切后台时排空 GPU、停止 `audout` 硬件流并同步存档；采用单调受限虚拟 VSync 时钟，彻底修复休眠/长暂停唤醒后 `Time.deltaTime` 归零导致的 `0fps` 异常与打击特效不显示
- [x] **开箱即用、长局稳定性与 FAT32 文件系统加固**：首次无存档启动自动写入默认 `ui_scale_factor = 0.8`（已有存档不覆盖）；内置教学谱零报错自动解压；专用 512 MB GPU 池与 OC 物理池彻底解耦 + 最小窗口优先分配，根治长局反复开歌/进设置调延迟 OOM；加固 FAT32 大小写重命名保护与路径末尾点/空格清洗

---

## 手柄操控与中文悬浮设置面板

### 按键映射

| 按键 | 功能 |
| --- | --- |
| **实体触屏（10 指）** | 随时可用；触碰屏幕时自动隐藏非活动摇杆触点并安全抬指 |
| **左摇杆 + `L` 或 `ZL`** | 左手虚拟触点（默认蓝点，pointer id 10），1:1 映射中央圆形判定区 |
| **右摇杆 + `R` 或 `ZR`** | 右手虚拟触点（默认红点，pointer id 11），1:1 映射中央圆形判定区 |
| **`-`（减号键）** | 打开 / 关闭原生中文悬浮设置面板（打开时显示白色判定环校准圈） |
| **十字键 上 / 下 / 左 / 右（菜单内）** | 选择设置项 / 实时调节数值并预览 |
| **`A`（菜单内）** | 切换当前选项或执行「导出运行日志 / 恢复默认」 |
| **`B` 或 `-`（菜单内）** | 关闭面板（已做返回键隔离，不会误触游戏返回） |
| **`L3 + R3`（双摇杆按下）** | 随时将当前 512 KB 内存黑匣子保存为 `snapshot.log` |

> **零切换自动显隐（左右独立判定）**：哪边摇杆推离死区或按下对应肩键，就只显示哪一侧触点；静置超过设定时间（默认 `3.0s`）自动淡出隐藏。菜单选歌等界面可直接使用手柄十字键 / `A` / `B` 或触屏操作。

### 悬浮面板可调参数（保存于 `gamepad.cfg`）

| 设置项 | 默认值 | 说明 |
| --- | --- | --- |
| 触点样式 | `圆点` | 圆点 / 圆环 / 十字 / 菱形 |
| 拖尾效果 | `中` | 关闭 / 短 / 中 / 长（双层辉光渐变彗星尾迹） |
| 触点大小 | `0.75` | 实时缩放虚拟触点与光晕半径 |
| 不透明度 | `65%` | 调节虚拟触点与拖尾透明度 |
| 左点 / 右点颜色 | `蓝色` / `红色` | 10 种预设高对比色块（亦可手填 `#RRGGBB`） |
| 判定环半径 | `0.440` | 与屏幕中央 AstroDX 判定环对齐 |
| 圆心纵偏 | `+0.000` | 微调判定环垂直中心 |
| 摇杆死区 | `8%` | 防止轻微微偏触发显示 |
| 自动隐藏 | `3.0 秒` | 可设为关闭常显 |

---

## 安装与运行（自备原版 APK / BYO-APK）

### 1. 准备游戏文件

从原版项目仓库 [2394425147/astrodx](https://github.com/2394425147/astrodx) 官方发布的 Android **AstroDX `2.2.0.0023`** APK 中解压以下文件，连同编译好的 `astrodx_nx.nro`（或发行包中的 `.nro`）放入 Switch TF 卡：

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

> - **谱面目录命名重要提醒（UTF-8 / 中文路径）**：Switch 原生系统底层文件系统默认**不完整支持中文 / 日文等非 ASCII 文件夹名**。如果您的 Switch **未安装大气层中文路径（FS UTF-8）补丁**，往 `levels\` 放入中文/日文文件夹（或让游戏现场解压带中日文标题的 `.adx`/`.zip`）会被系统底层拒绝或隐藏，表现为您放入的谱面打开游戏后“消失/只剩默认两首”。
>   - **推荐做法（无需系统补丁）**：在电脑上解压谱面，将 `levels\` 下的**谱面文件夹名改为纯英文或数字**（例如 `SD:\switch\astrodx220\levels\haiditan\` 或 `levels\001\`），文件夹内第一层直接放置 `maidata.txt`、`track.mp3/.ogg/.opus`、`bg.jpg/.png` 及可选 `pv.mp4`（不要多套一层目录）。**这完全不影响游戏内正常显示中文/日文歌名与曲师**（歌名读取自 `maidata.txt` 内部 `&title=`）。
>   - 如果您的 Switch 已安装大气层 FS UTF-8（中文路径）补丁，则可直接使用中文/日文目录名。
> - 从旧版无手柄 `2.2.0-0023` 升级时，只需用新版 `.nro` **直接覆盖原版 `.nro`**，不会影响任何谱面、存档或设置。
> - 也支持放在 SD 卡根目录 `SD:\astrodx220\` 等自定义目录（加载器会按 `argv[0]` 自动定位）。

### 2. 启动方式（重要）

必须使用**完整内存模式**启动（**切勿使用相册 Applet 模式**）：

- **方式一（Title Override）**：在 Switch 主界面**按住 `R` 键不放**打开任意已安装游戏进入 hbmenu，再启动 **AstroDX 2.2 Pad+**。
- **方式二（桌面 NSP 前端）**：支持直接通过 Sphaira 或自制 Forwarder 安装到桌面启动。

### 3. 已知注意事项（系统内存池与后台插件）

- 所有 `.nro` 自制程序在 Horizon OS 下均没有独立 `SystemResourceSize`（日志显示 `system_resource=0 MB`），底层 `nvdrv` / `vi` 资源只能共用全局 `SystemUnsafe` 池（全机约 44 MB）。
- 若机器上同时常驻过多后台 sysmodule 导致待机 `SystemUnsafe` 池余量极低，在 **AstroDX 挂起于后台时不关闭直接打开相册版 `hbmenu` / `Sphaira`** 可能会触发系统合成器卡死。
- **建议**：关闭不常用的后台插件以保留充足的系统内存余量，或在需要打开相册版自制软件前先在主页按 `X` 关闭 AstroDX。

---

## 存档与配置文件

以下文件均保存在游戏目录（如 `SD:\switch\astrodx220\`）下，更新主程序前建议提前备份：

- `prefs.kv`：Unity `PlayerPrefs` 键值存档（含 UI 缩放等设置）
- `settings.json` / `cache`：AstroDX 游戏内设置与缓存
- `gamepad.cfg`：双摇杆触控样式、拖尾、颜色、判定环校准与自动隐藏配置
- `config.txt`：分辨率等加载器运行配置（`handheld_res` / `docked_res`）

---

## 故障诊断（零开销内存黑匣子）

默认构建启用 `DEBUG_LOG 2`（512 KB 内存环形缓冲区）：**正常游玩期间零 TF 卡写入、零帧率与卡顿开销**。异常时日志自动或一键输出至游戏目录：

| 文件 / 触发方式 | 说明 |
| --- | --- |
| `crash_report.log`（自动） | 发生崩溃 / 闪退时自动落盘（含崩溃前 512 KB 运行轨迹、寄存器与符号化调用栈） |
| `hang_report.log`（自动） | 主渲染停滞超过 8 秒（冷启动宽限 25 秒）时看门狗自动抓取全部关键线程状态 |
| `snapshot.log`（手动） | 随时同时按下 **`L3 + R3`** 或在 `-` 菜单点击「导出运行日志」一键保存当前轨迹 |
| `enable_debug.txt`（可选） | 在游戏目录新建同名空文件即可临时开启实时 `debug.log` 写入，删除即恢复零写入模式 |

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

编译产物为根目录下的 `astrodx_nx.nro`。日志模式可在 [source/config.h](source/config.h) 中通过 `DEBUG_LOG` 调整（`0` 关闭、`1` 实时写入、`2` 默认 512 KB 零写入黑匣子）。

---

## 版本更新记录（Branches & Tags）

### AstroDX 2.2（`unity6-2.2` 分支，Unity 6.3 / `6000.3.18f1`）

| Tag | 说明 |
| --- | --- |
| `v2.2.0-0023-pad3.6-release` | 内存池与路径安全加固：`oc_pool`/`mmap_fallback` 绕过专用 512 MB GPU 池、OC 窗口改为最小窗口优先 + 安全尾槽校验、`mmap_arena_free` 支持精确尾部裁剪（根治长局多次开歌/调延迟 OOM）；加固 `rename_fake` FAT32 大小写重命名防自删、路径段末尾 `.`/空格清洗及真 UTF-8 `mbsnrtowcs`/`wcsnrtombs`；过滤无害空 FBO `0x8CD7` 日志刷屏 |
| `v2.2.0-0023-pad3.5-release` | 改为单调受限虚拟 VSync 时钟（休眠/暂停唤醒钳位并补发两拍 60 Hz 节拍），根治休眠或长暂停唤醒后 `TimeManager` 外推至未来导致的 `0fps` 溢出与打击粒子特效不显示 |
| `v2.2.0-0023-pad3.4-release` | 补回 `setsys` `hosversionSet` 启动初始化；改用 `AppletFocusHandlingMode_NoSuspend` 在切 `HOME` 时排空 GPU、停止 `audout` 硬件音频流并降低后台轮询 |
| `v2.2.0-0023-pad3.3-release` | 新增切 `HOME` 挂起处理（暂停 vsync/audio/看门狗并同步存档）；移除未使用的 `socketInitializeDefault()`；补全 GLES3 FBO/BlendEq 状态保存与恢复 |
| `v2.2.0-0023-pad3.2-release` | 启动前预锁定 8 个 Horizon `KThreadLocalPage` 并扩展至 12 个 OC 栈区窗口，根除随机 `rc=0xd401` 启动崩溃 |
| `v2.2.0-0023-pad3.1-release` | 修复 `L3+R3` 保存提示 tick 下溢闪退并移至右上角；冷启动看门狗宽限放宽至 25 秒 |
| `v2.2.0-0023-pad3-release` | 新增 512 KB 零开销内存黑匣子日志系统与 ADOFAI 风格双层辉光渐变拖尾 |
| `v2.2.0-0023-pad2-release` | 左右摇杆触点独立显隐判定；内嵌抗锯齿简体中文悬浮设置面板字库（`tools/gen_hud_font.py`） |
| `b0655db` (`gamepad-p1`) | 初版双摇杆圆形判定环虚拟触控与原生 GLES 悬浮设置面板（`gamepad.cfg`） |
| `v2.2.0-0023-release` / `r3` | 无手柄纯净版定版：首次启动默认 `ui_scale_factor = 0.8` + `DEBUG_LOG 0` |
| `v2.2.0-u6-p16-tutorial-crlf` | `normalize_sdmc_path` 清洗 `\r\n` 与 FAT32 非法字符，解决内置教学谱解压报错 |
| `v2.2.0-u6-p15-fs-rename-copy` | 修复 `sendfile` `errno`、`rename` 拷贝回退、`getcwd_fake`、`getExternalCacheDir`、线程安全 `readdir` |
| `v2.2.0-u6-p14-forwarder-uaf` | 扩展至 4 个 OC 栈区窗口；修复 `mmap_fallback` 局部 `munmap` UAF，解决调 Mod 开歌崩溃 |
| `v2.2.0-u6-p13-forwarder-tls` | OC 槽位通过 `svcQueryMemory` 避让 36-bit 前端内核 `ThreadLocal` 页 |
| `v2.2.0-0023-r2-aslr-fix` | 移除泄漏 8 GB `virtmem` 预留的旧探测逻辑，修复桌面前端偶发黑屏 |
| `v2.2.0-u6-p12-native-audout` | 原生 `libnx` `audout` 三缓冲高优先级音频线程替换 `SDL_switchaudio` |
| `v2.2.0-u6-p11-oc-bitmap` | 连续位图 OC 内存池（768 MB），消除暂停重试 `0xCE01` 崩溃 |
| `v2.2.0-u6-p10-heap-rebalance` | 内存重平衡（~2.4 GB newlib 堆 / 768 MB GPUA / 512 MB mmap arena） |
| `v2.2.0-u6-p9-scfont-bass` | SFNT `name` 表重命名修复简中缺字乱码；屏蔽 `BASS_ATTRIB_NOBUFFER` 阻塞 |
| `v2.2.0-u6-p8-sysfonts` | 提取 Switch 内置 `pl:u` CJK 字体映射为 `/system/fonts` + `/etc/fonts.xml` |
| `v2.2.0-u6-p7-touch-jni` | 实现 `Class.forName` 补齐 `MotionEvent` / `InputDevice` / `PackageManager` / `Build` |
| `v2.2.0-u6-p6-vsync60` | UI 线程驱动 60 Hz VSync 回调（`libunity+0x780010`），成功出图 |
| `v2.2.0-u6-p5-choreographer` | 禁用 Java Choreographer 与 Swappy 帧节奏器 |
| `v2.2.0-u6-p4-alooper` | 补齐 UI 线程 `ALooper` 与 `ALooper_addFd` fakefd 管道分发 |
| `v2.2.0-u6-p3-enoent` | 空路径返回 POSIX `ENOENT`，避免全卡递归 |
| `v2.2.0-u6-p2-manifest` | 更新资源清单以匹配 `data.unity3d` + `catalog.bin` |
| `v2.2.0-u6-p1-bringup` | Unity 6.3 初始适配：入口符号、21 处分配器站点、GC/VM/Video 偏移 |

### AstroDX 2.0（`master` 分支，Unity 2022）

| Tag | 说明 |
| --- | --- |
| `v2.0.0-b4p7-release` | 2.0 正式 Release 构建（`DEBUG_LOG 0`、增量 GC、图标与 NACP 元数据） |
| `v2.0.0-p6-ffmpeg-pv` | 基于 FFmpeg 实现 MediaNDK shim 与 MP4 PV 视频播放 |
| `v2.0.0-p5-clock-abi` | 修复 `clock_gettime` / 条件变量时钟与 Linux `ETIMEDOUT` ABI 映射 |
| `v2.0.0-p3-opensl-ui` | 修复 OpenSL FLOAT 格式、延迟加载 BASS 插件与 UI 缩放 |
| `v2.0.0-p2-touch-bass` | 注册触屏 `InputDevice`、修复 `BASS_PluginLoadW` 与音量 |
| `v2.0.0-p1-sharing-fix` | 合成确定性 `(st_dev, st_ino)` 修复 `ERROR_SHARING_VIOLATION` |

---

## Roadmap

- [x] AstroDX `2.2.0.0023`（Unity 6.3）原生运行、简中字体、音频与 H.264 视频 PV
- [x] 双摇杆独立双指环形触控、ADOFAI 发光拖尾与原生中文悬浮设置面板
- [x] 512 KB 零开销内存黑匣子与崩溃 / 卡死自动取证
- [x] 切 `HOME` 干净挂起与 `KThreadLocalPage` 碰撞崩溃修复
- [ ] 可选定制带 `SystemResourceSize` 的独立 NSP 转发前端
- [ ] 持续跟进后续 AstroDX 版本适配与细节打磨

---

## 项目来源与致谢

- 原版游戏项目：**AstroDX**（Reflektone）— <https://github.com/2394425147/astrodx>
- 底层 Loader / Shim 基础设施沿用开源 Nintendo Switch / Android `.so` 加载器项目生态（含 `phigros_nx` 等上游思路），感谢所有上游项目与贡献者。
- 本项目在移植、逆向定位、代码编写与实机排障过程中，使用 **DeepSeek V4.1 Flash** 与 **Gemini 4 Neon** 模型协同开发完成。

---

## 免责声明与版权说明

1. **原作归属**：AstroDX（原 MaipadDX）为 Reflektone（GitHub: [2394425147/astrodx](https://github.com/2394425147/astrodx)）开发并免费发布的社区项目，本项目仅提供 Nintendo Switch 平台下的原生运行加载器适配，并非官方发布版本。
2. **免费与开源声明**：AstroDX 官方及本移植加载器均永久完全免费，严禁用于任何形式的商业售卖、付费打包或盈利性分发。加载器代码沿用上游 Switch `.so` 加载器开源生态的 MIT 许可（详见 [LICENSE.ref](LICENSE.ref)）。
3. **版权与使用范围**：本仓库不包含任何原版游戏二进制、资源文件或谱面。用户需自行获取原版 APK 资源用于个人学习与自用体验，切勿未经授权公开再分发原版游戏资源或受版权保护的谱面/音视频文件。
4. **风险提示**：使用自制系统及第三方加载器可能存在设备稳定性、存档或数据丢失风险，使用本软件产生的一切后果由使用者自行承担；如原版权方认为本项目存在不妥，请联系移除。

---

# English

## About

**AstroDX NX** is an unofficial native compatibility layer / `.nro` loader for running the Android ARM64 release of **[AstroDX](https://github.com/2394425147/astrodx)** on Nintendo Switch.

- **Default branch (`unity6-2.2`)**: Targets **AstroDX `2.2.0.0023`** (Unity `6000.3.18f1` / Unity 6.3), now including the dual-stick ring touch enhancement (formerly Pad+), glowing trails, Chinese HUD overlay, and zero-IO flight recorder.
- **Legacy branch (`master`)**: Targets **AstroDX `2.0.0-b4`** (Unity 2022).

This repository contains **only open-source loader code and build scripts** — no AstroDX APKs, proprietary `.so` binaries, Unity assets, or charts are distributed (BYO-APK).

## Key Features (`unity6-2.2` / `v2.2.0-pad3.6`)

- [x] Native Unity 6.3 (`6000.3.18f1`) bring-up with 60 Hz VSync, `ALooper`, and touch JNI
- [x] Simplified Chinese UI via Switch `pl:u` shared fonts and SFNT `name` table rewriting
- [x] Native `libnx` `audout` triple-buffered audio backend + FFmpeg 7.1 H.264 PV/BGA video playback
- [x] **Dual-stick circular ring touch**: Left Stick (`L`/`ZL`, blue dot) & Right Stick (`R`/`ZR`, red dot) coexist independently with 10-finger real touchscreen input, with per-side auto-show/hide
- [x] **ADOFAI-style glowing tapered trails** (`OFF` / `SHORT` / `MEDIUM` / `LONG`)
- [x] **Embedded Chinese GLES quick-settings overlay** (`-` Minus button, persisted in `gamepad.cfg`)
- [x] **512 KB zero-IO RAM flight recorder** (`crash_report.log`, `hang_report.log`, `L3+R3` `snapshot.log`, optional `enable_debug.txt`)
- [x] **Stability, Memory & Sleep/Wake fixes**: Dedicated 512 MB GPU arena decoupled from `oc_pool`/`mmap_fallback` + best-fit OC window packing & exact arena tail-trim (fixes long-session/settings OOM), `KThreadLocalPage` pre-pinning + 12 OC windows (fixes random `0xd401` boot crashes), FAT32 case-only rename & trailing dot/space path hardening, `hosversionSet` init, `NoSuspend` focus hook draining GPU & stopping `audout` cleanly, clamped virtual VSync clock (fixes `0fps` overflow & missing hit particles after Power Sleep/pause), unused `socketInitializeDefault()` removed
- [x] Compatible with both **Title Override (39-bit)** and **NSP forwarders (36-bit)**

## Setup & Notes

1. Copy `astrodx_nx.nro` alongside `libmain.so`, `libunity.so`, `libil2cpp.so`, `lib_burst_generated.so`, `libbass*.so`, and `assets/` extracted from your legally obtained **AstroDX `2.2.0.0023`** APK (from the official repository: <https://github.com/2394425147/astrodx>) into `SD:\switch\astrodx220\`, and place unpacked chart folders directly under `levels\`.
   - **Important (Chart Folder Names / Non-ASCII Paths)**: Stock Horizon OS (`prFILE2`) does **not** reliably handle non-ASCII (CJK) directory names without an Atmosphere FS UTF-8 patch. On unpatched consoles, **use ASCII-only folder names** under `levels\` (e.g. `levels\001\`, `levels\song_a\`) with `maidata.txt` & `track.*` directly inside — in-game CJK song titles still display normally from `maidata.txt`. Otherwise non-ASCII folders or in-game `.adx`/`.zip` imports with CJK names may vanish / fail installation, leaving only the two built-in charts.
2. Always launch via **Title Override** (hold `R` on a game) or a **desktop NSP forwarder** — do **not** launch in Album Applet mode.
3. **Memory note**: Like other `.nro` Unity loaders (`system_resource=0 MB`), GPU/display resources share the system `SystemUnsafe` pool. If heavy background sysmodules leave almost no headroom, opening Album (`hbmenu` / Sphaira) while AstroDX is suspended may lock up the compositor — disable unused sysmodules or close AstroDX (`X`) before opening Album homebrew.
4. Build with devkitPro `devkitA64 r23` + **`libnx 4.5.0`** (do not upgrade to 4.12) + `switch-mesa 20.1.0` + `SDL2 2.28.5` + `Switch FFmpeg 7.1` + Python 3 via `.\build.ps1`.

## Credits & Development

- Original game project: **AstroDX** by Reflektone — <https://github.com/2394425147/astrodx>
- Built upon the open-source Nintendo Switch / Android `.so` loader ecosystem (MIT-licensed; see [LICENSE.ref](LICENSE.ref)).
- Developed collaboratively with **DeepSeek V4.1 Flash** and **Gemini 4 Neon**.

## Disclaimer

Unofficial community homebrew project, not affiliated with or endorsed by Reflektone ([2394425147/astrodx](https://github.com/2394425147/astrodx)). Permanently free and strictly non-commercial. No game binaries, assets, or copyrighted charts are included. Use at your own risk; contact the maintainer for removal if any rightsholder has concerns.

# MHGURecomp HarmonyOS 适配进展与真机验证基线

本目录存放 `MHGURecomp` 面向 **HarmonyOS 7.0（API 26，ARM64）** 的平台探针（[`probe/`](probe/)）、第三方静态库交叉编译与运行时符号/链接校验脚本（[`deps/`](deps/)）、主应用 HAP 工程骨架（[`app/`](app/)），以及已验证的真机能力基线。

> **当前范围说明**：
> - 本仓库包含最小 `__OHOS__` 运行时适配层、主应用 HAP 工程骨架及真机探针，**不包含任何游戏本体数据、DevEco 本地签名文件或密钥材料**。
> - 使用者需自行通过 **DevEco Studio** 生成本地调试签名，并自行提供合法转储的游戏数据。

---

## 1. 真机验证环境

- **设备**：HUAWEI MatePad Pro Max（`GEM-W00`）
- **SoC / GPU**：Kirin T93 Pro / Maleoon 935（驱动版本 `B312`，Vulkan `1.3.309`）
- **系统版本**：HarmonyOS 7.0（API 26，AArch64）
- **SDL3 基线**：[`c23c137`](https://github.com/libsdl-org/SDL/commit/c23c137bd26ce065db923d22d9d3712103fc5c77)（官方 `openharmony` 后端）

---

## 2. 已验证的硬件与系统能力基线（Rounds 1–15）

### 2.1 SDL3 + Vulkan 渲染、在机着色器编译与前后台恢复（Rounds 1–6, 11–12）
- SDL3 `openharmony` 后端可正常拉起 `XComponent` 原生窗口并创建 Vulkan Swapchain（实测分辨率 `3000×2000`）。
- **在机 `shaderc` + Vulkan 着色器模块（Round 11）**：`GEM-W00` 真机实测 `shaderc_combined` 离线/在机编译 GLSL -> SPIR-V（Vulkan `1.1` / `1.2` 的 `vert` / `frag` / `comp`）并创建 `VkShaderModule`，**`6` 项全部通过、`1` 项非法 GLSL 正确拒绝**。
- **Vulkan 三角形渲染与前后台恢复（Round 12）**：在 `GEM-W00` 上完成首个 Vulkan 彩色三角形渲染提交，并在切后台/切前台恢复后自动重建 Swapchain 与管线（`generation` 递增、颜色切换与画面恢复均正常），无黑屏或崩溃。
- 通过 `SDL_AddEventWatch` 监听 `SDL_EVENT_WILL_ENTER_BACKGROUND` / `SDL_EVENT_DID_ENTER_FOREGROUND` 完成前后台生命周期联动。

### 2.2 4 GiB 固定虚拟地址空间与内存写保护（N64 / Recomp 内存模型）
- **虚拟地址空间**：进程处于 **39-bit VA** 环境（`64 GiB / 0x1000000000` 探测可用，`1 TiB` 返回 `EINVAL`），可稳定保留连续 **4 GiB** 固定地址空间。
- **信号处理器保留**：通过 `__attribute__((constructor(101)))` 注册的 `SIGSEGV` / `SIGBUS` 处理器在 ArkUI/HarmonyOS 运行时初始化后仍保持完整，未被系统覆盖。
- **信号栈与故障译码**：配合 **256 KiB** `sigaltstack`，可在信号上下文中读取 AArch64 `ESR_MAGIC` 的 `WnR`（写/读）标志位。
- **按需提交与写追踪**：
  - `64 KiB` 粒度的 `PROT_NONE` -> `PROT_READ | PROT_WRITE` 懒提交（lazy-commit）验证通过。
  - `userfaultfd` 系统调用返回 `ENOSYS`，因此 HarmonyOS 平台采用 **`16 KiB` `mprotect` 写保护追踪路径**。

### 2.3 Maleoon 935 Vulkan 1.2 能力矩阵与 `b9af54e` 同步（Round 7）
- **Instance / Device 创建**：`vkCreateInstance_v12` 与 `vkCreateDevice_v12` 均成功。
- **已支持特性与扩展**：
  - `timelineSemaphore = 1`、`scalarBlockLayout = 1`、`ASTC_LDR = 1`
  - 原生深度模板格式：`D24S8`、`D32S8`
  - `robustness2 = 1`、`vertexAttributeDivisor = 1`、`hdr_metadata = 1`
- **不支持特性与兜底**：
  - `shaderInt64 = 0` → 已同步上游 `b9af54e` 32-bit 着色器回退路径
  - `BC = 0`（`textureCompressionBC`）→ 需 CPU 解码兜底（或转码为 ASTC/RGBA8）
  - `dualSrcBlend = 0`、`logicOp = 0`、`customBorderColor = 0`、`shaderStencilExport = 0`

### 2.4 音频、手柄与文件路径
- **手柄**：`SDL_INIT_GAMEPAD` 初始化成功（`ok=1`，无外设连接时计数 `0/0`）。
- **音频**：`SDL_INIT_AUDIO` 使用 `OHAudio` 后端可正常打开并排空音频流（`drained=1`）；前后台切换时暂停/恢复音频流耗时约 **`0.01 ms`**，非阻塞。
- **文件系统路径**：
  - `SDL_GetPrefPath("io.github.bailunuankong.mhgurecomp", "vkprobe")` 返回可读写应用沙箱目录，实测读写及删除均通过。
  - `SDL_GetBasePath()` 返回 `assets://`（只读应用资源路径）。

### 2.5 第三方依赖交叉编译与全量运行时静态链接试跑（Rounds 8–10, 13–15）
- **第三方静态库（Rounds 8–10）**：通过 [`harmonyos/deps/`](deps/) 完成 `zstd 1.5.7`、`FFmpeg 9.0.2`（MP4 / H.264 / AAC 子集）和 `shaderc 2026.4` 的 OHOS ARM64 静态库交叉编译，并通过 `--no-undefined` 链接校验。
- **运行时编译与符号审计（Rounds 13–14）**：完成 **`130`** 个上游运行时翻译单元的 OHOS AArch64 编译（`ET_REL`），并对 **`3,060`** 个未定义符号完成分类审计，**`0` 个意外缺失**。
- **全量静态链接闭环试跑（Round 15）**：`130` 个运行时 `.o` + `28` 个内置第三方/辅助 `.o`（`imgui_cimgui`: 7、`enet`: 8、`fsr_vulkan`: 11、`sgsr2`: 1、`updater_sha256`: 1，共 `158` 个 ELF64 AArch64 `ET_REL`，`0` 编译警告）与 `zstd` / `FFmpeg` / `shaderc`、`libSDL3.so` 成功通过 `-Wl,--no-undefined` 链接，产出 **`26.87 MB`** 的纯 AArch64 `ET_DYN` 共享库，仅依赖 **4 个** `DT_NEEDED`：`libSDL3.so`、`libc.so`、`libvulkan.so`、`libz.so`（无 `libc++_shared.so`）。

### 2.6 主应用 HAP 工程骨架与无游戏数据真机冷启动验证（Rounds 16B–19）
- **最小 `__OHOS__` 运行时适配层**：完成 `runtime/` 下平台入口、配置存储、游戏资源定位、`OHAudio` 生命周期、Vulkan 回退、UI/文本输入与退出码处理等 HarmonyOS 适配改动。
- **主应用 HAP 工程（[`harmonyos/app/`](app/)）**：搭建 ArkTS `EntryAbility` + SDL3 `XComponent` + `libmain.so`（CMake）主工程骨架，并配套 `verify_hap.py` 校验包内清单、`rawfile` 资源、`DT_NEEDED` 与动态导出符号（`SDL_main` 导出、`main` 隐藏）。
- **优雅退出桥接（NAPI `terminateSelf()`）**：通过 `ohos_exit_bridge.c` 与 `EntryAbility.ets` 在主线程退出时调用 `UIAbilityContext.terminateSelf()`，避免 `appspawn` 进程内直接 `exit()` 触发 `SIGABRT`。
- **`rawfile`（`assets://`）资源加载**：支持从应用只读 `rawfile` 目录加载 `pipelines.list`、`mhgurecomp-cjk.otf` 与许可文本。
- **`GEM-W00` HarmonyOS 7.0.0 真机冷启动验证（无游戏数据）**：在未放入游戏数据的情况下完成真机安装与冷启动验证，确认可正常拉起并进入缺失游戏数据后的优雅退出流程，无崩溃、无退出 `SIGABRT`。

---

## 3. 构建与复现指南

### 3.1 环境准备
1. 安装 **DevEco Studio**（包含 HarmonyOS API 26 SDK、JBR、Node、OHPM、Hvigor）。
2. 设置环境变量 `DEVECO_STUDIO_HOME` 指向 DevEco Studio 安装目录（或为 `deps/*.py` 设置 `DEVECO_SDK_HOME` 指向 `<DevEco Studio>/sdk`）。
3. 本机需安装 `git`、`tar`、`curl`、`python` 以及 `hdc`（用于真机安装与日志抓取）；交叉编译 `FFmpeg` 另需 Git Bash 与 Visual Studio C++ Build Tools（主机 C11 检测）。

### 3.2 编译第三方依赖与校验运行时链接
在仓库根目录执行：

```powershell
# 1. 构建并校验 OHOS ARM64 静态库（输出至 harmonyos/build/ohos/arm64-v8a/）
python -I -B harmonyos/deps/build_zstd.py
python -I -B harmonyos/deps/build_ffmpeg.py
python -I -B harmonyos/deps/build_shaderc.py

# 2. 编译探针 HAP（需先完成 shaderc 构建以供 probe 链接）
pwsh -File harmonyos/probe/build.ps1
# 或显式指定 DevEco Studio 路径：
pwsh -File harmonyos/probe/build.ps1 -DevEco "<DevEco Studio 安装路径>"

# 3. 校验运行时单元、符号表与 --no-undefined 全量链接
python -I -B harmonyos/deps/check_runtime.py
python -I -B harmonyos/deps/check_runtime_symbols.py
python -I -B harmonyos/deps/check_runtime_link.py

# 4. 编译主应用 HAP 骨架（需先准备 harmonyos/.cache/SDL 与上述静态库）
pwsh -File harmonyos/app/build.ps1
```

### 3.3 真机签名与安装
1. 使用 **DevEco Studio** 打开 `harmonyos/probe/` 或 `harmonyos/app/` 目录，通过 IDE 的 **自动签名（Automatically generate signature）** 生成本地调试签名并编译已签名 HAP（`.sign/` 与 `build-profile.json5` 均被 `.gitignore` 忽略，请勿提交）。
2. 安装并抓取日志后，可使用校验脚本验证 `shaderc` 与三角形前后台恢复输出：

```powershell
hdc install harmonyos\probe\entry\build\default\outputs\default\entry-default-signed.hap
hdc shell hilog -x -T VkProbe > vkprobe.log
python -B harmonyos/probe/verify_shaderc_log.py vkprobe.log
python -B harmonyos/probe/verify_triangle_log.py vkprobe.log
```

---

## 4. 开源许可说明

- `harmonyos/probe/` 内引用的 SDL3 源码遵循 zlib 许可，见 [`probe/SDL-LICENSE.txt`](probe/SDL-LICENSE.txt)。
- 本目录代码与文档仅供 HarmonyOS 平台兼容性验证与移植开发使用，不含任何受版权保护的游戏资产。

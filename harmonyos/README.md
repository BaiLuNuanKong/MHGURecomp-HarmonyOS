# MHGURecomp HarmonyOS 技术基线与构建参考

本文档为 `MHGURecomp` 面向 **HarmonyOS 7.0（API 26，ARM64）** 原生移植的技术能力基线与构建/校验脚本参考。项目总览、实机截图与五步快速上手请见根目录 [`README.md`](../README.md)。

本目录包含三大模块：
- [`probe/`](probe/)：HarmonyOS 真机能力探针 HAP 工程（Vulkan、在机 `shaderc`、虚拟地址与信号栈、前后台恢复）
- [`deps/`](deps/)：第三方静态库交叉编译脚本、运行时符号/链接审计脚本及离线 `libmhgugame.so` 重编译工具
- [`app/`](app/)：HarmonyOS 主应用 HAP 工程骨架与包体校验脚本

> **当前范围说明**
> - 本仓库仅包含最小 `__OHOS__` 运行时适配层、主应用 HAP 工程骨架、构建脚本与真机探针，**不包含任何游戏本体数据（ExeFS / RomFS / `libmhgugame.so`）、DevEco 本地签名文件或密钥材料**。
> - 使用者需自行通过 **DevEco Studio** 生成本地调试签名，并自行提供合法转储的 MHGU v1.4.0 游戏数据。

---

## 1. 真机验证环境

- **设备**：HUAWEI MatePad Pro Max（`GEM-W00`）
- **SoC / GPU**：Kirin T93 Pro / Maleoon 935（驱动版本 `B312`，Vulkan `1.3.309`）
- **系统版本**：HarmonyOS 7.0（API 26，AArch64）
- **SDL3 基线**：[`c23c137`](https://github.com/libsdl-org/SDL/commit/c23c137bd26ce065db923d22d9d3712103fc5c77)（官方 `openharmony` 后端）

---

## 2. 已验证的硬件与系统能力基线

### 2.1 SDL3 + Vulkan 渲染、在机着色器编译与前后台恢复
- SDL3 `openharmony` 后端可正常拉起 `XComponent` 原生窗口并创建 Vulkan Mailbox 交换链（实测分辨率 `3000×2000`）。
- **在机 `shaderc` + Vulkan 着色器模块**：`GEM-W00` 真机实测 `shaderc_combined` 在机编译 GLSL -> SPIR-V（Vulkan `1.1` / `1.2` 的 `vert` / `frag` / `comp`）并创建 `VkShaderModule`，**`6` 项全部通过、`1` 项非法 GLSL 正确拒绝**。
- **前后台生命周期恢复**：通过 `SDL_AddEventWatch` 监听 `SDL_EVENT_WILL_ENTER_BACKGROUND` / `SDL_EVENT_DID_ENTER_FOREGROUND`，切后台/切前台恢复后自动重建 Swapchain 与管线，无黑屏或崩溃。

### 2.2 4 GiB 固定虚拟地址空间与 16 KiB `mprotect` 写追踪
- **虚拟地址空间**：进程处于 **39-bit VA** 环境（`64 GiB / 0x1000000000` 探测可用，`1 TiB` 返回 `EINVAL`），可稳定保留连续 **4 GiB** 固定地址空间。
- **信号处理器保留**：通过 `__attribute__((constructor(101)))` 注册的 `SIGSEGV` / `SIGBUS` 处理器在 ArkUI/HarmonyOS 运行时初始化后仍保持完整，配合 **256 KiB** `sigaltstack` 可在信号上下文中读取 AArch64 `ESR_MAGIC` 的 `WnR` 标志位。
- **按需提交与写追踪**：`64 KiB` 粒度的 `PROT_NONE` -> `PROT_READ | PROT_WRITE` 懒提交验证通过；由于 `userfaultfd` 系统调用返回 `ENOSYS`，HarmonyOS 平台采用 **`16 KiB` `mprotect` 写保护追踪路径**。

### 2.3 Maleoon 935 Vulkan 1.2 能力矩阵与 `b9af54e` 同步
- **Instance / Device 创建**：`vkCreateInstance_v12` 与 `vkCreateDevice_v12` 均成功。
- **已支持特性与扩展**：`timelineSemaphore = 1`、`scalarBlockLayout = 1`、`ASTC_LDR = 1`、原生深度模板格式 `D24S8` / `D32S8`、`robustness2 = 1`、`vertexAttributeDivisor = 1`、`hdr_metadata = 1`。
- **不支持特性与兜底**：
  - `shaderInt64 = 0` → 已同步上游 `b9af54e` 32-bit 着色器自动回退路径
  - `BC = 0`（`textureCompressionBC`）→ CPU 解码兜底
  - `dualSrcBlend = 0`、`logicOp = 0`、`customBorderColor = 0`、`shaderStencilExport = 0`

### 2.4 音频、手柄与沙箱文件路径
- **手柄桥接**：新增 `runtime/platform/ohos_gamepad.h` / `ohos_gamepad.c`，通过鸿蒙 Game Controller Kit（`libohgame_controller.z.so`）监听实体手柄连接/断开及按键、摇杆、模拟扳机事件，并零入侵桥接至 SDL3 Virtual Gamepad；实测蓝牙 Xbox 无线协议手柄全按键、双摇杆、模拟扳机与 ImGui 菜单导航均正常工作。
- **音频**：`SDL_INIT_AUDIO` 使用 `OHAudio` 后端（`48 kHz` 立体声）可正常打开并排空音频流；前后台切换时暂停/恢复音频流耗时约 **`0.01 ms`**，非阻塞。
- **文件系统路径**：
  - `SDL_GetPrefPath("io.github.bailunuankong.mhgurecomp", ...)` 返回可读写应用沙箱目录（实测路径映射为 `files/mhgurecomp/`）。
  - `SDL_GetBasePath()` 返回 `assets://`（`rawfile` 只读应用资源路径）。

### 2.5 第三方依赖交叉编译与全量运行时静态链接
- **第三方静态库**：通过 [`deps/`](deps/) 完成 `zstd 1.5.7`、`FFmpeg 9.0.2`（MP4 / H.264 / AAC 子集）和 `shaderc 2026.4` 的 OHOS ARM64 静态库交叉编译，并通过 `--no-undefined` 链接校验。
- **运行时编译与符号审计**：完成 **`130`** 个上游运行时翻译单元的 OHOS AArch64 编译（`ET_REL`），并对 **`3,060`** 个未定义符号完成分类审计，**`0` 个意外缺失**。
- **全量静态链接闭环**：`130` 个运行时 `.o` + `28` 个内置第三方/辅助 `.o`（`imgui_cimgui`: 7、`enet`: 8、`fsr_vulkan`: 11、`sgsr2`: 1、`updater_sha256`: 1，共 `158` 个 ELF64 AArch64 `ET_REL`）与 `zstd` / `FFmpeg` / `shaderc`、`libSDL3.so` 成功通过 `-Wl,--no-undefined` 链接，产出 **`26.87 MB`** 的纯 AArch64 `ET_DYN` 共享库，仅依赖 **4 个** `DT_NEEDED`：`libSDL3.so`、`libc.so`、`libvulkan.so`、`libz.so`（无 `libc++_shared.so`）。

### 2.6 主应用 HAP 骨架与鸿蒙专项适配
- **主应用 HAP 工程（[`app/`](app/)）**：搭建 ArkTS `EntryAbility` + SDL3 `XComponent` + `libmain.so`（CMake）主工程骨架，并配套 [`app/verify_hap.py`](app/verify_hap.py) 校验包内清单、`rawfile` 资源、`DT_NEEDED` 与动态导出符号（`SDL_main` 导出、`main` 隐藏，以及可选的 `libmhgugame.so` ELF 校验）。
- **优雅退出桥接（NAPI `terminateSelf()`）**：通过 `ohos_exit_bridge.c` 与 `EntryAbility.ets` 在主线程退出时调用 `UIAbilityContext.terminateSelf()`，避免 `appspawn` 进程内直接 `exit()` 触发 `SIGABRT`。
- **`rawfile`（`assets://`）资源加载**：支持从应用只读 `rawfile` 目录加载 `pipelines.list`、`mhgurecomp-cjk.otf` 与许可文本。

### 2.7 离线重编译与实机首启里程碑
- **离线 AArch64 重编译打包工具链**：[`deps/build_gamelib_ohos.py`](deps/build_gamelib_ohos.py) 支持从用户自备合法 MHGU v1.4.0 ExeFS（`main` + `sdk`）调用 `tools/gen.py` 离线生成 C 代码（`100,784` 个函数 / `5,978,042` 条指令），并通过 OHOS Clang 15.0.4 交叉编译链接为 `libmhgugame.so`（校验 `DT_NEEDED` 与 `mhgugame_tables` / `mhgugame_cpu_needs` 导出）。
- **`VMA` OHOS 对齐分配修复**：`runtime/nvn/vulkan/vma.cpp` 在 OpenHarmony libc 下采用 `posix_memalign`，解决进入渲染管线阶段的内存分配异常。
- **实机全流程验证**：部署用户本地合法游戏数据后，`GEM-W00` 真机完成 **`5,582` 枚着色器编译（`0` 失败）**、**`1,004` 条预置管线全命中**、`48 kHz` OHAudio 音频播放、`3000×2000` Mailbox Swapchain 输出、FFmpeg 过场动画实播、简体中文 ImGui 设置悬浮窗，以及标题界面 → 贝鲁纳村 → 大剑狩猎跳狗龙王实机战斗（实机截图见 [`docs/screenshots/`](docs/screenshots/)）。

---

## 3. 构建、校验与调试脚本参考

### 3.1 环境准备
1. 安装 **DevEco Studio**（包含 HarmonyOS API 26 SDK、JBR、Node、OHPM、Hvigor）。
2. 设置环境变量 `DEVECO_STUDIO_HOME` 指向 DevEco Studio 安装目录（或为 `deps/*.py` 设置 `DEVECO_SDK_HOME` 指向 `<DevEco Studio>/sdk`）。
3. 本机需安装 `git`、`tar`、`curl`、`python`（含 `lz4`）以及 `hdc`（用于真机安装与日志抓取）；交叉编译 `FFmpeg` 另需 Git Bash 与 Visual Studio C++ Build Tools（主机 C11 检测）。

### 3.2 第三方依赖构建与运行时链接审计
在仓库根目录执行：

```powershell
# 1. 构建并校验 OHOS ARM64 静态库（输出至 harmonyos/build/ohos/arm64-v8a/）
python -I -B harmonyos/deps/build_zstd.py
python -I -B harmonyos/deps/build_ffmpeg.py
python -I -B harmonyos/deps/build_shaderc.py

# 2. 校验运行时单元、符号表与 --no-undefined 全量链接
python -I -B harmonyos/deps/check_runtime.py
python -I -B harmonyos/deps/check_runtime_symbols.py
python -I -B harmonyos/deps/check_runtime_link.py
```

### 3.3 主应用 HAP 构建与离线重编译
1. 使用 **DevEco Studio** 打开 `harmonyos/app/`，通过 IDE 的 **自动签名（Automatically generate signature）** 生成本地调试签名并完成首编（`.sign/` 与 `build-profile.json5` 均已加入 `.gitignore`，请勿提交）。
2. 使用自备合法转储的 MHGU v1.4.0 ExeFS 离线编译 `libmhgugame.so` 并打包校验 HAP：

```powershell
# 生成并安装 libmhgugame.so 至 app/entry/libs/arm64-v8a/
python -I -B harmonyos/deps/build_gamelib_ohos.py --exefs-dir "<MHGU_EXEFS_DIR>" --install-to-app

# 打包主应用 HAP（支持 -DevEco "<路径>" 显式指定 DevEco Studio）
pwsh -File harmonyos/app/build.ps1

# 校验 HAP 内清单、rawfile、DT_NEEDED 与导出符号
python -I -B harmonyos/app/verify_hap.py
```

### 3.4 探针 HAP 构建与 `hdc` 日志校验
若需单独验证真机 Vulkan / `shaderc` / 前后台恢复基线，可构建并运行探针 HAP（需先完成 `shaderc` 构建）：

```powershell
pwsh -File harmonyos/probe/build.ps1
# 经 DevEco Studio 生成本地调试签名后安装并抓取日志：
hdc install harmonyos\probe\entry\build\default\outputs\default\entry-default-signed.hap
hdc shell hilog -x -T VkProbe > vkprobe.log
python -B harmonyos/probe/verify_shaderc_log.py vkprobe.log
python -B harmonyos/probe/verify_triangle_log.py vkprobe.log
```

---

## 4. 开源许可说明

- 项目整体许可请参阅根目录 [`LICENSE`](../LICENSE) 与 [`THIRD_PARTY_NOTICES`](../THIRD_PARTY_NOTICES)。
- `harmonyos/probe/` 内引用的 SDL3 源码遵循 zlib 许可，见 [`probe/SDL-LICENSE.txt`](probe/SDL-LICENSE.txt)。
- 本目录代码与文档仅供 HarmonyOS 平台兼容性验证与移植开发使用，不含任何受版权保护的游戏资产。

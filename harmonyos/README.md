# MHGURecomp HarmonyOS 适配进展与真机验证基线

本目录存放 `MHGURecomp` 面向 **HarmonyOS 7.0（API 26，ARM64）** 的前期平台探针（[`probe/`](probe/)）与已验证的真机能力基线。

> **当前范围说明**：本阶段仅包含独立探针工程 `harmonyos/probe/`，用于验证 SDL3、Vulkan、固定 4 GiB 虚拟地址空间、信号处理及音频/手柄/存储路径；上游游戏主干源码目前保持未改动，且本目录不包含任何游戏本体资源或密钥签名文件。

---

## 1. 真机验证环境

- **设备**：HUAWEI MatePad Pro Max（`GEM-W00`）
- **SoC / GPU**：Kirin T93 Pro / Maleoon 935（驱动版本 `B312`，Vulkan `1.3.309`）
- **系统版本**：HarmonyOS 7.0（API 26，AArch64）
- **SDL3 基线**：[`c23c137`](https://github.com/libsdl-org/SDL/commit/c23c137bd26ce065db923d22d9d3712103fc5c77)（官方 `openharmony` 后端）

---

## 2. 已验证的硬件与系统能力基线

### 2.1 SDL3 + Vulkan 渲染与前后台恢复
- SDL3 `openharmony` 后端可正常拉起 `XComponent` 原生窗口并创建 Vulkan Swapchain（实测分辨率 `3000×2000`）。
- 通过 `SDL_AddEventWatch` 监听 `SDL_EVENT_WILL_ENTER_BACKGROUND` / `SDL_EVENT_DID_ENTER_FOREGROUND`，可在同进程内完成前后台切换后的 Swapchain 重建与画面恢复，无黑屏或崩溃。

### 2.2 4 GiB 固定虚拟地址空间与内存写保护（N64 / Recomp 内存模型）
- **虚拟地址空间**：进程处于 **39-bit VA** 环境（`64 GiB / 0x1000000000` 探测可用，`1 TiB` 返回 `EINVAL`），可稳定保留连续 **4 GiB** 固定地址空间。
- **信号处理器保留**：通过 `__attribute__((constructor(101)))` 注册的 `SIGSEGV` / `SIGBUS` 处理器在 ArkUI/HarmonyOS 运行时初始化后仍保持完整，未被系统覆盖。
- **信号栈与故障译码**：配合 **256 KiB** `sigaltstack`，可在信号上下文中读取 AArch64 `ESR_MAGIC` 的 `WnR`（写/读）标志位。
- **按需提交与写追踪**：
  - `64 KiB` 粒度的 `PROT_NONE` -> `PROT_READ | PROT_WRITE` 懒提交（lazy-commit）验证通过。
  - `userfaultfd` 系统调用返回 `ENOSYS`，因此 HarmonyOS 平台采用 **`16 KiB` `mprotect` 写保护追踪路径**。

### 2.3 Maleoon 935 Vulkan 1.2 能力矩阵
- **Instance / Device 创建**：`vkCreateInstance_v12` 与 `vkCreateDevice_v12` 均成功。
- **已支持特性与扩展**：
  - `timelineSemaphore = 1`
  - `scalarBlockLayout = 1`
  - `ASTC_LDR = 1`（纹理压缩）
  - 原生深度模板格式：`D24S8`、`D32S8`
  - `robustness2 = 1`
  - `vertexAttributeDivisor = 1`
  - `hdr_metadata = 1`
- **不支持特性（需在适配层兜底）**：
  - `shaderInt64 = 0` → 需使用 32-bit 着色器路径
  - `BC = 0`（`textureCompressionBC`）→ 需 CPU 解码兜底（或转码为 ASTC/RGBA8）
  - `dualSrcBlend = 0`
  - `logicOp = 0`
  - `customBorderColor = 0`
  - `shaderStencilExport = 0`

### 2.4 音频、手柄与文件路径
- **手柄**：`SDL_INIT_GAMEPAD` 初始化成功（`ok=1`，无外设连接时计数 `0/0`）。
- **音频**：`SDL_INIT_AUDIO` 使用 `OHAudio` 后端可正常打开并排空音频流（`drained=1`）；前后台切换时暂停/恢复音频流耗时约 **`0.01 ms`**，非阻塞。
- **文件系统路径**：
  - `SDL_GetPrefPath("io.github.bailunuankong.mhgurecomp", "vkprobe")` 返回可读写应用沙箱目录，实测读写及删除均通过。
  - `SDL_GetBasePath()` 返回 `assets://`（只读应用资源路径）。

---

## 3. 构建与本地真机验证

### 3.1 环境准备
1. 安装 **DevEco Studio**（包含 HarmonyOS API 26 SDK、JBR、Node、OHPM、Hvigor）。
2. 设置环境变量 `DEVECO_STUDIO_HOME` 指向 DevEco Studio 安装目录，或在运行构建脚本时通过 `-DevEco` 参数传入。
3. 本机需安装 `git`、`tar`、`python`（用于 `verify_hap.py`）以及 `hdc`（用于真机安装与日志抓取）。

### 3.2 编译无签名 HAP 并校验产物
在 `harmonyos/probe/` 目录下执行：

```powershell
pwsh -File .\build.ps1
# 或显式指定 DevEco Studio 路径：
pwsh -File .\build.ps1 -DevEco "<DevEco Studio 安装路径>"
```

脚本会自动：
1. 若缺少 `build-profile.json5`，从 `build-profile.template.json5` 复制生成（该文件已被 `.gitignore` 忽略，请勿提交含本地签名的配置）。
2. 将 SDL3（`c23c137`）最小源码子集拉取并解压至 `harmonyos/probe/.cache/SDL`。
3. 调用 `hvigorw.bat` 编译 `entry-default-unsigned.hap`。
4. 运行 `python -B verify_hap.py` 校验 HAP 内 `module.json`（`bundleName`、无额外权限）及 `libs/arm64-v8a/libSDL3.so`、`libmain.so` 的 ELF64 AArch64 头。

### 3.3 本地自动签名与真机运行
1. 使用 **DevEco Studio** 打开 `harmonyos/probe/` 目录，通过 IDE 的 **自动签名（Automatically generate signature）** 生成本地调试签名并编译已签名 HAP（签名文件与 `build-profile.json5` 均不纳入版本库）。
2. 安装并查看探针日志：

```powershell
hdc install entry\build\default\outputs\default\entry-default-signed.hap
hdc shell hilog -x -T VkProbe
```

---

## 4. 开源许可说明

- `harmonyos/probe/` 内引用的 SDL3 源码遵循 zlib 许可，见 [`probe/SDL-LICENSE.txt`](probe/SDL-LICENSE.txt)。
- 本目录代码与文档仅供 HarmonyOS 平台兼容性验证与移植开发使用，不含任何受版权保护的游戏资产。

# MHGURecomp-HarmonyOS

《怪物猎人 XX / Generations Ultimate》（MHGU）**纯血 HarmonyOS（7.0+）静态重编译原生移植项目**，基于上游 [MHGURecomp](https://github.com/morerokk/MHGURecomp) 构建。

项目通过静态重编译将 Nintendo Switch 版 MHGU v1.4.0 的 32 位 ARM 游戏代码离线翻译为 C 代码，并由 OHOS Clang 编译为原生 AArch64 共享库（`libmhgugame.so`），在 HarmonyOS 原生运行时上结合 SDL3（`openharmony` 后端）、Vulkan、OHAudio 与 Game Controller Kit 直接运行——**无容器、无虚拟机、无安卓兼容层**。

> **免责声明与内容范围**
> 本仓库仅提供开源运行时、离线重编译工具链与鸿蒙适配工程，**绝不包含任何游戏 ROM、游戏资产（ExeFS / RomFS）、密钥、`libmhgugame.so` 或签名证书**。请仅使用本人合法拥有的正版 Switch 游戏备份进行构建与体验。

---

## 实机运行截图展示

以下截图均采集自 **HUAWEI MatePad Pro Max（HarmonyOS 7.0+ / Kirin T93 Pro / Maleoon 935）** 真机实跑画面：

| 标题画面 | 简体中文设置面板 |
| :---: | :---: |
| ![标题画面](harmonyos/docs/screenshots/01-title-screen.jpg) | ![简体中文设置面板](harmonyos/docs/screenshots/02-settings-overlay-zh.jpg) |

| 贝鲁纳村全景 | 贝鲁纳村角色 | 大剑狩猎跳狗龙王 |
| :---: | :---: | :---: |
| ![贝鲁纳村全景](harmonyos/docs/screenshots/03-bherna-village.jpg) | ![贝鲁纳村角色](harmonyos/docs/screenshots/04-bherna-village-hunter.jpg) | ![大剑狩猎跳狗龙王](harmonyos/docs/screenshots/05-hunt-great-maccao.jpg) |

---

## 当前进展与实机验证特性

| 模块 | 已验证能力与实现细节 |
| --- | --- |
| **原生运行环境** | HarmonyOS 7.0+ ARM64（实测 HUAWEI MatePad Pro Max / Kirin T93 Pro / Maleoon 935，Vulkan 1.3.309），纯血原生运行，无容器、无安卓兼容层 |
| **离线静态重编译** | 使用 `tools/gen.py` + `harmonyos/deps/build_gamelib_ohos.py` + OHOS Clang 15.0.4 将 Switch v1.4.0（`100,784` 个函数 / `5,978,042` 条指令）离线编译为原生 `libmhgugame.so` |
| **图形与着色器** | `3000×2000` Vulkan Mailbox 交换链、`1,004` 管线全命中、`5,582` 枚着色器 `0` 失败预热、`no shaderInt64` 32 位自动回退、VMA `posix_memalign` 适配 |
| **音频与过场动画** | `48 kHz` 立体声 OHAudio 原生输出，前后台切换非阻塞暂停/恢复；FFmpeg H.264/AAC 过场动画实播 |
| **手柄输入** | 鸿蒙 Game Controller Kit（`libohgame_controller.z.so`）→ SDL3 Virtual Gamepad 零入侵桥接，蓝牙 Xbox 无线协议手柄全按键、双摇杆、模拟扳机及 ImGui 菜单导航实测可用 |
| **鸿蒙专项适配** | 16 KiB `mprotect` 写追踪、NAPI `terminateSelf()` 零 `appspawn SIGABRT` 优雅退场、`rawfile`（`assets://`）资源直读、内置简体中文 UI |

### 后续计划（Roadmap）

- 实机性能剖析与 1080p 60 FPS 调优
- 触屏虚拟按键与 16:9 / 3:2 屏幕比例适配
- 无游戏数据启动时的中文引导界面

---

## 项目目录一览

- [`runtime/`](runtime/)：跨平台游戏运行时、NVN→Vulkan 图形转译、音频/输入/系统服务实现及 `__OHOS__` 平台适配层
- [`tools/`](tools/)：Switch ARMv7 静态重编译器（`gen.py` 等）与代码生成工具链
- [`harmonyos/app/`](harmonyos/app/)：HarmonyOS 主应用 HAP 工程（ArkTS `EntryAbility`、`XComponent` 挂载、NAPI 退出桥接、`build.ps1` 与 `verify_hap.py`）
- [`harmonyos/deps/`](harmonyos/deps/)：OHOS ARM64 第三方静态库构建脚本（`zstd`、`FFmpeg`、`shaderc`）、符号/链接审计与离线 `build_gamelib_ohos.py`
- [`harmonyos/probe/`](harmonyos/probe/)：HarmonyOS 真机能力探针 HAP 工程（Vulkan、`shaderc`、4 GiB 虚拟地址与信号栈、前后台恢复验证）
- [`harmonyos/docs/screenshots/`](harmonyos/docs/screenshots/)：HarmonyOS 真机实跑截图

---

## 快速构建与真机部署指南

### 前置条件

1. **开发环境**：[DevEco Studio](https://developer.huawei.com/consumer/cn/deveco-studio/)（含 HarmonyOS Native SDK API 26、Hvigor、OHPM 与 `hdc`）。
2. **脚本依赖**：Python 3.10+ 与 `lz4`（`pip install -r tools/requirements.txt`）；构建 `FFmpeg` 静态库时在 Windows 下还需 Git Bash 与 Visual Studio C++ Build Tools。
3. **自备正版游戏数据**：合法转储的 Switch 版《怪物猎人 XX / MHGU》v1.4.0 游戏文件：
   - `exefs/`：需包含 `main`（Build ID `FB08F1D20FD1204F`）与 `sdk`；
   - `romfs/`：本体与 v1.4.0 升级补丁合并后的完整资源目录。

### 五步快速构建与部署

1. **构建第三方静态库**（输出至 `harmonyos/build/ohos/arm64-v8a/`）：
   ```powershell
   python -I -B harmonyos/deps/build_zstd.py
   python -I -B harmonyos/deps/build_ffmpeg.py
   python -I -B harmonyos/deps/build_shaderc.py
   ```
2. **本地个人调试签名与首编基础 HAP**：
   使用 DevEco Studio 打开 [`harmonyos/app/`](harmonyos/app/)，通过 IDE 生成本地调试签名（Automatically generate signature）并完成一次基础构建（生成本机签名配置，相关签名文件已加入 `.gitignore`）。
3. **离线重编译生成 `libmhgugame.so`**：
   将自备的 v1.4.0 `exefs` 路径传入离线构建脚本并安装至 HAP 工程：
   ```powershell
   python -I -B harmonyos/deps/build_gamelib_ohos.py --exefs-dir "<MHGU_EXEFS_DIR>" --install-to-app
   ```
4. **打包并校验签名 HAP**：
   ```powershell
   pwsh -File harmonyos/app/build.ps1
   python -I -B harmonyos/app/verify_hap.py
   ```
5. **安装 HAP 并导入自备游戏数据**：
   通过 `hdc install` 安装生成的已签名 HAP，随后将自备的 `data/exefs` 与 `data/romfs` 推送至应用调试沙盒的 `files/mhgurecomp/data/` 目录（`files/mhgurecomp/data/{exefs,romfs}`），连接手柄即可启动游玩。

> 完整的环境变量说明、运行时符号/链接校验命令、`probe` 探针验证及各阶段技术细节，请参阅 [`harmonyos/README.md`](harmonyos/README.md)。

---

## 免责声明、上游致谢与开源协议

- **合规声明**：本项目仅用于技术研究与跨平台原生运行时移植，**不提供、不分发、也不协助获取任何受版权保护的游戏文件、固件或密钥**。所有构建产物中的游戏逻辑均需由用户使用本人合法备份在本地离线重编译生成。
- **上游与社区致谢**：衷心感谢上游 [MHGURecomp](https://github.com/morerokk/MHGURecomp) 团队奠定的静态重编译与 NVN 运行时基础，以及 **SDL3**、**FFmpeg**、**shaderc**、**zstd**、**Vulkan Memory Allocator (VMA)**、**Dear ImGui / cimgui** 等开源项目与社区贡献者。
- **开源协议**：本项目遵循仓库根目录的 [`LICENSE`](LICENSE) 开源协议，第三方组件许可说明请参阅 [`THIRD_PARTY_NOTICES`](THIRD_PARTY_NOTICES)。

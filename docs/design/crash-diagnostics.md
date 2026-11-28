# 崩溃防护与诊断（问题 1：软件启动不久后崩溃）

> 任务：T4 / task-8（分支 `feat/crash-guard`）。实现：`src/infrastructure/crashdiagnostics.{h,cpp}`、
> `main.cpp` 启动集成、`tests/test_crash_diagnostics.cpp`。
>
> 结论先说：2026-11-28 的启动崩溃**不是本软件缺陷**，而是第三方游戏叠加层
> **GamePP（游戏加加）的全局注入组件 GPP64.dll 在本软件进程内访问违例**
> （`0xC0000005`）。软件无法阻止第三方 DLL 在自身进程内崩溃，本任务提供
> 「检测 + 提示 + 崩溃日志 + 处置路径」，与显卡驱动看门狗
> （`docs/design/gpu-watchdog.md`）互补：看门狗保整机，本模块保单个进程可诊断。

## 0. 运行前提（强制）

> **使用本软件前，必须完全退出 GamePP（游戏加加），包括其注入平台
> `GPPPlatform.exe`。GamePP 运行期间本软件会崩溃（启动后约 2–3 秒出现
> `0xC0000005`），本软件不支持与 GamePP 共存。**

依据（详见 §1）：

- 2026-11-28 WER Application Error 1000：faulting module = `GPP64.dll`
  （GamePP SDK，版本 3.7.63.725），异常 `0xC0000005`，偏移 `0x9e9c6`；
- 只结束 `GPPPlatform.exe`、保留 GamePP 主程序时，本软件可存活 12s+；
- **追溯注入**：先启动本软件、再启动 `GPPPlatform.exe`，已运行的本软件会在
  ~3 秒内被注入并崩溃——不能靠"先开本软件"规避。

关闭步骤（用户指引）：

1. 退出 GamePP 主程序：托盘/任务栏图标右键 → 退出（或任务管理器结束
   `GamePP.exe`）；
2. 打开任务管理器 → 详细信息，确认没有 `GPPPlatform.exe` / `GamePP.exe`
   残留（有则结束进程）；
3. 若 GamePP 自动重启：在「任务计划程序」中禁用 GamePP 的登录自启任务
   `GamePlusPlus`（本机实测：`GamePP.exe /start`，登录时触发），并关闭
   GamePP 设置中的开机自启；
4. 确认无残留后**再启动本软件**。

> 若未关闭 GamePP：表现为启动后约 2–3 秒进程崩溃（`0xC0000005`，崩溃模块
> `GPP64.dll`）；本软件会在启动时检测到 GamePP 并给出非模态强制提示，
> 崩溃后 `logs/crash-*.log` 会记录注入模块与崩溃时刻的 GPP 进程快照。

## 1. 现场证据（本机取证）

### 1.1 Windows 事件日志（Application / WER）

2026-11-28 18:08 与 18:22 两次从 Qt Creator 启动
`build/Qt6_Release/real-esrguisoft.exe`，启动后约 2s 崩溃。Application Error
（事件 ID 1000）原文要点：

| 字段 | 值 |
| --- | --- |
| 出错应用程序 | `real-esrguisoft.exe`（版本 0.0.0.0，时间戳 0x6b0aab63 / 0x6b0aa812） |
| 出错模块 | `GPP64.dll`，版本 **3.7.63.725**，时间戳 `0x6a64435e` |
| 异常代码 | `0xc0000005`（访问冲突） |
| 错误偏移 | `0x000000000009e9c6`（两次一致） |
| Faulting 模块路径 | `C:\Users\yxl\AppData\Local\GamePPSdk\1.2.1618.725\GPP64.dll` |
| 进程 ID / 启动时间 | 18:08: 0xBEC；18:22: 0x4350 |

同一时刻还出现一条 `faulting module = ntdll.dll`、偏移 `0x1a12d/0x1a0b5` 的
1000 事件——发生在主崩溃之后，属于异常处理/终止路径的二次故障，不是根因。

WER 报告（1001 / APPCRASH）的 `Report.wer` 模块列表确认崩溃进程**已加载**
`...\GamePPSdk\1.2.1618.725\GPP64.dll`；同时加载了 `d3d11.dll` / `dxgi.dll`
（Qt Multimedia 预览相关）——**疑似 GPP SDK 针对 D3D11 进程注入 overlay**
（本软件启动后的预览/媒体初始化会创建 D3D11 设备，给注入提供了时机）。

### 1.2 本软件日志（时间线）

`build/Qt6_Release/logs/real-esrguisoft.log`：

```
2026-11-28 18:22:27.625|INFO|...|language_manager.cpp:230|[LanguageManager] initialized...
2026-11-28 18:22:28.772|INFO|...|execommand.cpp:158|Found engine bin directory: .../bin
2026-11-28 18:22:28.775|INFO|...|appcontroller.cpp:64|Application initialized
（约 1.2s 后进程崩溃，日志无后续——崩溃发生在第三方 DLL 内，Qt 日志来不及写）
```

崩溃前后进程输出（Qt Creator 控制台，由 GPP64.dll 自身打印）出现
`fail CreateSemaphore[5]: ...GAMEPP-IPC-OVERLAY`、`fail CreateFileMapping[5]`
等错误——说明 GamePP 的 IPC/overlay 初始化失败后仍在进程内继续执行，
最终在 `GPP64.dll+0x9e9c6` 访问违例。这些行不会进入本软件日志文件（第三方
DLL 直接写 stderr/OutputDebugString），因此崩溃日志的「最近日志尾部」只能
覆盖本软件自身日志。

### 1.3 注入者与追溯注入实验（lead 现场实验）

> 以下为**技术背景**。产品决策（2026-11-28，用户确认）：**不考虑与 GamePP
> 共存**，用户指引一律要求"必须完全退出 GamePP"（见 §0 / §4）；管理员运行等
> 实验结果仅用于说明注入机制，不作为对用户的建议。

| 实验 | 结果 |
| --- | --- |
| GamePP 全部组件运行中启动本软件 | 约 **2–3s** 崩溃（`0xC0000005`，faulting module `GPP64.dll`） |
| **只结束 `GPPPlatform.exe`**、保留 GamePP 主程序 | 本软件**存活 12s+**（对照证明注入者是 GPPPlatform） |
| 先启动本软件（存活），再手动启动 `GPPPlatform.exe` | 已运行的本软件 **3s 内被注入并崩溃** |
| 以管理员身份运行本软件（技术实验） | 若 GamePP 未提权，其注入成功率可能下降；**不构成用户方案** |

注入者路径：`C:\Users\yxl\AppData\Local\GamePPSdk\1.2.1618.725\GPPPlatform.exe`
（同目录还有 `InjectHelper_x64.exe`、`GPPFeature_x64.exe`、`GPP32.dll`、
`GPP_VKLayer64.dll`、GameTracker/shade 等组件）。**追溯注入**意味着"先启动
本软件再开 GamePP"同样会崩，不能靠启动顺序规避；GamePP 的登录自启计划任务
为 `\GamePlusPlus`（本机实测：`"C:\Program Files (x86)\GamePP\GamePP.exe"
/start`，登录时触发，当前状态 Running）。

### 1.4 同机其它第三方 / 环境事实（只读扫描）

- `C:\Program Files\Netease\GameViewer`：网易 GameViewer（远程控制）已安装，
  `GameViewerService / GameViewerServer / GameViewerHealthd` 常驻。
- `C:\Program Files\VMware\VMware Workstation`：VMware 已安装且虚拟机在运行；
  `x64\mksSandbox.exe / mksSandbox-debug.exe` 属其图形沙箱（`mksSandbox*`
  若注入会出现在模块列表）。
- `C:\Windows\System32\nvspcap64.dll`（NVIDIA 叠加层）存在，但**未列入当前
  匹配表**（避免对常见 NVIDIA 环境误报；见 §9 后续可做）。
- 2026-11-28 同一天还发生 NVIDIA 驱动 TDR/挂死（`nvlddmkm 153`、`nvoglv64.dll`
  崩溃，详见 `docs/design/agent-verification-rules.md` 事故复盘）——与本崩溃是
  **两个独立问题**，看门狗文档与本文档互补。

## 2. 根因判定

1. `GPP64.dll` 由 GamePP 的 `GPPPlatform.exe` 注入到任意进程（含本软件），
   它是 32/64 位全局 hook + D3D11/Vulkan overlay 组件；
2. 本软件启动约 2s 时（媒体/预览初始化后）GPP64.dll 执行到 `+0x9e9c6`
   访问非法内存，`0xC0000005`；崩溃发生在第三方模块内，**本软件代码没有
   机会接管**（Windows 只能由进程级未处理异常过滤器做最后诊断）；
3. 因此交付目标不是"修复崩溃"，而是：**能提前提示用户、崩溃后能定位到
   注入模块、给出可操作处置路径**。

## 3. 设计

### 3.1 已知注入匹配表（`crashdiagnostics.cpp`）

| 类型 | 匹配模式（ASCII 小写，支持通配） | 产品 | 依据 |
| --- | --- | --- | --- |
| 模块 | `gpp64.dll` / `gpp32.dll` | GamePP | WER 实测 faulting module；SDK 目录扫描 |
| 模块 | `gpp_vklayer64.dll` | GamePP | GamePPSdk Vulkan 隐式层 |
| 模块 | `gametracker32.dll` / `gametracker64.dll` | GamePP | GamePPSdk Apps 目录 |
| 模块 | `gameviewer*` | GameViewer（网易远程） | `C:\Program Files\Netease\GameViewer` |
| 模块 | `mkssandbox*` | VMware（mksSandbox） | VMware Workstation `x64\mksSandbox*.exe` |
| 进程 | `gppplatform.exe` | GamePP | **注入者**（§1.3 实验） |
| 进程 | `gamepp.exe` / `gamepplauncher.exe` | GamePP | GamePP 主程序/启动器 |
| 进程 | `injecthelper*.exe` / `gppfeature*.exe` | GamePP | GamePPSdk 目录实测组件 |

匹配语义（纯函数 `module_name_matches_pattern`）：无通配 = 文件名全等；
末尾 `*` = 前缀；开头 `*` = 后缀；两端 `*` = 包含；大小写不敏感；只比较
文件名部分（接受 `\` 与 `/`）；仅由通配符组成的模式（`*`）不命中任何名字，
避免"永远告警"。

### 3.2 启动检测（`main.cpp`）

- 在 `main()` 早期（`QApplication`/版本号之后、单实例判定之前）调用
  `CrashDiagnostics::install_crash_handlers()`；重复调用幂等。
- 窗口 `show()` 后启动三轮检测（`0ms / 1000ms / 2500ms`）：
  1. `loaded_module_paths()`（Toolhelp32 模块快照）→ `detect_known_injections`；
  2. `running_process_names()`（Toolhelp32 进程快照）→ `detect_known_processes`；
  3. 命中即 `LOG_WARNING`（含完整强制文案），并且**只弹一次非模态提示**
     （`QMessageBox` 实例 + `setWindowModality(Qt::NonModal)` + `show()`；
     绝不用 `exec()`/静态模态框，不阻塞启动）；已告警过的模块/进程不重复刷。
- GamePP 命中时，提示标题为「运行前提未满足：请完全退出 GamePP（游戏加加）」，
  正文明确「本软件不支持与 GamePP 共存」+ 关闭步骤；非 GamePP 的第三方
  overlay 使用普通提示标题。
- 检测失败（快照失败/空列表）只影响检测本身，绝不阻断启动。

### 3.3 崩溃日志（未处理异常过滤器）

`install_crash_handlers()` 在 Windows 上安装：

- `SetUnhandledExceptionFilter` → 崩溃时写报告；
- `std::set_terminate` → 未捕获 C++ 异常时写报告后 `std::_Exit`。

崩溃处理函数遵守「不得抛异常 / 不得分配 Qt 对象 / 不得等待可能死锁的锁」
（只用 Win32 API + 栈/静态缓冲写 UTF-8 文件）；防重入用
`InterlockedCompareExchange` 守门。报告结构：

```
==================== real-esrguisoft 崩溃诊断报告 ====================
生成时间 / 触发原因 / 程序路径 / 进程 ID / 崩溃线程 ID
异常代码（含中文说明，如 0xC0000005 访问冲突）/ 异常地址 / 异常标志
访问类型（读/写/执行）+ 访问目标地址（访问冲突时）
崩溃模块：<模块全路径>（基址 0x…，偏移 0x…）   ← 与 WER 的模块+偏移对照
----- 崩溃时刻已知第三方注入者进程（Toolhelp32 进程快照）-----
  GPPPlatform.exe（PID 1234，产品：GamePP（游戏加加））
  命中已知注入者进程：1 个（共扫描 N 个进程）
  注意：实测 GPPPlatform.exe 会对已运行进程追溯注入（约 3s 内崩溃）…
----- 已加载模块清单（[已知注入] 为命中本机取证表的第三方 overlay）-----
  ...<每个模块全路径>，命中项追加 [已知注入：GamePP（游戏加加）]，
     崩溃模块追加 <-- 崩溃模块
  已加载模块总数：N（其中命中已知第三方注入：M）
  命中已知注入模块：gpp64.dll（GamePP（游戏加加）） / 或"无"
----- 最近日志尾部（logs/real-esrguisoft.log 末 8KB）-----
  <崩溃前已落盘的日志原文>
----- 处置提示 -----
==================== 报告结束 ====================
```

- 位置：**`<程序目录>/logs/crash-<yyyyMMdd-HHmmss>.log`**（与本软件 logger
  同目录：开发构建如 `build/Qt6_Release/logs/`，发布版为 exe 同目录 `logs/`；
  该文件在进程终止前 `CloseHandle`，崩溃后外部可直接读取）。
  若程序目录不可写（例如安装到 `Program Files` 且非管理员），自动回退到
  **`%LOCALAPPDATA%\RealESRGuiSoft\logs\crash-<时间戳>.log`**；报告内
  「崩溃日志：」一行会写明本次实际写入路径。
- 编码：UTF-8 带 BOM（Windows 记事本可直接打开中文）。
- 文件名格式由纯函数 `crash_log_file_name(QDateTime)` 生成，可单测。
- 读取日志尾部失败/被独占时写出明确的失败原因，报告其余部分仍可用。
- 已知限制：日志缓冲未刷出的最后几行可能缺失；WER 仍会为其自身记录生成
  dump（见 §9）。

## 4. 用户处置步骤（面向用户/客服）

> 背景：GamePP（游戏加加）的注入组件会让本软件启动后约 2–3s 崩溃
> （`0xC0000005`，崩溃模块 `GPP64.dll`）。**本软件不支持与 GamePP 共存**，
> 唯一正确的处置是：使用本软件前完全退出 GamePP（含 `GPPPlatform.exe`）。
> 另外**推荐安装显卡驱动看门狗**（`docs/design/gpu-watchdog.md`：
> `pwsh -File tools/install-gpu-watchdog.ps1`），它负责整机/驱动层面的自愈，
> 与 GamePP 处置互补（不替代"必须退出 GamePP"）。

1. **【必须】完全退出 GamePP（游戏加加），包括其注入平台 `GPPPlatform.exe`。**
   - 托盘/任务栏图标右键退出 GamePP 主程序（或任务管理器结束 `GamePP.exe`）；
   - 任务管理器「详细信息」确认没有 `GPPPlatform.exe` / `GamePP.exe` 残留，
     有则结束进程；
   - 若 GamePP 自动重启：在「任务计划程序」禁用其登录自启任务
     `GamePlusPlus`（本机实测指向 `GamePP.exe /start`），并关闭 GamePP 设置
     里的开机自启；
   - 确认无残留后重启本软件。
   ⚠ **不要试图"先开本软件、再开 GamePP"**：GPPPlatform.exe 会在约 3s 内对
   已运行的本软件追溯注入并导致崩溃。
2. **不要在生产使用中保留 GamePP 常驻/自启。**
   需要 GamePP 的功能时，先退出本软件；用完 GamePP 并完全退出后，再启动本软件。
3. **若启动后仍崩溃：先看诊断文件，再交给维护者。**
   - 查看 `<程序目录>/logs/crash-*.log`（或回退目录
     `%LOCALAPPDATA%\RealESRGuiSoft\logs\crash-*.log`）：其中记录了异常码、
     崩溃模块（如 `GPP64.dll`）、注入模块清单、崩溃时刻 GPP 相关进程快照与
     最近日志尾部；
   - 同时查看 Windows「事件查看器 → Windows 日志 → 应用程序」的
     Application Error 1000 / WER 1001（含 WER 的 `Report.wer` 更佳）；
   - 把以上 crash 日志 / WER 记录交给维护者反馈。
4. **GPU 驱动异常由常驻看门狗自动处理，无需人工干预。**
   本机已安装显卡驱动看门狗（SYSTEM 计划任务，v2 支持 `nvlddmkm 153` 前兆
   主动降载恢复），判断与自愈流程见 `docs/design/gpu-watchdog.md`；安装/状态：
   `pwsh -File tools/install-gpu-watchdog.ps1`、
   `pwsh -File tools/install-gpu-watchdog.ps1 -Action Status`。
   注意：看门狗处理的是**整机/驱动**问题，不能替代"必须退出 GamePP"。
5. **其它叠加层软件**：GameViewer（网易远程）、VMware（mksSandbox）等 overlay
   出现时同理——退出/暂停对应软件后再启动本软件。

## 5. 启动提示（GUI，lead 视觉验收口径）

- 触发条件：启动后 2.5s 内检测到已知注入模块或注入者进程（含验收钩子模拟）。
- 形式：**非模态**警告框（`show()`，不阻塞事件循环、主窗口可正常操作）。
  - GamePP 命中：标题「运行前提未满足：请完全退出 GamePP（游戏加加）」，
    正文含强制要求、关闭步骤与检测清单；
  - 非 GamePP 的第三方 overlay：标题「检测到第三方游戏叠加层/注入模块」，
    正文含检测清单与处置建议。
- 只弹一次；关闭后再启动才会再次提示。日志中无论是否弹框都会写一条
  `WARNING`（便于无 GUI 环境取证）。
- 抑制弹窗（自动化/截图用）：`RESR_CRASH_DIAG_NO_NOTICE=1`（日志仍写）。

## 6. 验收/复现钩子（仅验收用，正常启动完全不受影响）

| 环境变量 | 作用 |
| --- | --- |
| `RESR_CRASH_DIAG_SIMULATE_INJECTION=GPP64.dll;GameViewerHook.dll` | 把模拟模块并入检测输入（分号/逗号分隔），用于验证提示与日志 |
| `RESR_CRASH_DIAG_SIMULATE_PROCESS=GPPPlatform.exe` | 把模拟进程名并入检测输入，用于验证"注入者进程"提示路径 |
| `RESR_CRASH_DIAG_SIMULATE_CRASH=1` | 启动 2.5s 后 `RaiseException(0xC0000005)` 制造一次未处理异常，验证崩溃日志落盘（崩溃报告"触发原因"会标注"验收模拟"） |
| `RESR_CRASH_DIAG_NO_NOTICE=1` | 抑制非模态提示（日志照写），便于自动化验收 |

## 7. 测试覆盖（`tests/test_crash_diagnostics.cpp`，ctest `resr_crash_diagnostics_tests`）

- 匹配语义：大小写不敏感、路径/文件名、前缀/后缀/包含通配、`*` 不匹配一切、
  空模式不命中。
- `detect_known_injections`：Windows 路径/大小写/同名去重/未命中/空输入。
- `detect_known_processes`：GPPPlatform/GamePP 大小写、同名去重、无关进程未命中、
  产品名映射。
- `injection_guidance`：未命中为空；GamePP 命中必须包含强制口径
  （「强制要求」「必须完全退出」「GPPPlatform.exe」「不支持共存」「关闭步骤」
  「GamePlusPlus」），且不得出现「管理员」「更新或卸载」「建议退出」等弱化/
  可共存表述；进程检测路径同样强制；多产品聚合去重；未知模块兜底；反馈路径
  `crash-*.log`。
- `crash_log_file_name` 固定格式 `crash-yyyyMMdd-HHmmss.log`；非法时间返回空。
- `exception_code_description`：0xC0000005 / 0xC0000409 / 未知码兜底。
- 句柄安装幂等；`loaded_module_paths` 枚举本测试进程不崩溃、不误报系统 DLL。
- **端到端**：本测试进程用 env 令牌启动自身子进程，子进程安装句柄后制造
  `0xC0000005` 并崩溃；父进程校验新产生的 `logs/crash-*.log` 含异常码、
  崩溃模块、模块清单、注入检测摘要、进程快照、日志尾部与处置提示，校验后清理。
  （不启动软件本体/GUI/真实引擎，符合 `docs/design/agent-verification-rules.md`。）

## 8. lead 启动验收建议（软件本体只能由 lead 启动）

1. **提示出现**：`$env:RESR_CRASH_DIAG_SIMULATE_INJECTION='GPP64.dll'; $env:RESR_CRASH_DIAG_SIMULATE_PROCESS='GPPPlatform.exe'; .\build-win\real-esrguisoft.exe`
   → 期望：主窗口正常显示且可操作（非阻塞）+ 非模态警告框（标题
   「运行前提未满足：请完全退出 GamePP（游戏加加）」，含强制要求/关闭步骤）+
   `logs/real-esrguisoft.log` 出现 `WARNING ... 必须完全退出 GamePP` 与
   「启动注入检测」INFO。
2. **真实检测**：本机当前 GamePP / GPPPlatform 在运行时启动本软件 → 期望在
   崩溃前出现同一强制提示（若进程先崩，以崩溃日志为准）；完全退出 GamePP
   后启动 → 不应再出现该提示。
3. **崩溃日志**：`$env:RESR_CRASH_DIAG_SIMULATE_CRASH='1'; .\build-win\real-esrguisoft.exe`
   → 约 2.5s 后进程崩溃，`logs/crash-<时间戳>.log` 生成；检查含
   「异常代码：0xC0000005」「崩溃模块：」「已知第三方注入者进程」
   「已加载模块清单」「最近日志尾部」「处置提示」。
4. **真实崩溃复现（可选，风险自担）**：GamePP 全部组件在运行时启动本软件，
   崩溃后检查 `logs/crash-*.log` 的「命中已知注入模块」是否为
   `gpp64.dll（GamePP（游戏加加））`，并与 WER 的 faulting module 对照。

## 9. 已知限制与后续可做

**已知限制**

- 无法阻止第三方 DLL 在进程内访问违例；只能诊断与提示。
- 若注入者/第三方 DLL 在捕获 `SetUnhandledExceptionFilter` 之前崩溃，或
  栈溢出/堆损坏导致写盘失败，崩溃日志可能缺失（WER 记录仍在）。
- 日志尾部依赖 logger 已刷盘，崩溃前最后几行可能缺失。
- 崩溃报告不做符号化/堆栈回溯（只到模块+偏移），minidump 未实现。
- 进程检测表当前只覆盖 GamePP 注入者家族；GameViewer/VMware 只做模块检测。
- 未扫描"软件安装足迹"（GamePP 装了但未运行时不提示）。
- WER 仍会写自身 dump/事件；本报告是补充，不替代。

**后续可做**

1. `MiniDumpWriteDump`（`dbghelp`）在过滤器内落 minidump（需评估崩溃路径开销）。
2. 安装足迹预检（注册表/`%LOCALAPPDATA%\GamePPSdk` 路径扫描），启动前提示
   "检测到 GamePP 已安装"。
3. 一键打包诊断（crash 日志 + 最近日志 + WER 摘要）与用户可选上报。
4. 扩展匹配表（NVIDIA `nvspcap*`、RTSS `rtsshooks*`、Discord `discordhook*`、
   OBS `graphics-hook*` 等；需权衡误报）。
5. 与看门狗联动：`C:\ProgramData\RealESRGuiSoft\logs\gpu-watchdog-status.json`
   健康状态写入启动诊断摘要。

## 10. 关联文档

- `docs/design/gpu-watchdog.md`：显卡驱动常驻看门狗（整机自愈，与本模块互补）。
- `docs/design/agent-verification-rules.md`：2026-11-28 事故复盘与并行开发纪律
  （GamePP 注入、VMware mksSandbox、NVIDIA 挂死等环境事实）。
- `docs/design/windows-build-env.md`：真机环境与构建/测试方法。
- `docs/design/交接文档.md`：Windows 构建、日志目录、离屏截图钩子等约定。

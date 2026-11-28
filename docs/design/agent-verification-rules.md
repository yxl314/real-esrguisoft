# 并行开发与验证纪律（强制）

> 生效日期：2026-11-28。起因：2026-11-28 下午本机 NVIDIA 驱动/整机卡死事故复盘
> （详见文末「事故复盘摘要」）。本文件为**团队强制规则**，子 agent 任务书必须引用。

## 1. 职责边界

| 角色 | 允许 | 禁止 |
| --- | --- | --- |
| **子 agent** | 编译（`cmake --build`）、静态检查、单元/集成测试（`ctest` 默认集）、读代码、改代码、在自己 worktree 提交 | 启动**软件本体**（`real-esrguisoft.exe` / GUI / 截图钩子）、运行**真实 AI 引擎**（`realesrgan-ncnn-vulkan`、`rife-ncnn-vulkan`、`realcugan-ncnn-vulkan`、`waifu2x-ncnn-vulkan`、`realsr-ncnn-vulkan` 直接或经测试）、设置 `RESR_TEST_ENGINE=1`、运行 `resr_feature_verify` / `resr_pipeline_verify` 等真实素材/E2E 工具、批量 GPU 压测 |
| **主 agent（lead）** | 运行软件本体、GUI 截图/交互验收、真实引擎 E2E、双端验收、打包 | 在同一时刻并行运行多个真实引擎客户端 |

需要真实引擎验证时：子 agent 提交请求（说明要验证的行为 + 复现命令），
由主 agent **串行**执行并回传结论。子 agent 不得自行启动引擎。

## 2. 为什么（事故结论）

- 2026-11-28 13:16 起 `nvlddmkm 153`（本机 TDR 签名）刷屏直至硬复位；事后定位为
  **多个测试进程各自拉起 Vulkan 引擎**（3 个 worktree 的真实引擎用例并行 + 主 agent
  的 E2E），绕过了 `ExeRunner` 的「同一时刻最多一个引擎 + 500ms 冷却」设计前提——
  该 gate 是**进程内**静态状态，跨进程无效；而 `singleproc` 单例只保护 GUI，且按
  「程序目录锁文件」生效，开发副本天然互不排斥。
- 本机环境多因素放大：`TdrDelay=10` + 独显直连（一次 GPU 挂起无法自愈，整机卡死）、
  VMware `mksSandbox` 用 NVIDIA OpenGL（13:18:31 在 `nvoglv64.dll` 崩溃）、
  GamePP 注入（`GPP64.dll`，可导致软件本体启动即崩，见 18:08 事件）。
- 项目历史加固（`docs/design/交接文档.md` A-8 / task-34：视频帧 50 帧/批 + 批间
  500ms 冷却）只覆盖「单进程、串行」场景；并行开发方式必须靠本纪律约束。

## 3. 运行前自检（主 agent 用）

```powershell
# 1) GPU 健康：能正常返回说明驱动未挂
nvidia-smi --query-gpu=name,temperature.gpu --format=csv,noheader

# 2) 记录 nvlddmkm 153 基线（运行期间若新增 → 立即停止，硬复位后排查）
(Get-WinEvent -FilterHashtable @{LogName='System'; StartTime=[datetime]::Today} -ErrorAction SilentlyContinue |
  Where-Object { $_.ProviderName -eq 'nvlddmkm' -and $_.Id -eq 153 }).Count

# 3) 确认没有并发的引擎进程（应为空）
Get-Process realesrgan-ncnn-vulkan,rife-ncnn-vulkan,realcugan-ncnn-vulkan,waifu2x-ncnn-vulkan,realsr-ncnn-vulkan -ErrorAction SilentlyContinue
```

真实引擎 E2E **逐条串行**执行（禁止并行/后台堆叠），单条完成后检查：
`nvlddmkm 153` 计数是否新增、`Get-Process` 是否有残留引擎进程、`nvidia-smi` 是否仍响应。

## 5. 驱动挂死时的自愈（禁止干等人工重启）

GPU 挂死的典型征兆：`nvidia-smi` 超过 10s 无响应、`nvlddmkm 153` 开始刷屏、
引擎进程崩溃/卡死、文件访问与网络同时变慢。

**长期方案（必须安装一次）**：常驻看门狗（SYSTEM 计划任务，开机自启）——
挂死后 15s 二次确认，仍异常则自动结束残留引擎进程并重启 NVIDIA 显示设备：

```powershell
# 安装（需要管理员，弹 UAC）
pwsh -File tools/install-gpu-watchdog.ps1
# 查看状态（任务是否在跑、最近恢复结果、日志尾部）
pwsh -File tools/install-gpu-watchdog.ps1 -Action Status
```

设计与验证记录见 `docs/design/gpu-watchdog.md`。

**临时手动方案**（看门狗未安装/需现场排查时）：

```powershell
pwsh -File tools/gpu-recovery.ps1 -StatusOnly     # 只读检查
pwsh -File tools/gpu-recovery.ps1 -Elevate        # 立即恢复（可为 -Watch 长任务值班）
```

恢复失败（设备重启后 `nvidia-smi` 仍无响应）才建议人工重启整机。

## 6. Worktree 与提交纪律

- 一个任务一个 worktree/分支；文件写作用域见任务描述，禁止越界改他人文件。
- 分支完成后 `git rebase master`，再通知主 agent 验收；主 agent 负责合并与推送。
- 未经主 agent 明确同意：不 `git push`、不合并到 master、不改 `CMakeLists.txt`。
- 本机沙箱限制：引擎子进程只能写 `C:\Users\yxl\Desktop\code` 目录树内，若确需
  引擎写盘（仅主 agent 执行 E2E 时）必须把 `TEMP`/`TMP` 指向工作区内临时目录。


### 5.1 真实引擎 E2E 与看门狗联动（2026-11-28 事故后新增）

- 本机真实引擎负载会触发 `nvlddmkm 153` 风暴（两次硬复位前均出现），这是驱动恶化的前兆；
- 看门狗 v2.1 会在 90s 内 153 ≥ 12 条时**结束残留引擎进程降载**（探活正常时不立即重启
  显示设备；前兆持续 ≥10 分钟才升级恢复）：此时真实引擎 E2E 任务会失败，属**预期保护行为**；
- 因此真实引擎 E2E 必须：单条串行、开始前记录 153 基线、执行中观察
  `C:\ProgramData\RealESRGuiSoft\logs\gpu-watchdog.log`，若出现前兆/恢复记录立即停止后续用例并记录；
- 禁止在 E2E 期间再开 GUI 副本/测试进程并行拉引擎。


# 显卡驱动看门狗（常驻服务化守护）

> 目的：本机 NVIDIA 驱动挂死后不会自愈（`TdrDelay=10` + 独显直连），整机会逐渐卡死到
> 只能硬重启。看门狗在**挂死后 15 秒确认**，接管恢复 GPU 驱动，避免人工强制重启。
>
> 事故背景与并行开发纪律见 `docs/design/agent-verification-rules.md`。

## 1. 组成

| 文件 | 作用 |
| --- | --- |
| `tools/gpu-watchdog.ps1` | 常驻看门狗主程序：探活 → 15s 二次确认 → 恢复驱动 → 复验/退避重试 |
| `tools/install-gpu-watchdog.ps1` | 安装器：注册/卸载/状态查询；把看门狗注册为 **SYSTEM 计划任务**（开机自启、最高权限、异常自动重启，等价于系统服务） |
| `tools/gpu-recovery.ps1` | 手动恢复工具（同一套恢复动作，供人工排查时使用） |

## 2. 安装（一次即可，需要管理员）

```powershell
# 安装/更新（会弹 UAC，点“是”）
pwsh -File tools/install-gpu-watchdog.ps1

# 查看任务与看门狗状态（不需要管理员）
pwsh -File tools/install-gpu-watchdog.ps1 -Action Status

# 卸载
pwsh -File tools/install-gpu-watchdog.ps1 -Action Uninstall
```

安装内容（SYSTEM 可写路径，独立于用户会话）：

- 计划任务：`RealESRGuiSoft\GpuDriverWatchdog`
  - 运行身份 `SYSTEM`、`Highest`；触发 `AtStartup`；无执行时限；异常退出 1 分钟后自动重启；
  - 命令：`powershell.exe -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File
    C:\ProgramData\RealESRGuiSoft\watchdog\gpu-watchdog.ps1 -LogPath ...`
- 脚本副本：`C:\ProgramData\RealESRGuiSoft\watchdog\gpu-watchdog.ps1`
- 日志：`C:\ProgramData\RealESRGuiSoft\logs\gpu-watchdog.log`（>5MB 自动轮转）
- 状态：`C:\ProgramData\RealESRGuiSoft\logs\gpu-watchdog-status.json`（外部可用它判断看门狗是否活着）

## 3. 判定与恢复流程

```
每 5s：nvidia-smi 探活（8s 超时）
  ├─ 正常 → 写状态 healthy（每分钟一条心跳日志）
  └─ 失败 → 标记 suspected  →  等 15s  → 再探一次
              ├─ 已恢复 → 记录“自发恢复”，不干预（避免误重启驱动）
              └─ 仍失败 → 确认挂死 → 接管恢复：
                    1) 结束残留引擎进程（realesrgan/rife/realcugan/waifu2x/realsr）
                    2) nvidia-smi --gpu-reset（消费级卡通常不支持，尽力）
                    3) pnputil /restart-device 重启 NVIDIA 显示设备（核心步骤）
                    4) 兜底 Disable/Enable-PnpDevice + 重启 NVDisplay 容器服务
                    5) 3s 后复验 nvidia-smi
                       ├─ 恢复 → 状态 recovered，清零重试计数
                       └─ 失败 → 指数退避（3/6/10 分钟封顶）后重试，日志给出人工处置建议
```

另外：监控 `nvlddmkm 153` 事件增量，**只告警不自动恢复**（此时 GPU 可能仍然可用，
153 是驱动层异常计数，可作为“环境恶化”的早期信号）。

## 4. 已验证行为（2026-11-28）

| 用例 | 命令 | 结果 |
| --- | --- | --- |
| 健康检查 | `gpu-watchdog.ps1 -Once` | healthy=True，exit 0 |
| 挂死确认 + 恢复演练 | `gpu-watchdog.ps1 -Once -DryRun -SimulateHang -HangConfirmSeconds 3` | 探活失败 → 等待确认 → 恢复（DryRun 跳过设备重启）→ 复验通过，exit 0 |
| Windows PowerShell 5.1 兼容 | `powershell.exe -File gpu-watchdog.ps1 -Once` | 正常（SYSTEM 计划任务默认用它） |
| 安装计划预览 | `install-gpu-watchdog.ps1 -Action Preview` | 输出任务名/身份/路径/命令 |
| 安装状态查询 | `install-gpu-watchdog.ps1 -Action Status` | 任务状态 + 状态文件 + 日志尾部 |

未在本机验证：真实的显示设备重启（需要 GPU 真实挂死 + 管理员权限；`-DryRun` 演练了
状态机，设备重启动作与 `gpu-recovery.ps1` 共用逻辑，后者已在挂死事故中验证过 pnputil 路径）。

## 5. 限制与注意事项

- 看门狗需要**管理员/SYSTEM** 才能重启显示设备；普通用户运行时只监测不恢复。
- 若内核已被拖死到无法调度任何用户态进程，看门狗也无力回天——它是最后一道防线，
  不是绝对保险；仍应保持“子 agent 不并发跑真实引擎”等纪律。
- 恢复过程中屏幕会闪 1~3 秒；正在运行的视频任务会失败（引擎进程被杀），这是有意的
  取舍：保住整机 > 保住单个任务。
- 日志路径固定为 ProgramData，若手工前台运行可用 `-LogPath` 覆盖。

## 6. 权限与可观测性说明（实测补充）

- 看门狗进程以 **SYSTEM / Session 0** 运行（`Get-Process powershell | Select SessionId` 可见 0），
  任务位于计划任务文件夹 `\RealESRGuiSoft\GpuDriverWatchdog`。
- 该文件夹的 ACL 限制**非管理员**查询任务详情：`install-gpu-watchdog.ps1 -Action Status`
  在普通权限下会提示“任务信息不可读”，这是预期行为；状态文件与日志仍可读取。
- 外部判断看门狗是否存活：看 `gpu-watchdog-status.json` 的 `updated_at` 是否在 ~2 分钟内，
  或 `gpu-watchdog.log` 是否有每分钟心跳。
- 已实测：任务注册入 `HKLM\...\Schedule\TaskCache\Tree\RealESRGuiSoft\GpuDriverWatchdog`；
  看门狗进程 PID 在 Session 0 存活并持续写心跳/状态。

## 7. v2：前兆阶段主动恢复（2026-11-28 19 点事故复盘后新增）

### 7.1 事故证据（看门狗日志 + 系统事件）

- 19:02:25 看门狗以 SYSTEM 安装运行；19:10–19:16 日志连续记录 27 次
  `检测到 nvlddmkm 153 新增 N 条`（累计 2235 → 2297），期间 GPU 探活仍然正常；
- 19:16:39 系统硬复位（`Kernel-Power 41`，非正常关机），看门狗日志**没有任何
  “探活失败 / 确认 GPU 挂死 / 开始恢复”记录**；
- 结论：看门狗**在跑、在告警，但这次没来得及恢复**——旧逻辑要求 `nvidia-smi` 探活失败
  后再等 15s 确认，而本机在 153 风暴后直接进入整机级卡死/复位，15s 窗口内没走完判定。
- 教训：本机的 `nvlddmkm 153` 风暴是**比探活失败更早、更可靠的前兆**（两次事故都出现），
  恢复触发必须提前到前兆阶段。

### 7.2 v2 判定流程

```
每 5s：探活 nvidia-smi + 统计 nvlddmkm 153 增量（滑动窗口，默认 60s）
  ├─ 正常且无风暴 → healthy（每分钟心跳）
  ├─ 153 风暴（60s 内 ≥ 8 条）→ 驱动不稳定前兆：
  │     ① 立即结束残留引擎进程（主动降载，抢在整机被拖死前）
  │     ② 观察 HangConfirmSeconds（默认 15s）：速率回落到阈值一半以下 → 解除前兆
  │     ③ 仍高 → 主动执行恢复（重启 NVIDIA 显示设备），此时 GPU 通常仍可响应，
  │        风险显著低于等它彻底挂死；成功后 10 分钟冷却，避免恢复风暴
  └─ 探活失败 → 等 15s 二次确认 → 仍失败 → 恢复（原有逻辑）
```

新增参数：`-Event153WindowSeconds`（默认 60）、`-Event153Threshold`（默认 8）、
`-NoProactiveRecovery`（关闭前兆主动恢复，只告警降载）。

### 7.3 v2 验证（模拟 153 风暴，DryRun 演练）

`-DryRun -SimulateEvent153Burst -MaxIterations 10 -IntervalSeconds 1 -HangConfirmSeconds 2 -Event153Threshold 6`
输出依次为：`驱动不稳定前兆 → 已结束残留引擎进程 0 个 → 153 前兆持续未回落，主动重启 NVIDIA
显示设备 → [DryRun] 跳过设备操作 → 驱动已恢复 → 冷却期仅告警 → 达到 -MaxIterations 退出`。

`-Once` 健康检查、Windows PowerShell 5.1 兼容与安装器 Preview/Status 仍通过。

## 8. v2.1 修正：禁止「探活正常时立即重启设备」+ 严格恢复校验（2026-11-28 第二次事故）

### 8.1 发生了什么

- 19:48 主 agent 做真实引擎 E2E 期间，v2.0 看门狗按设定在 153 达到 8 条/60s 时降载，15s 后
  （探活仍正常）主动重启显示设备；
- 恢复后的校验把 `Failed to initialize NVML: Not Found` 当作健康（旧实现只看「有输出」），
  于是日志报「驱动已恢复」，但实际设备进入 **Code 43（Error）**、GPU 不可用，直到 19:53
  用 `tools/gpu-recovery.ps1` 提权 Disable/Enable 才恢复；
- 根因两个：①「探活正常 + 153 风暴」不足以证明设备需要重置；②恢复校验过松。

### 8.2 v2.1 规则

1. **严格健康判定**：`nvidia-smi` 必须退出码 0、输出含真实 `NVIDIA` GPU 信息，且不含
   `failed / not found / not supported / insufficient / unable to`；NVML 初始化失败、
   权限不足一律判为不健康（两个脚本都改了）；
2. **两级前兆处理**：
   - 第一级（153 ≥ 阈值）：**只降载**——结束残留引擎进程 + 状态 `degraded` + 观察；
     **探活正常时不再立即重启设备**；
   - 第二级（前兆持续 ≥ `-DegradedEscalationSeconds`，默认 600s，且速率仍高）：才升级为
     重启显示设备；恢复必须通过严格校验，失败则 `recovery_failed` + 退避重试，绝不误报成功；
3. **默认阈值放宽**：窗口 90s、阈值 12 条（原 60s/8 条），避免把正常真实引擎负载误判为风暴；
4. 演练命令：`-DryRun -SimulateEvent153Burst -Event153Threshold 6 -DegradedEscalationSeconds 4`
   → 日志应依次出现「前兆→降载→观察（不重启）→ 持续 Ns 未回落 → 升级恢复 → 严格校验」。

### 8.3 教训

- 探测到「驱动可能不稳」时，**先减载、后恢复**：停掉引擎通常已能止损，重置设备是最后手段；
- 恢复动作必须有独立、严格的成功校验，否则会把「设备处于 Code 43」误报为「已恢复」；
- 真实引擎 E2E 与看门狗同机运行时，E2E 被降载打断属预期保护（见验证纪律 §5.1）。

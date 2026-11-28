# 引擎串行化：进程内 gate + 跨进程闸门（T3）

> 状态：已实现（2026-11-28，分支 `feat/engine-cross-process-gate`）。
> 代码：`src/infrastructure/exerunner.{h,cpp}`；测试：
> `tests/test_exerunner_gate.cpp`；纪律前提：
> `docs/design/agent-verification-rules.md`。
> 本文说明设计、锁顺序、失败降级、验证方法与未覆盖风险；不重复 TDR 加固的
> 历史背景（见 `docs/design/交接文档.md` A-8 / task-34）。

## 1. 问题（2026-11-28 事故根因）

`ExeRunner` 原有的「同一时刻最多一个引擎 + 相邻两次启动间隔 >= 500ms」是
**进程内静态状态**（`s_gate_active` / `s_last_engine_finish_ms` / 待启动队列），
只能约束同一个可执行文件进程。并行开发下多个 worktree 的测试进程、GUI 副本、
验收工具会各自拉起 Vulkan 引擎，进程内 gate 完全失效，直接打挂 NVIDIA 驱动
（`nvlddmkm 153` 刷屏直至硬复位）。

修复思路：**保留进程内 gate 的全部语义，在其上叠加一层操作系统级跨进程锁**，
把"同一时刻最多一个引擎"的串行范围从"一个进程"扩展到"同一用户会话内的所有
进程"。跨进程锁拿不到时**不阻塞**调用线程，而是复用既有的异步待启动机制，
每 250ms 非阻塞重试。

## 2. 设计总览

| 层 | 作用范围 | 机制 | 拿不到时的行为 |
| --- | --- | --- | --- |
| 进程内 gate（既有） | 单个进程内所有 `ExeRunner` 实例 | `s_gate_active` + `s_last_engine_finish_ms` + `s_pending_starts` + 500ms 冷却 | 进入全局待启动队列，冷却后由 dispatch 启动 |
| 跨进程闸门（T3 新增） | 同一 Windows 会话 / 同一 POSIX 临时目录 | Windows：命名互斥量 `Local\real-esrguisoft-engine-gate-v1`；POSIX：`QDir::tempPath()/resr-engine-gate.lock` + `flock(LOCK_EX\|LOCK_NB)` | 保留进程内 gate，进入跨进程等待，每 250ms 非阻塞重试（不阻塞 UI） |

获取一律**非阻塞**：

- Windows：`CreateMutexW(nullptr, FALSE, L"Local\\real-esrguisoft-engine-gate-v1")`
  惰性创建；`WaitForSingleObject(handle, 0)` 获取；`WAIT_OBJECT_0` 与
  `WAIT_ABANDONED` 均视为成功（后者表示上一个持锁进程崩溃，见 §5）；
  `ReleaseMutex` 释放。
- POSIX：打开锁文件后 `flock(fd, LOCK_EX | LOCK_NB)`，`LOCK_UN` 释放；
  进程退出时内核自动释放，不会留下"死锁"。

状态机（单个 `ExeRunner` 实例视角）：

```text
IDLE --start()--> [进程内 gate 空闲且冷却已过?]
                        |否：进入 s_pending_starts（既有异步队列），dispatch 冷却后授予
                        |是
                        v
              [跨进程闸门空闲?]
                        |否：CROSS_WAIT —— 保留进程内 gate，250ms 非阻塞重试
                        |     （不阻塞调用线程；stop/析构可随时取消）
                        |是
                        v
                     RUNNING（QProcess 真正启动）
                        |
              finished / FailedToStart / stop / 析构
                        v
        归还跨进程闸门 -> 归还进程内 gate -> 记录 finish 时间 -> 500ms 冷却 -> dispatch 队列
```

注意 queued 调度路径：`dispatch_pending_engines()` 在事件循环线程里只做
"进程内 gate 授予 + 投递 queued 启动"，**跨进程锁的获取放在 queued lambda 里、
在目标 `ExeRunner` 所属线程执行**（线程归属原因见 §3）。

## 3. 锁顺序与线程归属（实现不变量）

改动 `ExeRunner` 的 gate 代码时必须保持以下四条，否则会死锁或泄漏：

1. **获取顺序**：先拿进程内 gate（`s_gate_mutex` 保护的 `s_gate_active`），
   成功后再尝试跨进程锁。
2. **释放顺序**：先归还跨进程锁、再清进程内 gate，两步在 `release_global_gate()`
   的同一次 `s_gate_mutex` 持锁内完成，其他实例不会观察到"半释放"状态。
3. **无阻塞等待故无锁序死锁**：跨进程获取永远是 `WaitForSingleObject(0)` /
   `flock(LOCK_NB)`，不存在"持有 A 等 B"；等待方一律走异步重试。
4. **Windows 互斥量的线程归属**：命名互斥量属于获取它的线程，
   `ReleaseMutex` 必须由同一线程调用。因此跨进程锁的获取/释放都发生在
   `ExeRunner` 所属线程：
   - `start()` 直接路径：调用线程（QObject 线程亲和性要求 start/stop 在
     所属线程调用，生产代码满足：GUI 服务在主线程、视频 worker 在自己的
     QThread、插帧在同一条 worker 线程）；
   - queued 调度路径：queued lambda 在目标线程执行 `start_now()`，跨进程锁
     也在该线程获取，进程结束时同一线程释放；
   - `finished` / `stop()` / 析构：按 Qt 线程亲和性约定同样在该线程。
   若检测到跨线程释放，记 `ERROR` 并**保留锁**（安全不变量优先于可用性；
   进程退出后系统把互斥量转为 `WAIT_ABANDONED`，下一个进程可接管并告警）。
   POSIX 的 `flock` 基于文件描述符、不绑定线程，同一进程内跨线程释放安全。

只归还已获取的层：排队中（进程内 gate 未拿到）或跨进程等待中（跨进程锁未拿到）
的实例被 `stop()` / 析构时，不会误释放另一层锁（`release_cross_process_gate()`
对未持有的锁是幂等空操作）。

## 4. 释放路径清单

| 路径 | 进程内 gate | 跨进程闸门 | 说明 |
| --- | --- | --- | --- |
| 引擎正常结束 `on_process_finished` | `release_engine_gate()` | 同左（`release_global_gate` 内先释放跨进程） | 正常回收 |
| 启动失败 `QProcess::FailedToStart` | 释放 | 释放 | 已获取的锁必须归还 |
| `stop()` 运行中引擎 | 待进程杀灭并确认退出后释放 | 释放 | 杀不死时保留两层（既有安全策略） |
| `stop()` 排队中（未启动） | 释放（`m_queued_start` 分支） | 本进程未持有，幂等空操作 | 停止后不再启动 |
| `stop()` 跨进程等待中 | 释放（`m_cross_wait_active` 分支） | 未持有，幂等空操作 | 迟到的重试定时器 `m_cross_wait_active=false` 直接返回 |
| 析构（运行中/排队/等待中） | `stop()` 内处理，析构内兜底 `release_engine_gate()` | 随进程内 gate 释放 | 目标进程仍存活时保留锁（既有策略） |
| queued lambda 发现请求已被取消 | `release_engine_gate()`（原子 exchange 幂等） | 尚未获取 | task-38 P1 的既有兜底 |
| dispatch 投递失败 | `release_global_gate()` | 尚未获取 | 继续调度下一条 |

## 5. 失败降级（fail-open / fail-safe 的边界）

- **其他进程正持有锁**（正常竞争）：不阻塞、不忙等，进入跨进程等待状态，
  每 `K_CROSS_PROCESS_RETRY_MS = 250ms` 非阻塞重试；等待期间 `is_running()`
  为 true，`state()` 为 `RUNNING`，上层状态机无需改动。
- **等待超过 2s**（`K_CROSS_PROCESS_WARN_MS`）：记一次 `LOG_WARNING`，
  提示"另一进程正在使用引擎、可能挂死，检查 nvlddmkm 153"。这是并发自检，
  不改变调度行为。
- **锁设施本身不可用**（创建命名互斥量/打开锁文件/flock 返回非竞争错误，
  例如权限不足）：**fail-open 降级为仅进程内串行**，只 `LOG_WARNING` 一次，
  绝不因为锁设施问题让引擎永远无法启动。
- **持锁进程崩溃/被杀**：Windows 上等待方会拿到 `WAIT_ABANDONED`，视为获取
  成功并记 `WARNING`（"previous engine process died while holding the gate"）；
  POSIX 上内核在进程退出时自动释放 `flock`。两种情况都不会留下永久死锁。
- **没有事件循环可延迟重试**（极端场景，QProcess 本身也无法正常工作）：
  明确 `start_failed` + `finished(false)` 并归还进程内 gate，不静默挂起。

## 6. 诊断与日志（E2E 观察方法）

静态诊断计数（进程级，原子读取，测试可 reset）：

```cpp
ExeRunner::CrossProcessGateDiagnostics diagnostics
    = ExeRunner::cross_process_gate_diagnostics();
// m_acquire_attempts / m_acquire_success / m_contention / m_abandoned
// m_retries / m_warnings / m_total_wait_ms / m_max_wait_ms / m_held
ExeRunner::reset_cross_process_gate_diagnostics();
QString name = ExeRunner::cross_process_gate_name(); // 互斥量名 / 锁文件路径
bool held = ExeRunner::cross_process_gate_held();    // 本进程是否持锁
```

日志统一带 `[cross-gate]` 前缀，便于 grep：

| 日志关键字 | 含义 |
| --- | --- |
| `[cross-gate] acquired (gate=...)` | 正常获取跨进程锁（无等待），与 `released` 成对 |
| `[cross-gate] another process is using the engine` | 跨进程锁被占，进入 250ms 异步重试 |
| `[cross-gate] still waiting for another process ... after N ms` | 等待 >2s 的 WARNING（并发自检） |
| `[cross-gate] acquired after waiting N ms; starting engine` | 等待结束、真正启动 |
| `[cross-gate] released` | 引擎结束并归还跨进程锁 |
| `[cross-gate] previous engine process died while holding the cross-process gate` | `WAIT_ABANDONED` 接管（上一进程崩溃） |
| `[cross-gate] cannot create/acquire the cross-process engine gate ... falling back` | 锁设施故障，降级为仅进程内串行 |
| `[cross-gate] released from a different thread` | 线程归属不变量被破坏（ERROR，保留锁） |

主 agent 真实引擎 E2E 时的观察建议（纪律要求仍是逐条串行，不要为了验证而并行
拉真实引擎）：

1. E2E 前清空/记录 `logs/` 日志文件，运行**单条**真实引擎用例；
2. 该次运行应出现一条 `[cross-gate] acquired ...`（正常路径为
   `acquired (gate=...)`，若曾等待则是 `acquired after waiting N ms`）与一条
   `[cross-gate] released` 配对，且中间没有 `another process is using the engine`
   （说明没有第二方抢闸门）；`acquired` 与 `released` 必须成对，缺一即说明锁
   泄漏或提前释放，应停止 E2E 排查；
3. 若出现 `still waiting ... after 2000 ms`，说明有另一个进程（GUI 副本 / 测试
   进程 / 残留工具）正在使用引擎——此时**不要**继续并发运行，先按
   `docs/design/agent-verification-rules.md` §3 检查 GPU 健康与残留进程；
4. 用 `Get-WinEvent` 检查 `nvlddmkm` 153 计数是否新增，作为闸门生效的最终判据。
5. 验证"闸门真的跨进程生效"只能用**假引擎**（见 §7），禁止用真实引擎制造并发。

## 7. 验证方法

单元测试 `tests/test_exerunner_gate.cpp`（已注册为 `resr_exerunner_gate_tests`，
`LABELS unit`，默认 `ctest` 运行，**不启动真实 AI 引擎**）：

| 用例 | 覆盖点 |
| --- | --- |
| `gate_identity_and_diagnostics_contract` | 闸门标识（Windows `Local\...` / POSIX 锁文件路径）、诊断计数初值 |
| `cross_gate_acquired_immediately_when_free` | 锁空闲时"获取即启动"，运行期间持锁，结束后归还 |
| `queued_requests_start_in_order_after_cooldown` | 进程内排队顺序 + 500ms 冷却不回退 |
| `stop_releases_gate_for_next_runner` | 运行中 stop() 归还锁，后续任务可启动 |
| `destructor_releases_gate_while_running` | 析构兜底：锁归还 + 子进程清理 |
| `cancel_queued_request_releases_without_start` | queued 取消：归还、永不再启动 |
| `cross_process_contention_retries_and_warns` | 第二份测试进程持锁 → 非阻塞重试、>2s WARNING、最终放行 |
| `stop_cancels_cross_process_wait` | 跨进程等待中 stop()：取消等待、归还、不再启动 |
| `destructor_cancels_cross_process_wait_without_blocking` | 跨进程等待中析构不阻塞、不泄漏 |
| `queued_dispatch_in_worker_thread_releases_cross_gate` | worker 线程 queued 调度路径下跨进程锁同线程获取/释放 |

"假引擎"说明：测试用**测试 exe 自身**的 `--fake-engine-sleep <ms>` 模式作为
假可执行文件（纯 `sleep` 后退出，不加载模型/GPU API）；跨进程占用由第二份
测试 exe 的 `--hold-cross-gate <ms>` 模式通过真实 `ExeRunner` 持有命名互斥量。
两者都不属于真实 AI 引擎，符合 `docs/design/agent-verification-rules.md`。

手工验证（仅假引擎）：

```powershell
# 1) 单独跑闸门测试（约 35s）
build-win\tests\resr_exerunner_gate_tests.exe

# 2) 手工复现"跨进程占用"：一个终端持锁 4.5s，记录 GATE_HELD/GATE_RELEASED
build-win\tests\resr_exerunner_gate_tests.exe --hold-cross-gate 4500

# 3) 另一终端同时跑闸门测试：应看到 [cross-gate] 重试与 WARNING，
#    引擎启动被推迟到持锁者退出之后（而不是并发启动）
build-win\tests\resr_exerunner_gate_tests.exe

# 4) 全量 ctest（8/8，默认不含真实引擎）
ctest --test-dir build-win --output-on-failure
```

验收记录：本分支 `ctest` 8/8 通过（`resr_exerunner_gate_tests` 12 pass /
0 fail，约 33s）；`resr_tests` 的 `engine_serialization_and_cleanup`
（进程内串行/冷却/析构清理）保持通过。

## 8. 与驱动看门狗 / 恢复工具的分工

事故防护是"事前预防 + 事后自愈"两道防线，本闸门与看门狗互补、不可互相替代：

| 防线 | 组件 | 职责 | 生效时机 |
| --- | --- | --- | --- |
| **第一道：事前预防**（本闸门） | `src/infrastructure/exerunner.{h,cpp}` 跨进程互斥 | 保证同一用户会话内任意时刻最多一个引擎进程，从源头避免多个 Vulkan 引擎并行初始化 / 争抢 GPU | 每次拉起引擎之前 |
| **第二道：事后自愈** | `tools/gpu-watchdog.ps1` + `tools/install-gpu-watchdog.ps1`（常驻 SYSTEM 计划任务，每 5s 探活、15s 二次确认后自动重启显示设备） | 驱动已经挂死（`nvidia-smi` 无响应、`nvlddmkm 153` 刷屏）时自动恢复，避免整机卡死到只能硬重启 | 挂死发生后 15s 左右 |
| 手动工具 | `tools/gpu-recovery.ps1` | 人工排查时执行同一套恢复动作（结束残留引擎 → `--gpu-reset` → 重启显示设备） | 人工触发 |

看门狗设计见 `docs/design/gpu-watchdog.md`。两者的交接点：

- 闸门日志出现 `[cross-gate] still waiting ... after 2000 ms` 时，先判断持锁方
  是否已挂死：若 `nvidia-smi` 仍可响应，说明对方只是正常的长任务，等待即可；
  若 `nvidia-smi` 无响应 / `nvlddmkm 153` 新增，说明持锁方很可能已挂死，看门狗会
  在 15s 确认后接管恢复（恢复过程会杀掉残留引擎进程，持锁进程退出后互斥量以
  `WAIT_ABANDONED` 被接管，闸门不会永久死锁）；
- 看门狗恢复的是**驱动**，不负责阻止新的并行引擎；闸门预防的是**并行引擎**，
  不负责恢复已挂死的驱动。两者都失效时（例如内核已被拖死到无法调度用户态进程）
  只能人工硬复位——这也是并行开发纪律仍然强制的原因；
- 事故复盘时应同时保存：闸门日志（`[cross-gate]` 关键字）、看门狗日志
  （`C:\ProgramData\RealESRGuiSoft\logs\gpu-watchdog.log`）、`nvlddmkm 153` 增量，
  用于判断"是否有第二方绕过闸门"以及"看门狗是否及时介入"。

## 9. 未覆盖风险与后续建议

1. **跨进程 500ms 冷却未共享**：互斥量只保证"不并发"，不保证"相邻两次（跨进程）
   引擎启动间隔 >= 500ms"；进程 A 结束后进程 B 可能在 <500ms 内拿到锁启动。
   单进程语义不变（进程内冷却仍生效）。后续可用"共享最后结束时间戳"
   （临时文件/共享内存 + 单调时钟）把冷却也跨进程化，代价是要处理时钟一致性与
   竞态，本任务未做。
2. **命名空间仅当前会话**：`Local\` 只覆盖同一登录会话；不同 Windows 用户 /
   RDP 会话之间不互斥（同一块 GPU 仍可能被两个会话的引擎同时使用）。
   改为 `Global\` 需要安全描述符与权限设计，未启用。
3. **Windows 互斥量线程归属**（§3）：若未来有人在非 `ExeRunner` 所属线程调用
   `stop()`/析构，会触发 ERROR 并保留锁（安全优先但该进程后续任务会阻塞到进程
   退出）。这是既有 QObject 线程亲和性的延伸要求，不是新引入的限制。
4. **POSIX 路径未在本机验证**：当前开发/验收机为 Windows，`flock` 分支未在
   Linux 编译运行；代码与 Windows 分支对称但需 Linux CI 补测（`resr_exerunner_gate_tests`
   会自动覆盖 POSIX 分支，但跨进程测试依赖 QProcess 启动同 exe，Linux 上应同样可用）。
5. **公平性**：250ms 非阻塞轮询没有严格 FIFO，极端竞争下某个进程可能多等几轮；
   因为每个引擎任务最终都会释放锁且有 500ms 进程内冷却，饥饿风险可接受。
6. **持锁进程崩溃的残留引擎**：若进程在"创建 Job Object 之前"崩溃，其引擎子进程
   可能残留；闸门接管后会放行新引擎，理论上可能短暂并发。窗口极小；E2E 时仍应
   用 `Get-Process` 检查残留引擎进程。
7. **锁文件不删除**：POSIX 锁文件常驻 `QDir::tempPath()`（删除会引入 unlink 竞态），
   空文件无害，下次运行复用。
8. **与 `singleproc` 的区别**：`singleproc` 只保证 GUI 单实例（程序目录锁文件），
   开发副本目录不同自然互不排斥，不能替代引擎闸门；两者解决的问题不同。

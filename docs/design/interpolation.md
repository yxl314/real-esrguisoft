# 视频插帧（RIFE）实现说明

本文说明视频管线里 **RIFE 插帧**（帧率 ×2 / ×4）的实现、帧率语义与
**50 帧/批分批执行**，接口契约见
[multi-engine-and-interpolation.md](multi-engine-and-interpolation.md)；
处理方式判定以 `domain::video_processing_mode()` 为唯一入口。

## 1. 能力与范围（插帧是独立模式，不与超分叠加）

- **超分与插帧互斥执行**，一次任务只做其中一种（与 video2x 的功能划分一致）。
  判定规则唯一入口：`src/domain/mediasettings.h` 的
  `video_processing_mode(settings)`：
  - 插帧关闭（`InterpolationMode::OFF`）⇒ `VideoProcessingMode::UPSCALE`：
    拆帧 → **超分** → 编码，行为与改造前完全一致；
  - 插帧 ×2 / ×4 ⇒ `VideoProcessingMode::INTERPOLATE`：拆帧 → **插帧** →
    编码，**完全跳过超分**，输出保持**原分辨率**，输出帧率 = 原帧率 × 倍数；
  - 图片模式恒为 `UPSCALE`（图片不支持插帧）。
- 插帧模式不校验、不加载超分引擎与模型（用户所选超分模型被忽略）；超分模式
  不校验插帧引擎。前置校验因此按模式分流。
- 插帧引擎：`bin/rife/rife-ncnn-vulkan.exe`，模型目录 `bin/rife/rife-v4.6`
  （由 `interpolation_model_directory()` 给出）；插帧模式下引擎未安装时在
  拆帧前即报错。

## 2. 管线与进度

```
超分模式：探测 → 拆帧(PNG) → 超分(按所选模型/引擎) → 重新编码
插帧模式：探测 → 拆帧(PNG) → RIFE 插帧 → 重新编码（原分辨率，帧率 ×倍数）
```

单文件进度分配（多文件任务沿用「每文件等权」映射）：

| 阶段 | 超分模式（插帧关闭） | 插帧模式（跳过超分） |
| --- | --- | --- |
| 拆帧 | 0–10% | 0–15% |
| 超分 | 10–85% | — |
| 插帧 | — | 15–90% |
| 编码 | 85–100% | 90–100% |

## 3. RIFE 引擎语义（实测 rife-ncnn-vulkan 2022 版）

这些结论与 `ExeCommand::interpolate_arguments()` 的参数语义绑定，改动前请先验证：

1. **`-n` 是目标输出总帧数，不是倍数**。
   - 输入 8 帧、`-n 16` → 输出 16 帧；`-n 2` → 只输出 2 帧。
   - 省略 `-n` 时引擎默认输出 `2×输入帧数`。
   - 因此 K 倍要传 `输入帧数×K`；`FrameInterpolator::target_frame_count()`
     是唯一换算入口（分批时每批各自换算）。
2. **输出布局（K 倍）**：输入 M 帧时输出 `M×K` 帧，帧顺序为
   `F0, 插值×(K-1), F1, 插值×(K-1), ..., F(M-1), F(M-1) 重复×(K-1)`
   ——原始帧保留，末帧额外重复 K-1 次（K=2 时末两帧都是末帧，K=4 时末四帧
   都是末帧）。分批拼接规则依赖该布局（见 §5）。
3. **`-o` 输出目录必须预先存在**（不存在的目录引擎报
   `invalid outputpath extension type`），执行器会先 `mkpath`。
4. **`-f` 是输出文件名 pattern**（`%08d.png` 风格）：传 `png` 时引擎按
   `00000001.png` 命名。执行器在结束后统一重命名为 FrameDecoder /
   VideoEncoder 约定的 `frame%08d.png`。
5. 引擎 stderr 只有 GPU 枚举信息，**没有百分比进度**，进度只能按产物文件数估算。
6. 插帧不改变时长：输出帧数 ×倍数、输出帧率 ×倍数，因此原音频可以直接
   stream copy。
7. 引擎要求所有输入帧尺寸一致；RIFE 以相邻帧对为输入，至少需要 2 帧。
   `FrameInterpolator` 在启动引擎前用 PNG 头信息校验并给出可读错误。

## 4. 帧率换算

编码阶段 `VideoEncoder::Options` 的帧率按倍数放大：

- 有理数优先：`m_frame_rate_num / m_frame_rate_den` 乘以倍数后 **约分**，
  例如 23.976fps（1199/50）×2 → 1199/25（47.952fps），×4 → 2398/25
  （95.904fps）；避免浮点漂移写进容器时间基。
- 换算失败（源帧率无有效有理数 / 溢出 int）时回退 `m_frame_rate =
  原帧率 × 倍数` 的 double 路径。
- 换算式：`FrameInterpolator::scaled_frame_rate()`。

## 5. `FrameInterpolator` 执行器与分批

`Result run(exe, Options)` 阻塞执行插帧，职责边界：只做执行、进度估算与
产物校验，不做 UI / 编排。流程：

1. **前置校验**（全部在启动引擎前）：引擎存在且可执行、输入帧目录存在、
   输入帧数 ≥2、帧尺寸一致、模型目录存在、输出目录可创建。
2. **清空输出目录旧 PNG**：输出目录由调用方独占（视频管线用 QTemporaryDir
   子目录），清理保证失败重试 / 重复调用幂等。
3. **分批规划**（`FrameInterpolator::plan_batches()`，纯函数可单测）：
   - 历史加固 A-8 只覆盖超分阶段（50 帧/批独立引擎进程 + 批间冷却，避免
     单个引擎进程连续处理整段帧触发 `nvlddmkm 153`/TDR），插帧同样补齐；
   - 每批最多 **50 个「新帧」+ 1 帧重叠**：非末批输入 `批大小+1` 帧
     （多带的 1 帧是下一批首帧，用于生成跨批边界的插值帧），末批输入到
     结尾；输入 ≤51 帧时只有一批，**行为与未分批时逐帧一致**；
   - 每批 `-n` = 该批输入帧数 × 倍数（`BatchPlan::m_target_frames`）；
   - 批间由 `ExeRunner` 全局串行 gate 保证 ≥500ms 冷却。
4. **逐批执行**：每批一个独立引擎进程；失败（异常退出 / 帧数不符 / 0 字节
   坏帧）时用安全参数（`-j 1:1:1`）重试一次，重试只覆盖本批。
   取消 / 暂停 / 崩溃重试语义与超分阶段一致，通过 `ExeRunner` 终止 / 挂起
   进程树。
5. **拼接**（`BatchPlan::m_keep_first` / `m_keep_frames`，纯逻辑）：
   - 非首批：丢弃本批第一个输出帧（= 上一批末输入帧，与上一批末帧重复）；
   - 非末批：丢弃本批末尾 **（倍数−1）** 个「末帧重复」输出帧；
   - 末批：保留全部输出（末帧重复是单批行为的一部分）；
   - 拼接后总帧数 = 输入帧数 × 倍数，帧序列与「整段一次性插帧」逐帧一致。
6. **重命名**：拼接产物按最终顺序命名为 `frame%08d.png`（FrameDecoder /
   VideoEncoder 兼容）；单批时与改造前逐字节一致。
7. **失败清理**：分批临时目录位于输出目录内的隐藏子目录
   `.resr-interp-batches/`（与最终产物同卷，重命名不跨卷），函数返回
   （成功 / 失败 / 取消）时递归清理。

批大小常量：`FrameInterpolator::k_default_batch_frames = 50`。

## 6. 视频管线集成

- 阶段编排按 `video_processing_mode()` 分支（见 §1）：
  - `UPSCALE`：超分阶段按「模型所属引擎族」泛化：`ExeCommand::engine_info()`
    定位可执行文件，`ExeCommand::upscale_arguments()` 通用 overload 构造参数，
    `ExeCommand::models_directory(bin, model)` 定位模型目录；Real-ESRGAN 的
    参数与错误行为与改造前逐字符一致（含崩溃降级重试）。
  - `INTERPOLATE`：**不进入超分阶段**，`FrameInterpolator` 的输入是
    **原始拆帧目录**（不是超分产物目录），输出原分辨率帧序列；编码阶段使用
    插帧产物目录、放大后的帧率与帧数（`frames × multiplier`）。
- 拆帧前置校验按模式分流：插帧模式只校验 rife 引擎与模型目录（避免白拆
  GB 级帧才失败）；超分模式只校验超分引擎 / 模型。
- 临时目录全部由 `QTemporaryDir` 管理（拆帧 / 超分 / 插帧产物），任务结束
  （成功、失败、取消）自动清理。
- 取消 / 暂停 / 崩溃重试语义与超分阶段一致；插帧阶段有独立进度区间，取消后
  不会继续进入编码。
- RIFE 的 `-x` 是空间 TTA（耗时成倍增加），视频管线不沿用超分 TTA 开关。
- 日志体现处理方式：`Video processing mode: upscale (interpolation off)` /
  `Video processing mode: interpolate (xN, upscale skipped)`。

## 7. 测试与验收

- `tests/test_interpolation.cpp`：
  - 纯逻辑：枚举 / 倍数换算、目标帧数、帧率约分、参数矩阵、Options；
  - **互斥契约**：`video_processing_mode()` 对「视频 × 插帧关闭 / ×2 / ×4」
    与图片模式的判定；插帧模式管线分支的帧数 / 帧率 / 时长换算断言；
  - 错误路径（不启动引擎）：引擎缺失、空帧目录、单帧、帧尺寸不一致；
  - 真实引擎（`RESR_TEST_ENGINE=1` 才运行，否则 QSKIP）：8 帧 2 倍 → 16 帧、
    8 帧 4 倍 → 32 帧、命名 / 进度断言；暂停恢复、取消及时性、崩溃重试；
  - 端到端（`RESR_TEST_ENGINE=1`）：
    - 插帧模式：12 帧 640x480@1199/50 → **640x480**（不超分）、24 帧、
      1199/25 fps、时长不变、临时目录不泄漏；
    - 超分模式（插帧关闭）：12 帧 → **1280x960**（超分 ×2）、12 帧、
      1199/50 fps、时长不变（改造前行为回归）。
- `tests/test_interpolation_batching.cpp`（纯逻辑，不启动引擎）：
  分批规划与拼接，覆盖 N=2,3,50,51,100,101,120（×2 / ×4）：
  - 批次数 / 每批起始帧 / 每批输入帧数 / 每批 `-n`；
  - 拼接总帧数 = N × 倍数；重叠 1 帧（Σ批输入 = N + 批次数−1）；
  - **强断言**：分批拼接后的帧序列（用帧标签模拟引擎布局）与
    「整段一次性插帧」逐帧一致；批边界原帧恰好出现一次；
  - 单批（≤51 帧）参数与改造前一致（`-n = target_frame_count()`）。
- 既有视频用例（超分路径）保持不变，`ctest` 默认全绿；真实引擎用例默认
  QSKIP（`RESR_BUILD_ENGINE_TESTS=OFF` / 未设 `RESR_TEST_ENGINE=1`），
  由主 agent 串行执行，避免并行启动引擎触发驱动 TDR。

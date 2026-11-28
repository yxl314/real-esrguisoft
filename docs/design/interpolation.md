# 视频插帧（RIFE）实现说明

本文说明视频管线里 **RIFE 插帧**（帧率 ×2 / ×4）的实现与帧率语义，接口契约见
[multi-engine-and-interpolation.md](multi-engine-and-interpolation.md)。

## 1. 能力与范围

- 仅视频模式可用，可与任意超分模型叠加（超分改分辨率，插帧改帧率）。
- 插帧关闭时视频管线行为与改造前完全一致（拆帧 → 超分 → 编码，进度与错误文案不变）。
- 插帧引擎：`bin/rife/rife-ncnn-vulkan.exe`，模型目录 `bin/rife/rife-v4.6`
  （由 `interpolation_model_directory()` 给出）；引擎未安装时在拆帧前即报错。

## 2. 管线与进度

```
探测 → 拆帧(PNG) → 超分(按所选模型/引擎) → [插帧(RIFE)] → 重新编码
                                                    ↑ 输出帧率 = 原帧率 × 倍数
```

单文件进度分配：

| 阶段 | 插帧关闭 | 插帧开启 |
| --- | --- | --- |
| 拆帧 | 0–10% | 0–10% |
| 超分 | 10–85% | 10–70% |
| 插帧 | — | 70–90% |
| 编码 | 85–100% | 90–100% |

多文件任务沿用原有的「每文件等权」映射。

## 3. RIFE 引擎语义（实测 rife-ncnn-vulkan）

这些结论与 `ExeCommand::interpolate_arguments()` 的参数语义绑定，改动前请先验证：

1. **`-n` 是目标输出总帧数，不是倍数**。
   - 输入 8 帧、`-n 16` → 输出 16 帧；`-n 2` → 只输出 2 帧。
   - 省略 `-n` 时引擎默认输出 `2×输入帧数`。
   - 因此 2 倍要传 `输入帧数×2`，4 倍传 `输入帧数×4`；
     `FrameInterpolator::target_frame_count()` 是唯一换算入口。
2. **`-o` 输出目录必须预先存在**（不存在的目录引擎报
   `invalid outputpath extension type`），执行器会先 `mkpath`。
3. **`-f` 是输出文件名 pattern**（`%08d.png` 风格）：传 `png` 时引擎按
   `00000001.png` 命名。执行器在结束后统一重命名为 FrameDecoder /
   VideoEncoder 约定的 `frame%08d.png`。
4. 引擎 stderr 只有 GPU 枚举信息，**没有百分比进度**，进度只能按产物文件数估算。
5. 插帧不改变时长：输出帧数 ×倍数、输出帧率 ×倍数，因此原音频可以直接
   stream copy。
6. 引擎要求所有输入帧尺寸一致；RIFE 以相邻帧对为输入，至少需要 2 帧。
   `FrameInterpolator` 在启动引擎前用 PNG 头信息校验并给出可读错误。

## 4. 帧率换算

编码阶段 `VideoEncoder::Options` 的帧率按倍数放大：

- 有理数优先：`m_frame_rate_num / m_frame_rate_den` 乘以倍数后 **约分**，
  例如 23.976fps（1199/50）×2 → 1199/25（47.952fps），×4 → 2398/25
  （95.904fps）；避免浮点漂移写进容器时间基。
- 换算失败（源帧率无有效有理数 / 溢出 int）时回退 `m_frame_rate =
  原帧率 × 倍数` 的 double 路径。
- 换算式：`FrameInterpolator::scaled_frame_rate()`。

## 5. `FrameInterpolator` 执行器

`Result run(exe, Options)` 阻塞执行一次插帧，职责边界：只做执行、进度估算与
产物校验，不做 UI / 编排。流程：

1. **前置校验**（全部在启动引擎前）：引擎存在且可执行、输入帧目录存在、
   输入帧数 ≥2、帧尺寸一致、模型目录存在、输出目录可创建。
2. **清空输出目录旧 PNG**：输出目录由调用方独占（视频管线用 QTemporaryDir
   子目录），清理保证失败重试 / 重复调用幂等。
3. **执行**：`ExeCommand::interpolate_arguments(in, out, target_frames, ...)`
   构造参数（崩溃重试时走 `safe_retry=true` → `-j 1:1:1`）。用 `ExeRunner`
   启动子进程并进入局部事件循环等待结束，250ms 定时器轮询：
   - 取消：`ExeRunner::stop()` 递归终止进程树，返回「插帧已取消」；
   - 暂停：`ExeRunner::pause()/resume()` 挂起 / 恢复进程树；
   - 进度：统计已写出的非空 PNG 数 / 目标帧数。
4. **产物校验**：进程正常退出、无引擎失败标记、帧数等于目标、无 0 字节坏帧。
   失败（异常退出 / 帧数不符 / 坏帧）时清理半成品，用安全参数重试一次。
5. **重命名**：`%08d.png` → `frame%08d.png`（两阶段重命名，避免文件名冲突）。

## 6. 视频管线集成

- 超分阶段按「模型所属引擎族」泛化：`ExeCommand::engine_info()` 定位可执行
  文件，`ExeCommand::upscale_arguments()` 通用 overload 构造参数，
  `ExeCommand::models_directory(bin, model)` 定位模型目录；Real-ESRGAN 的参数
  与错误行为与改造前逐字符一致（含崩溃降级重试）。
- 插帧开启时在超分成功后执行 `FrameInterpolator`（输入为超分产物目录，输出
  为临时 `interpolated` 目录），编码阶段改用插帧产物目录与放大后的帧率。
- 停帧前置校验：插帧开启时在拆帧前检查 rife 引擎与模型目录，避免白跑拆帧 +
  超分后才失败。
- 临时目录全部由 `QTemporaryDir` 管理（拆帧 / 超分 / 插帧产物），任务结束
  （成功、失败、取消）自动清理。
- 取消 / 暂停 / 崩溃重试语义与超分阶段一致；插帧阶段有独立进度区间，取消后
  不会继续进入编码。
- RIFE 的 `-x` 是空间 TTA（耗时成倍增加），视频管线不沿用超分 TTA 开关。

## 7. 测试与验收

- `tests/test_interpolation.cpp`：
  - 纯逻辑：枚举 / 倍数换算、目标帧数、帧率约分、参数矩阵、Options；
  - 错误路径（不启动引擎）：引擎缺失、空帧目录、单帧、帧尺寸不一致；
  - 真实引擎（`RESR_TEST_ENGINE=1` 才运行，否则 QSKIP）：8 帧 2 倍 → 16 帧、
    8 帧 4 倍 → 32 帧、命名 / 进度断言；暂停恢复、取消及时性、崩溃重试。
  - 端到端：无音频短片段走「超分 ×2 + 插帧 ×2 + 编码」，断言输出分辨率、
    帧数（12→24）、帧率（1199/50→1199/25）与时长不变、临时目录不泄漏。
- 既有视频用例（插帧关闭）保持不变，`ctest` 默认全绿；真实引擎用例默认不注册
  （`RESR_BUILD_ENGINE_TESTS=OFF`），避免 CI 误启动引擎。

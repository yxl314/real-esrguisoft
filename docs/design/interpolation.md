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
- 插帧引擎：`bin/rife/rife-ncnn-vulkan.exe`，模型目录由所选插帧模型决定
  （默认 `bin/rife/rife-v4.6`，见 §8；`interpolation_model_directory(model)`）；
  插帧模式下引擎未安装或所选模型必需权重缺失时在拆帧前即报错。
- **插帧模型选择**：`rife-v4.6`（通用，默认）/ `rife-anime`（动漫）/
  `rife-HD`（高清）/ `rife-UHD`（超高清）。不同模型目录与必需权重文件不同，
  详见 §8。
- **转场阈值（场景切换检测）**：仅插帧模式生效的可选增强（默认 0 = 关闭）。
  跨场景不做插值（用前一原始帧替代），避免鬼影 / 混合帧；帧数 / 帧率 / 时长
  不变。详见 §7。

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
8. **跨场景保持（可选）**：`Options::m_scene_cuts` 非空时，在重命名 / 拼接
   完成后按 `scene_hold_pairs()` 复制前一原始帧覆盖切点后的插值帧（只替换、
   不增删帧）。详见 §7.3。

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

## 7. 转场阈值（场景切换检测）

插帧在硬切（场景切换）处会用两段无关画面生成混合帧（鬼影）。转场阈值开启
后，切点处的插值帧不生成，改用**前一原始帧的拷贝**替代——只替换输出帧，
**不删帧 / 不加帧**，帧数 / 帧率 / 时长完全不变。

### 7.1 配置与生效范围

- 领域字段：`InterpolationSettings::m_scene_threshold`（`double`，0 = 关闭，
  有效范围 `[0, 1]`）；
  - `clamp_scene_threshold()`：非有限值 → 0；负值 → 0；> 1 → 1；
  - `scene_threshold_enabled()`：插帧开启（倍数 > 1）且阈值 > 0；
  - 设置 dump token：`scene_threshold=` + 两位小数（`0.00` = 关闭）。
- 仅 `VideoProcessingMode::INTERPOLATE` 生效：超分模式拆帧不传阈值
  （`FrameDecoder::Options.m_scene_threshold = 0`），零额外开销。
- UI：视频设置卡「转场阈值」`QDoubleSpinBox`（objectName
  `sceneThresholdSpin`，0.00–1.00 / 步长 0.05 / 两位小数，默认 0.00），仅
  插帧模式展示，`reset_to_defaults()` 归零；提示文案说明帧数 / 帧率 / 时长
  不变。验收钩子 `RESR_UI_SCENE_THRESHOLD=0.35`。

### 7.2 拆帧阶段：检测（`FrameDecoder`）

- `Options::m_scene_threshold > 0` 时，每帧（写出 PNG 之前）用**独立的**
  sws 上下文缩放为 **32×32 GRAY8** 缩略图；与 RGBA 全尺寸转换上下文分开
  缓存，检测关闭时完全不创建。
- 分数：`FrameDecoder::frame_scene_score()` =
  `mean(|cur - prev|) / 255.0`，范围 `[0, 1]`；首帧没有前帧，不产生分数。
- `scores[k]` 是第 k 帧与第 k+1 帧（0 基）之间的分数；`score >= threshold`
  记 cut `k`。`FrameDecoder::scene_cuts_from_scores()` 是纯函数（可单测），
  `Result::m_scene_cuts` 为升序无重复下标；末帧没有后继帧，不会产生 cut。
- 日志（阈值开启时，管线层输出）：`Scene cuts detected: N (threshold=0.35)`。

### 7.3 插帧阶段：跨场景保持（`FrameInterpolator`）

- 拆帧结果 `m_scene_cuts` 透传给 `FrameInterpolator::Options::m_scene_cuts`。
- RIFE 输出布局：原始帧 Fk 位于输出下标 `k×K`（K = 倍数，分批拼接后与整段
  一次插帧逐帧一致）。对 cut k，输出帧 `k×K+1 .. k×K+K-1`（本应生成的
  K−1 个插值帧）替换为输出下标 `k×K` 的拷贝。
- `FrameInterpolator::scene_hold_pairs(input_frames, multiplier, cuts)` 是
  纯函数：越界 / 重复 cut 忽略（`0 <= k <= N-2`，末帧 cut 无效），倍数 ≤ 1
  或输入帧数 ≤ 1 返回空；结果按目标下标升序。
- **执行时机**：全部插帧完成、按 `frame%08d.png` 重命名 / 拼接之后，按 pair
  复制文件覆盖目标帧；失败（源帧缺失 / 复制失败）返回可读错误，不静默。
- 日志：`Applying scene holds: M frame(s) across N cut(s)`。

## 8. 插帧模型选择（rife-v4.6 / anime / HD / UHD）

### 8.1 领域描述表

- 枚举 `InterpolationModel`：`RIFE_V46`（默认）/ `RIFE_ANIME` / `RIFE_HD` /
  `RIFE_UHD`；字段 `InterpolationSettings::m_model`（仅插帧模式生效）。
- `interpolation_model_descriptor(model)` 单一来源：模型目录（相对
  `bin/rife/`）、必需权重文件（相对模型目录）、`tr()` 展示名。

  | 枚举 | 目录 | 必需权重文件 | 展示名 |
  | --- | --- | --- | --- |
  | `RIFE_V46` | `rife-v4.6` | `flownet.param/bin` | RIFE v4.6（通用） |
  | `RIFE_ANIME` | `rife-anime` | `flownet` / `contextnet` / `fusionnet` 各 `param+bin` | RIFE Anime（动漫） |
  | `RIFE_HD` | `rife-HD` | 同上 6 个 | RIFE HD（高清） |
  | `RIFE_UHD` | `rife-UHD` | 同上 6 个 | RIFE UHD（超高清） |

- token 互转：`interpolation_model_to_token()` / `from_token()`（`rife-v4.6` /
  `rife-anime` / `rife-hd` / `rife-uhd`，大小写不敏感，未知回退 v4.6）；
  `all_interpolation_models()` 顺序即 UI 顺序（v4.6 置顶）；
  `interpolation_model_directory(model)` 取代旧无参版本。
- 设置 dump：`interpolation_model=<token>`。

### 8.2 可用性与预校验

- `EngineCatalog::interpolation_available(bin, model)` /
  `interpolation_unavailable_reason(bin, model)`：可执行文件 + 该模型目录 +
  该模型必需权重文件（0 字节不算完整）；错误文案包含模型名与缺失文件路径。
  旧无参接口保留为默认模型 v4.6 的薄封装。
- 视频管线拆帧前的 RIFE 预校验与 `AppController` 开始前校验都使用**所选模型**
  的上述判定，避免拆帧后才发现权重缺失。
- `EngineCatalogInfo::m_interpolation_models` 逐模型下发可用性给视图：
  `m_interpolation_available` 语义保持为「RIFE 引擎本体可用（默认模型齐全）」，
  模型级不可用只禁用对应模型条目。

### 8.3 UI 与管线

- 视频设置卡插帧模式新增「插帧模型」`QComboBox`（objectName
  `interpolationModelCombo`）：userData 承载枚举、默认 v4.6、不可用条目禁用
  并在 tooltip 给出缺失原因；选中的模型不可用时回退 v4.6；超分模式隐藏、
  `reset_to_defaults()` 回默认。
- 验收钩子 `RESR_UI_INTERPOLATION_MODEL=rife-v4.6|rife-anime|rife-hd|rife-uhd`。
- 管线：`FrameInterpolator::Options::m_model_dir` 使用所选模型目录；日志体现
  模型 token：
  `Video processing mode: interpolate (xN, upscale skipped, model=rife-anime, scene_threshold=0.35)`
  与 `Interpolating video frames (interpolation mode, upscale skipped, model=..., ...)`。
- UPSCALE 路径完全不变（插帧设置中的模型 / 阈值被忽略，`m_model` 归一化为
  默认 v4.6、阈值 0）。

## 9. 测试与验收

- 转场阈值（纯逻辑，不启动引擎）：
  - `tests/test_interpolation_batching.cpp`：`FrameDecoder::frame_scene_score`
    边界（空指针 / 全同 / 全反相 / 部分变化）、`scene_cuts_from_scores`
    边界（空 / 全低 / 等值阈值 / 全高 / 单调 / 阈值关闭或非有限 / NaN 分数）；
    `scene_hold_pairs` 边界（×2、×4、首帧 cut、末帧 cut 忽略、重复 / 越界 cut、
    乱序升序、input_frames=1、multiplier≤1、空 cuts）与替换对数量 / 下标不变量；
  - `tests/test_interpolation.cpp`：`clamp_scene_threshold()` 非有限 / 越界 /
    区间内、`scene_threshold_enabled()` 与 `video_processing_mode()` 等价性、
    dump token 两位小数格式、`InterpolationSettings` 默认值（OFF / 0.0）。
- 插帧模型（纯逻辑，不启动引擎）：
  - `tests/test_interpolation.cpp`：描述表（目录 / 必需文件 / 展示名非空、
    v4.6 两个文件、anime/HD/UHD 六文件、未知枚举回退）、token 往返与
    大小写 / 未知回退、`all_interpolation_models()` 顺序、模型目录路径、
    RIFE 预校验（临时 bin 目录构造「模型目录缺失 / 权重缺失」→ 错误含模型名
    与缺失文件）、默认值（v4.6）；
  - `tests/test_engines.cpp`：临时 bin 布局下逐模型可用性（全可用 /
    某模型目录缺失 / 某必需文件缺失 / 0 字节权重 / 删除 UHD 目录只影响 UHD）。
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

## 10. 能力矩阵、上游对齐与真实验收记录

### 10.1 插帧模型能力矩阵（引擎实测）

RIFE ncnn-vulkan 引擎的 `-n <目标帧数>` 只有 **rife-v4 系**模型支持；旧模型传 `-n` 会直接
报错退出（`only rife-v4 model support custom numframe and timestep`）。因此：

| 模型 | 目录 | 必需权重 | `-n` 自定义帧数 | 支持倍数 |
|---|---|---|---|---|
| RIFE v4.6（通用，默认） | `rife-v4.6` | flownet.param/bin | ✅ | ×2 / ×4 |
| RIFE Anime（动漫） | `rife-anime` | flownet+contextnet+fusionnet（6 文件） | ❌ | **仅 ×2** |
| RIFE HD（高清） | `rife-HD` | 同上 6 文件 | ❌ | **仅 ×2** |
| RIFE UHD（超高清） | `rife-UHD` | 同上 6 文件 | ❌ | **仅 ×2** |

实现语义：旧模型不传 `-n`，由引擎按默认 ×2 输出；分批 / 拼接 / 产物帧数校验逻辑不变
（此时倍数恒为 2，-n 省略后引擎输出恰好等于「本批输入 × 2」）。UI 选中旧模型时禁用 ×4
并回退 ×2；管线在拆帧前再次拦截「旧模型 + ×4」，错误信息包含模型名与替代方案
（改用 ×2 或选择 RIFE v4.6）。

### 10.2 与 video2x 的转场阈值对齐

video2x（C++ 重写版）在 `libvideo2x.cpp` 内做场景检测：`--scene-thresh` 取值 0–100（百分比，
默认 100 = 关闭），帧差 `> 阈值` 时**跳过插值**并把上一帧克隆写入各插值槽位（保持前一原始
帧），与本实现的「跨场景保持」语义一致。

本实现为了 UI/单测统一使用 **[0,1] 分数**：分数 = 32×32 灰度缩略图的平均绝对差 / 255，
与 video2x 的全分辨率 RGB 平均绝对差百分比在数值上近似等价（本实现 0.32 ≈ video2x 32%）。
默认 0 = 关闭（video2x 默认 100% = 关闭）；推荐 0.20–0.35（video2x 文档示例 20%）。
对比入口：video2x `--scene-thresh 20` 对应本软件「转场阈值 0.20」。

### 10.3 真实验收记录（lead，2026-11-28）

素材：24 帧 160×90@12fps，前 12 帧 testsrc2 + 后 12 帧 smptebars 硬切拼接
（切点在第 11/12 帧之间，实测场景分数 0.321）。引擎：`rife-ncnn-vulkan` + `rife-anime`。

| 用例 | 参数 | 结果 |
|---|---|---|
| A 转场保持 | ×2，阈值 0.30 | ✅ 输出 48 帧 / 24fps / 2.000s / 160×90；切点后插值帧 f23 与前一原始帧 f22 的 PSNR = **47.89 dB**（仅编码噪声，等于保持帧） |
| B 对照（关闭） | ×2，阈值 0 | ✅ 同规格输出；同一位置 f22/f23 PSNR = **9.28 dB**（跨场景混合帧），且 f23 与 A 的 f23 PSNR = 9.27 dB（内容明显不同） |
| C 旧模型 ×4 拦截 | `rife-anime` ×4，阈值 0.30 | ✅ 拆帧前失败：「插帧模型 RIFE Anime（动漫） 仅支持帧率 ×2（该模型不支持自定义输出帧数）；请改用 ×2 或选择 RIFE v4.6」 |
| D v4.6 ×4 回归 | ×4，阈值 0 | ✅ 输出 96 帧 / 48fps / 2.000s |

阈值敏感性提示：0.35 未命中该硬切（实测分数 0.321），0.30 命中。也就是说转场阈值是
「大于阈值才命中」，按素材差异程度调整；渐变 / 闪白可能误判，建议先用代表性片段试跑。
## 11. UI 入口（2026-11-28 起）

界面已按功能入口重构为侧栏「超分处理 / 插帧处理」双入口（见
`docs/design/ui-redesign-nav-split.md` 与 `docs/design/ui-redesign.md`）：插帧相关控件
（插帧设置 / 插帧模型 / 转场阈值）只在「插帧处理」页展示，超分页不提供插帧入口，
不再有页面内的「处理方式：超分/插帧」下拉（该下拉控件保留为内部状态、仅隐藏）。

领域契约完全不变：`MediaSettings::m_interpolation`（mode/model/scene_threshold）仍是唯一
插帧状态来源，`video_processing_mode()` 仍按 `m_interpolation.m_mode != OFF` 判定
INTERPOLATE；`collect_settings()` 在插帧页写回 `m_kind = VIDEO` 与插帧参数，在超分页把
`m_interpolation` 归一化为 OFF。日志 / dump / 验收钩子语义见 ui-redesign 文档。
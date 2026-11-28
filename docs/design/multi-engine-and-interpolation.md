# 多引擎超分与视频插帧（video2x 核心能力）

本文是多引擎 / 插帧改造的**接口契约**。所有并行分支以此为准，改契约需先改本文件并通知其他分支。

## 1. 目标能力

对标 [video2x](https://github.com/k4yt3x/video2x) 的核心功能：

1. **视频插帧**：RIFE（`rife-ncnn-vulkan`），输出帧率 ×2 / ×4，是**独立功能**（与超分互斥，不做叠加）。
2. **多超分模型**：在 Real-ESRGAN 之外接入 Real-CUGAN、waifu2x、RealSR。

## 2. bin 目录布局

```
bin/
  realesrgan/   realesrgan-ncnn-vulkan.exe  models/            （已入库）
  realcugan/    realcugan-ncnn-vulkan.exe   models-se/ models-pro/
  waifu2x/      waifu2x-ncnn-vulkan.exe     models-cunet/ ...
  realsr/       realsr-ncnn-vulkan.exe      models-DF2K/ ...
  rife/         rife-ncnn-vulkan.exe        rife-v4.6/ ...
```

新引擎目录**不入库**（`.gitignore`），由 `tools/fetch-engines.ps1` / `.sh` 下载。
应用必须容忍引擎缺失：只展示可用模型，缺失引擎在设置页给出安装提示。

## 3. 领域层（`src/domain/mediasettings.h`）

- `EngineFamily`：`REAL_ESRGAN / REAL_CUGAN / WAIFU2X / REAL_SR / RIFE`
- `ModelType`：在原有三项后追加 `REALCUGAN_SE / REALCUGAN_PRO / WAIFU2X_CUNET / REALSR_X4`
- `ModelDescriptor`：静态表，字段含义
  - `m_engine`：归属引擎族
  - `m_engine_model`：传给引擎 `-n` 的值
  - `m_model_directory`：模型目录（相对引擎目录）
  - `m_supported_scales` / `m_default_scale` / `m_default_noise_level` / `m_supports_tta`
- `InterpolationMode`：`OFF / X2 / X4`；`interpolation_multiplier()` 返回 1/2/4
- `VideoProcessingMode`：`UPSCALE / INTERPOLATE`；`video_processing_mode(settings)` 为
  **互斥判定唯一入口**：插帧 OFF ⇒ UPSCALE（超分），插帧 X2/X4 ⇒ INTERPOLATE（跳过超分）
- `MediaSettings::m_interpolation`：插帧设置

> 兼容性约束：`model_file_name()` / `model_default_scale()` 对原有三个
> Real-ESRGAN 模型必须返回与改造前完全一致的值（既有测试与用户配置依赖）。

## 4. 基础设施层

### 4.1 `ExeCommand`（`src/infrastructure/execommand.*`）

- `EngineInfo engine_info(bin, family)`：目录 / 可执行文件 / 是否安装
- `QList<EngineInfo> all_engine_infos(bin)`
- `QString models_directory(bin, ModelType)`
- `QStringList upscale_arguments(EngineFamily, in, out, ModelType, scale, format,
  gpu, tta, tile, threads, models_dir, safe_retry)`
  - REAL_ESRGAN：逐字符等价于旧实现（委托旧 overload）
  - REAL_CUGAN：`-n <降噪> -s <倍数> -c 3 -t -j -m`
  - WAIFU2X：`-n <降噪> -s <倍数> -t -j -m`
  - REAL_SR：`-s 4 -t -j -m`（无 `-n`）
- `QStringList interpolate_arguments(in, out, target_frame_count, gpu, tta, threads, model_dir,
  safe_retry)`：`-i -o -n <目标输出帧数> -f png -g -x -j -m`（RIFE 无 `-t`；`-n` 是**目标总帧数**
  而非倍数，插帧 ×N 时传 `输入帧数 × N`）

### 4.2 `EngineCatalog`（`src/infrastructure/enginecatalog.*`）

只读探测：`detect(bin)` / `available_models(bin)` / `model_available()` /
`interpolation_available()`。UI 与模型层只通过它判断可用性。

### 4.3 `FrameInterpolator`（`src/infrastructure/media/frameinterpolator.*`）

`Result run(exe, Options)` 阻塞执行 RIFE：
输入 PNG 序列目录 → 输出 PNG 序列目录，帧数 = 输入帧数 × multiplier。

- **50 帧/批 + 1 帧重叠**：单批最多处理 50 个"新"输入帧（批输入 = 51 帧，末批为剩余帧），
  每批独立引擎进程（批间由 ExeRunner 冷却），避免单个进程连续处理整段帧触发驱动 TDR
  （A-8 加固扩展到 RIFE）；
- 拼接规则：非首批丢弃第 1 个输出（与上批末帧重复），非末批丢弃末尾 `multiplier-1` 个
  末帧重复帧，末批全部保留 → 总帧数 = 输入帧数 × multiplier；
- 分批规划/拼接为纯函数（`plan_batches()` / `batched_frame_count()`），单测覆盖边界；
- 要求：进度回调、取消检查、产物帧数校验、失败原因可读。

## 5. 视频管线（`src/model/videoprocessservice.cpp`）

超分与插帧是**两个独立功能，互斥执行**（一次任务只做其中一种，与 video2x 的功能划分一致）：

```
UPSCALE（插帧关闭）：  探测 → 拆帧(PNG) → 超分（所选模型/引擎）→ 重新编码
INTERPOLATE（插帧开启）：探测 → 拆帧(PNG) → 插帧（RIFE）→ 重新编码（不做超分）
                                              ↑ 输出帧率 = 原帧率 × 倍数，分辨率不变
```

- UPSCALE：行为与改造前完全一致（SR → 编码）。
- INTERPOLATE：**跳过整个超分阶段**（不校验超分引擎/模型、不生成超分中间目录），
  编码分辨率 = 源分辨率，编码帧率 = 原帧率 × 倍数，帧数 = 原帧数 × 倍数，时长不变。
- 进度分配建议：UPSCALE 拆帧 10% / 超分 75% / 编码 15%；
  INTERPOLATE 拆帧 15% / 插帧 75% / 编码 10%。
- 取消、暂停、崩溃重试语义与现有一致。
- RIFE 长序列按 50 帧/批 + 1 帧重叠分批调用（A-8 同类 TDR 加固），批间由 ExeRunner 冷却。

## 6. 视图 / 控制器

- `BasicSettingsPanel`：模型下拉按引擎分组；只列出 `EngineCatalog::available_models()`
  中的模型（可在末尾提示「未安装引擎」）；缩放下拉按 `ModelDescriptor` 过滤。
- `VideoSettingsGroup`（或新增卡片）：「处理方式：超分 / 插帧」二选一（独立功能入口）；
  插帧模式下隐藏/禁用模型与放大倍数，只展示帧率倍数（×2 / ×4）与
  「输出帧率 = 原帧率 × N、分辨率不变、插帧模式不做超分」提示。
- `MainWindow::collect_settings()` 汇总 `MediaSettings::m_interpolation`。
- i18n：所有新文案走 `tr()`，`retranslate_ui()` 重建条目且保留当前选择。

## 7. 测试与验收

- 单元：`tests/test_engines.cpp`（模型表 / 参数矩阵 / 可用性探测）、
  `tests/test_interpolation.cpp`（枚举 / 参数 / 帧数换算）。
- 集成：视频短片段分别跑「超分」「插帧」两种模式（互斥），校验输出分辨率 / 帧率 / 帧数 / 时长。
- 引擎/驱动验证纪律见 `docs/design/agent-verification-rules.md`（子 agent 不运行软件本体与真实引擎）。
- 双端：Windows（MSYS2 UCRT64 + Qt 6.12）与 Ubuntu（系统 Qt 6.10 + FFmpeg dev）。



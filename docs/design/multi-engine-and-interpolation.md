# 多引擎超分与视频插帧（video2x 核心能力）

本文是多引擎 / 插帧改造的**接口契约**。所有并行分支以此为准，改契约需先改本文件并通知其他分支。

## 1. 目标能力

对标 [video2x](https://github.com/k4yt3x/video2x) 的核心功能：

1. **视频插帧**：RIFE（`rife-ncnn-vulkan`），输出帧率 ×2 / ×4，可与超分叠加。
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
- `QStringList interpolate_arguments(in, out, multiplier, gpu, tta, threads, model_dir,
  safe_retry)`：`-i -o -n <倍数> -f png -g -x -j -m`（RIFE 无 `-t`）

### 4.2 `EngineCatalog`（`src/infrastructure/enginecatalog.*`）

只读探测：`detect(bin)` / `available_models(bin)` / `model_available()` /
`interpolation_available()`。UI 与模型层只通过它判断可用性。

### 4.3 `FrameInterpolator`（`src/infrastructure/media/frameinterpolator.*`）

`Result run(exe, Options)` 阻塞执行 RIFE：
输入 PNG 序列目录 → 输出 PNG 序列目录，帧数 ×multiplier。
要求：进度回调、取消检查、产物帧数校验、失败原因可读。

## 5. 视频管线（`src/model/videoprocessservice.cpp`）

```
探测 → 拆帧(PNG) → [超分（按所选模型/引擎）] → [插帧（可选）] → 重新编码
                                                     ↑ 输出帧率 = 原帧率 × 倍数
```

- 插帧关闭时：行为与改造前完全一致（SR → 编码）。
- 插帧开启时：SR 之后执行插帧，编码阶段使用 `frames × multiplier` 的帧率与帧数。
- 进度分配建议：拆帧 10% / 超分 60% / 插帧 20% / 编码 10%。
- 取消、暂停、崩溃重试语义与现有一致。

## 6. 视图 / 控制器

- `BasicSettingsPanel`：模型下拉按引擎分组；只列出 `EngineCatalog::available_models()`
  中的模型（可在末尾提示「未安装引擎」）；缩放下拉按 `ModelDescriptor` 过滤。
- `VideoSettingsGroup`（或新增卡片）：插帧下拉「关闭 / 帧率 ×2 / 帧率 ×4」，
  仅视频模式可用；提示输出帧率。
- `MainWindow::collect_settings()` 汇总 `MediaSettings::m_interpolation`。
- i18n：所有新文案走 `tr()`，`retranslate_ui()` 重建条目且保留当前选择。

## 7. 测试与验收

- 单元：`tests/test_engines.cpp`（模型表 / 参数矩阵 / 可用性探测）、
  `tests/test_interpolation.cpp`（枚举 / 参数 / 帧数换算）。
- 集成：视频短片段分别跑「超分」「插帧」「超分+插帧」，校验输出帧率与帧数。
- 双端：Windows（MSYS2 UCRT64 + Qt 6.12）与 Ubuntu（系统 Qt 6.10 + FFmpeg dev）。

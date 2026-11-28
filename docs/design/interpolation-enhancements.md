# 插帧增强规格：转场阈值 + 插帧模型选择

状态：待实现（task-9 / task-10）。本文件是给实现 agent 的**契约规格**，实现完成后由实现者
补充「实现说明」章节并同步 `docs/design/interpolation.md`。

## 1. 背景与目标

当前插帧模式（`VideoProcessingMode::INTERPOLATE`）配置只有：

- 处理方式：超分 / 插帧（互斥）；
- 插帧倍数：×2 / ×4；
- 全局高级参数里沿用 GPU 设备、线程数 `-j`；
- RIFE 模型固定为 `rife-v4.6`；50 帧/批 + 1 帧重叠（防 TDR）。

本次新增两项**仅插帧模式生效**的配置：

1. **转场阈值（场景切换检测）**：跨场景不做插值，避免鬼影/混合帧；
2. **插帧模型选择**：`rife-v4.6` / `rife-anime` / `rife-HD` / `rife-UHD`。

约束：两项都不得破坏既有不变量——插帧模式输出**帧数 = 输入帧数 × 倍数**、帧率 = 原帧率 ×
倍数、时长不变；不得引入第二套「处理方式」状态；不得改 CMakeLists（不新增源文件，逻辑放进
现有文件）；不得运行软件本体/GUI/真实引擎（验收由 lead 负责）。

## 2. 领域模型（src/domain/mediasettings.h/.cpp）

### 2.1 转场阈值

- `InterpolationSettings` 新增字段：
  ```cpp
  // 0 = 关闭；有效范围 [0.0, 1.0]；仅在插帧模式生效
  double m_scene_threshold = 0.0;
  ```
- 新增纯函数（可单测）：
  - `double clamp_scene_threshold(double v)`：非有限/越界 → 回退 0.0；`[0,1]` 内 clamp；
  - `bool scene_threshold_enabled(const InterpolationSettings &)`：
    `video_processing_mode(settings)==INTERPOLATE && m_scene_threshold > 0.0`。
- 设置 dump token：`scene_threshold=` + 两位小数（0.00 表示关闭）。

### 2.2 插帧模型

- 新增枚举：
  ```cpp
  enum class InterpolationModel { RIFE_V46, RIFE_ANIME, RIFE_HD, RIFE_UHD };
  ```
- `InterpolationSettings` 新增字段：`InterpolationModel m_model = InterpolationModel::RIFE_V46;`
- 描述表（纯函数 `interpolation_model_descriptor(InterpolationModel)`）：

  | 枚举 | 目录 | 必需权重文件 | 展示名（tr） |
  |---|---|---|---|
  | RIFE_V46 | `rife-v4.6` | `flownet.param`、`flownet.bin` | RIFE v4.6（通用） |
  | RIFE_ANIME | `rife-anime` | `flownet.param/bin`、`contextnet.param/bin`、`fusionnet.param/bin` | RIFE Anime（动漫） |
  | RIFE_HD | `rife-HD` | 同上 6 个 | RIFE HD（高清） |
  | RIFE_UHD | `rife-UHD` | 同上 6 个 | RIFE UHD（超高清） |

- token 互转与遍历：`interpolation_model_to_token/from_token`（`rife-v4.6` / `rife-anime` /
  `rife-hd` / `rife-uhd`）、`all_interpolation_models()`（顺序即 UI 顺序，默认 v4.6 置顶）。
- `interpolation_model_directory()` 改为 `interpolation_model_directory(InterpolationModel)`；
  更新全部调用点（`EngineCatalog`、`VideoProcessService`、测试）。旧无参版本删除。

## 3. 媒体层

### 3.1 转场检测（src/infrastructure/media/framedecoder.h/.cpp）

- `FrameDecoder::Options` 新增：`double m_scene_threshold = 0.0;`（0 = 关闭，不计算）。
- `FrameDecoder::Result` 新增：`QList<int> m_scene_cuts;`——元素 `k` 表示「第 k 帧与第 k+1 帧
  （0 基）之间是场景切换」，只在阈值开启时收集。
- 检测算法（在解码循环内、写出 PNG 之前；复用/新增 sws 上下文，不得明显拖慢解码）：
  1. 每帧缩放为 32×32 `AV_PIX_FMT_GRAY8` 缩略图；
  2. `score = mean(|cur - prev|) / 255.0`，范围 [0,1]，首帧无 prev 不产生分数；
  3. `score >= threshold` → 记录 cut（k = 前一帧的 0 基下标）。
- 纯函数（放 `framedecoder.h` 静态函数，便于单测）：
  - `double frame_scene_score(const unsigned char *cur, const unsigned char *prev, int pixels);`
  - `QList<int> scene_cuts_from_scores(const QList<double> &scores, double threshold);`
- 日志：`Scene cuts detected: N (threshold=0.35)`（阈值开启时）。

### 3.2 跨场景保持（src/infrastructure/media/frameinterpolator.h/.cpp）

- `FrameInterpolator::Options` 新增：`QList<int> m_scene_cuts;`（原始帧下标，已排序去重，可空）。
- 纯函数（静态，便于单测）：
  ```cpp
  struct SceneHoldPair { int m_destination; int m_source; };
  QList<SceneHoldPair> scene_hold_pairs(int input_frames, int multiplier,
                                        const QList<int> &scene_cuts);
  ```
  语义：对每个 cut `k`，输出帧 `k*multiplier + 1 .. k*multiplier + multiplier-1` 替换为
  `k*multiplier` 的拷贝（保留前一个原始帧，不产生跨场景混合帧）；索引越界/重复 cut 忽略。
- 执行时机：**全部插帧完成、重命名 frame%08d.png 之后**（分批拼接不受影响），按
  `scene_hold_pairs()` 复制文件覆盖目标帧；失败时报错（不静默）。
- 日志：`Applying scene holds: M frame(s) across N cut(s)`。

## 4. 视频管线（src/model/videoprocessservice.cpp）

- 插帧模式拆帧前：
  - `decode_options.m_scene_threshold = clamp_scene_threshold(...)`（仅 INTERPOLATE 模式，否则 0）；
  - RIFE 预校验改为「所选模型目录 + 该模型必需权重文件」，错误信息包含模型名与缺失文件；
- 拆帧后把 `decoder_result.m_scene_cuts` 传给 `FrameInterpolator::Options`；
- `interpolation_options.m_model_dir` 使用所选模型目录；
- 日志：`Video processing mode: interpolate (xN, upscale skipped, model=rife-v4.6,
  scene_threshold=0.35)`；
- UPSCALE 路径行为完全不变。

## 5. 控制器 / 视图

### 5.1 引擎目录信息（src/view/enginecataloginfo.h、AppController）

- `EngineCatalogInfo` 新增每个插帧模型的可用性列表：
  ```cpp
  struct InterpolationModelInfo {
      InterpolationModel m_model = InterpolationModel::RIFE_V46;
      bool m_available = false;
      QString m_reason;   // 引擎未安装 / 模型目录或权重缺失（含具体路径）
  };
  QList<InterpolationModelInfo> m_interpolation_models;
  ```
- `AppController` 用 `EngineCatalog` 逐个探测填充；`m_interpolation_available` 语义保持为
  「RIFE 引擎本体可用」，供现有「插帧选项是否可选」判断；模型级不可用只禁用对应模型条目。
- `EngineCatalog` 新增：
  - `bool interpolation_available(const QString &bin_dir, InterpolationModel model);`
  - `QString interpolation_unavailable_reason(const QString &bin_dir, InterpolationModel model);`
  - 旧无参接口保留为「默认模型（v4.6）」的薄封装或直接更新调用点（二选一，保持单一实现）。

### 5.2 视频设置卡（src/view/panels/videosettingsgroup.h/.cpp）

仅在**插帧模式**显示两行新控件（超分模式隐藏；图片模式整卡隐藏逻辑不变）：

1. 「插帧模型」`QComboBox`（objectName `interpolationModelCombo`）：
   - 4 个条目用 userData 承载 `InterpolationModel`；不可用条目 `item->setEnabled(false)` +
     tooltip 写原因；默认 v4.6；
   - `retranslate_ui()` 重建条目并保留当前选择。
2. 「转场阈值」`QDoubleSpinBox`（objectName `sceneThresholdSpin`）：
   - 范围 0.00–1.00、步长 0.05、两位小数、宽度与现有控件协调；
   - 0.00 = 关闭（默认）；tooltip：0=关闭、推荐 0.30～0.40、越大命中越少；
   - `reset_to_defaults()` 归零。

- 新增 getter：`InterpolationModel interpolation_model() const; double scene_threshold() const;`
- 提示文案（`m_interpolation_hint` 或新增 hint）说明：转场阈值在场景切换处不生成插值帧
  （以保持帧替代，帧数/帧率/时长不变）。
- 模型可用性下发：`set_interpolation_availability(bool, reason)` 扩展或新增
  `set_interpolation_models(const QList<EngineCatalogInfo::InterpolationModelInfo> &)`；
  选中模型不可用时回退 v4.6（若 v4.6 也不可用则保持引擎不可用逻辑）。
- `RESR_UI_*` 验收钩子（mainwindow.cpp 现有 debug hooks）：
  - `RESR_UI_INTERPOLATION_MODEL=rife-v4.6|rife-anime|rife-hd|rife-uhd`；
  - `RESR_UI_SCENE_THRESHOLD=0.35`；设置 dump 增加
    `interpolation_model=<token>` 与 `scene_threshold=%.2f`。

### 5.3 收集设置（mainwindow.cpp `collect_settings()`）

- 仅视频 + 插帧模式：`m_mode` 来自「插帧设置」、`m_model` 来自「插帧模型」、
  `m_scene_threshold` 来自「转场阈值」；否则 `m_model` 取默认 v4.6、阈值取 0。

## 6. 测试要求（只跑 ctest，不跑真实引擎）

在现有已注册测试文件内补充（不新增测试文件，避免改 CMake）：

- `tests/test_interpolation_batching.cpp`：
  - `scene_cuts_from_scores`：空/全低/等值阈值/全高/单调；
  - `scene_hold_pairs`：×2、×4、首帧 cut、末帧 cut（k=N-1 忽略）、重复/越界 cut；
  - 边界：input_frames=1、multiplier=2/4、cuts 为空。
- `tests/test_interpolation.cpp`：
  - 插帧模型描述表（目录/必需文件/展示名非空、token 往返、all 顺序）；
  - 转场阈值 clamp 与 `scene_threshold_enabled`；
  - `interpolation_model_directory(InterpolationModel)` 路径；
  - RIFE 预校验：临时目录构造「模型目录缺失/权重缺失」→ 错误信息包含模型名；
  - 设置默认值（v4.6 / 0.0）。
- `tests/test_engines.cpp`（若合适）：`EngineCatalog::interpolation_available(bin, model)`
  对临时 bin 目录的每模型判定（复用既有 fake engine/临时目录写法）。
- 所有新增 UI 文案用 `tr()`，i18n 由 lead 在集成时统一 lupdate/lrelease。

## 7. 验收方式（lead 负责）

1. GUI 截图：`RESR_UI_PAGE=video RESR_UI_PROCESSING_MODE=interpolate
   RESR_UI_INTERPOLATION_MODEL=rife-anime RESR_UI_SCENE_THRESHOLD=0.35` →
   截图确认「插帧模型」「转场阈值」行；dump 校验两字段；超分模式确认两行隐藏；
2. 真实引擎（小样本）：用 ffmpeg 生成带硬切的短视频（两段不同画面拼接），
   `RESR_TEST_ENGINE=1` 跑插帧 ×2 + 阈值 0.35 →
   校验输出帧数=输入×2、fps×2、时长不变，且切换点后的插值帧等于前一原始帧（无跨场景混合）；
3. 插帧模型切换：分别用 rife-anime 跑一次小样本，确认引擎参数 `-m` 指向对应目录且产物正常；
4. 双端构建/ctest 与文档一致性检查。

## 8. 已知风险 / 禁止事项

- 不得改变 UPSCALE 路径任何行为；不得影响 50 帧/批分批与跨进程 gate；
- 场景保持只做「替换输出帧」，不得删帧/加帧（帧数数学必须保持）；
- 不得在单测中启动真实引擎或 GUI；不得修改 CMakeLists、不新增源文件；
- 必须 rebase 到最新 master 后提交，中文提交信息，完成后汇报改动/证据/风险。

## 9. 实现说明（task-9 / task-10）

状态：已实现（分支 `feat/interp-scene-model`，task-9 / task-10 各一个独立提交），
实现细节与测试覆盖同步到 [interpolation.md](interpolation.md) §7 / §8 / §9 与
[engines.md](engines.md) §5。

- task-9（转场阈值）：
  - domain：`m_scene_threshold`、`clamp_scene_threshold()`、
    `scene_threshold_enabled()`、`scene_threshold_dump_value()`（dump 两位小数
    单一来源，0.00 = 关闭）；
  - 拆帧：`FrameDecoder::Options.m_scene_threshold` / `Result.m_scene_cuts`，
    32×32 GRAY8 缩略图（独立 sws 缓存，关闭时零开销）+ 纯函数
    `frame_scene_score()` / `scene_cuts_from_scores()`；
  - 插帧：`FrameInterpolator::Options.m_scene_cuts` + `scene_hold_pairs()`，在
    分批拼接 / 重命名完成后复制前一原始帧覆盖切点后插值帧（失败返回错误，
    不静默）；
  - 管线：仅 INTERPOLATE 传阈值与 cuts，日志
    `Scene cuts detected: N (threshold=x.xx)`；UPSCALE 路径不变；
  - UI：`sceneThresholdSpin`（0.00–1.00 / 步长 0.05 / 两位小数，默认关闭）、
    `RESR_UI_SCENE_THRESHOLD`、dump `scene_threshold=%.2f`。
- task-10（插帧模型选择）：
  - domain：`InterpolationModel` + 描述表 + token 互转 +
    `all_interpolation_models()` + `interpolation_model_directory(model)`；
  - `EngineCatalog` 逐模型可用性（原因含模型名与缺失文件），旧无参接口保留为
    默认 v4.6 的薄封装；
  - 管线预校验 / 模型目录 / 日志使用所选模型；UPSCALE 路径不变；
  - `EngineCatalogInfo::m_interpolation_models` 逐模型下发、`AppController`
    填充；`interpolationModelCombo`（不可用条目禁用 + tooltip 原因，回退 v4.6）、
    `RESR_UI_INTERPOLATION_MODEL`、dump `interpolation_model=<token>`。
- 测试：纯逻辑用例加入 `tests/test_interpolation.cpp`、
  `tests/test_interpolation_batching.cpp`、`tests/test_engines.cpp`（不新增
  测试 / 源文件，未改 CMakeLists）。
- 与规格的差异（最小合理调整）：
  - `scene_threshold_enabled(const InterpolationSettings &)` 的入参不含媒体
    种类，实现为「插帧倍数 > 1 且阈值 > 0」，语义等价于「视频设置经
    `video_processing_mode()` 判定为插帧模式且阈值 > 0」；管线仍先用
    `video_processing_mode()` 分流；
  - `interpolation_model_directory()` 旧无参版本删除后，为编译通过同步更新了
    `tests/test_i18n.cpp` 中的一行旧调用点（不在任务写作用域清单内）。

## 11. 实现补充：旧模型只支持 ×2（真实验收发现）

真实验收时发现 RIFE 引擎报错 `only rife-v4 model support custom numframe and timestep`：
`-n`（自定义输出帧数，分批/倍数机制依赖它）只有 rife-v4 系模型支持，`rife-anime` /
`rife-HD` / `rife-UHD` 只能按引擎默认 ×2 输出。已按下述方式适配并补充测试：

- domain：`InterpolationModelDescriptor::m_supports_custom_frame_count`（v4.6 true；
  anime/HD/UHD false）+ `interpolation_model_supports_custom_frame_count()` /
  `interpolation_model_max_multiplier()`（4 / 2）；
- `FrameInterpolator::Options::m_custom_frame_count`：false 时参数构造省略 `-n`
  （传 0），按引擎默认 ×2 输出；分批 / 拼接 / 产物帧数校验逻辑不变（倍数恒为 2）；
- `VideoProcessService`：拆帧前拦截「旧模型 + ×4」，错误含模型名与替代方案；
- UI：选中旧模型时禁用 ×4 条目（tooltip 说明）并把当前 ×4 回退 ×2；插帧提示追加
  「当前插帧模型不支持自定义输出帧数，仅支持帧率 ×2。」
- 测试：`test_interpolation.cpp` 增加描述表能力断言与
  `interpolation_model_multiplier_capability()`（含越界枚举回退 v4.6 能力）；
- 真实引擎验收（详见 `docs/design/interpolation.md` §10.3）：anime ×2 转场保持
  成功、anime ×4 被预检拦截、v4.6 ×4 回归成功。
## 12. 后续 UI 整合

插帧相关控件已随 UI 双入口改造（task-11，见 `docs/design/ui-redesign-nav-split.md`）
收敛到侧栏「插帧处理」页；本文档 §1 中「处理方式：超分/插帧（互斥）」的界面下拉已移除
（控件保留为内部状态、不再展示），领域层 `video_processing_mode()` 契约不变。
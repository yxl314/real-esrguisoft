# UI 改造实现说明：侧边栏「超分处理 / 插帧处理」双入口

状态：已实现（task-11，分支 `feat/nav-split`）。规格契约见
[ui-redesign-nav-split.md](ui-redesign-nav-split.md)；插帧语义与领域契约见
[interpolation.md](interpolation.md)、[multi-engine-and-interpolation.md](multi-engine-and-interpolation.md)。
本文记录实现落点、状态语义、验收钩子兼容映射与已知风险，供 lead 截图验收与后续维护。

## 1. 结构总览

- 侧栏四个入口（顺序固定）：**超分处理 → 插帧处理 → 设置 → 关于**，默认选中超分处理。
  - 导航 id：`upscale` / `interpolate` / `settings` / `about`（两个处理入口与
    `RESR_UI_NAV` 取值一致）；
  - 图标复用现有 IconProvider / Lucide 资源，不新增资源文件：超分处理 `sparkles`
    （增强 / 清晰），插帧处理 `film`（帧序列），设置 `settings`，关于 `info`；
  - 选中态 / 折叠态 / 悬停提示沿用 SidebarNav 现有绘制逻辑。
- **两个处理入口共用同一个工作台页**（`PAGE_WORKBENCH`，`QStackedWidget` 不新增页）：
  切入口只调整控件可见性与模式状态，不重建控件，因此两页输入互不重置。
  设置 / 关于页行为不变（不改变当前处理入口状态，返回工作台时回到原入口）。
- 页内 `FunctionModeGroup`（图片处理 / 视频处理）只在超分处理页保留；插帧处理页
  整体隐藏并强制视频。

## 2. 入口语义矩阵

| 维度 | 超分处理页（NAV_UPSCALE） | 插帧处理页（NAV_INTERPOLATE） |
| --- | --- | --- |
| 媒体类型 | 页内图片 / 视频切换可见、可用 | 隐藏，强制视频（`m_kind = VIDEO`） |
| 处理方式 | 恒 `UPSCALE`（`m_interpolation = OFF`） | 恒 `INTERPOLATE`（`m_interpolation = ×2/×4`） |
| 模型 / 放大倍数（基本设置卡） | 可见可用 | 隐藏并禁用（显示「插帧模式不做超分」提示） |
| 「处理方式」行（视频设置卡） | **始终隐藏**（不再提供超分 / 插帧下拉） | **始终隐藏**（由入口决定，控件与 tr 文案保留） |
| 插帧设置 / 插帧模型 / 转场阈值 | 始终隐藏（此页不做插帧） | 展示；引擎 / 模型不可用时禁用并给出原因 |
| 编码格式 / 编码质量 | 视频媒体类型时可见；图片时整卡隐藏（原逻辑） | 可见（插帧输出仍需重新编码） |
| 页头标题 | 超分处理 | 插帧处理 |
| 页头副标题 | 图片：`图片超分 · 保持原始构图 · 输出原格式`；视频：`视频超分 · 重新编码 · 保留原音轨` | `帧率 ×2/×4 · 原分辨率 · 保留原音轨` |
| 页头图标 | 按媒体类型 `image` / `video` | `film` |
| 模式行提示 | 原有「选择或拖入…即可开始」 | 「选择或拖入视频…即可开始」（批量时强调文件夹） |
| 页内插帧提示 | — | 输出帧率 = 原帧率 ×倍数、转场阈值说明、**不做超分**、
「如需更高分辨率，请先使用超分处理，再处理插帧」 |
| 拖拽 / 空状态 | 沿用图片 / 视频语义 | 强制视频语义（「拖入视频」） |

## 3. 状态与切换

- 状态单一来源仍在 `MainWindow` + 各面板：
  - `m_current_nav`：当前处理入口（`upscale` / `interpolate`），设置 / 关于页不改变它；
  - `m_upscale_media_kind`：超分处理页页内保存的媒体类型（图片 / 视频）；
    插帧页强制视频且**不覆盖**该状态，从插帧页返回超分页时恢复；
  - `m_current_media_kind` / `m_image_basic` / `m_video_basic`：沿用既有图片 / 视频
    基本设置分别保存逻辑；
  - 插帧参数（×2/×4、插帧模型、转场阈值）与编码参数由视频设置卡控件自身持有。
- `MainWindow::apply_workbench_entry()` 在切入口时统一收敛：
  1) `VideoSettingsGroup::set_workbench_entry(入口处理方式)`；
  2) 插帧页 `FunctionModeGroup` 隐藏 + 强制视频；超分页恢复页内媒体类型；
  3) 基本设置卡按入口设置 `set_processing_mode()`（插帧页隐藏模型 / 倍数）；
  4) 刷新页头与模式行提示。
- 「恢复默认设置」（F5 / 设置页按钮）：媒体类型回图片、入口回超分处理页、
  模型 / 倍数 / 编码 / 插帧参数（×2、v4.6、阈值 0）全部回默认；在设置 / 关于页
  触发时不切走当前页面，只复位入口状态（返回工作台即为超分处理页）。
- 任务运行中（busy）：禁止切换处理入口（与旧版禁止切图片 / 视频一致），但允许
  从设置 / 关于页回到工作台以便暂停 / 停止。

## 4. 收集语义（`MediaSettings`）

`MainWindow::collect_settings()`：

| 入口 | `m_kind` | `m_interpolation` |
| --- | --- | --- |
| 超分处理页 | 页内媒体类型（图片 / 视频） | `m_mode = OFF`、阈值 0、模型归一 v4.6 |
| 插帧处理页 | `VIDEO`（显式兜底，不依赖页内控件残留） | `m_mode = ×2/×4`（所选倍数）、`m_model` 所选模型、`m_scene_threshold` 所选阈值 |

- 领域契约不变：`video_processing_mode()` 仍是唯一判定入口（插帧开启 ⇒
  `INTERPOLATE` 跳过超分，否则 `UPSCALE`）；视图不新增第二套持久化处理方式状态。
- 插帧引擎缺失时，插帧处理页仍按所选倍数写回插帧语义（不静默降级为超分）：
  开始处理时由 `AppController::validate_start_request()` 按
  `video_processing_mode() == INTERPOLATE` 校验 RIFE 引擎 / 模型权重并给出明确错误，
  避免「用户点插帧却跑了超分」。
- 批次（单文件 / 批量）语义不变，批量视频插帧仍可用。

## 5. 验收钩子（与旧脚本兼容）

- 新增：`RESR_UI_NAV = upscale|interpolate` 直接选中对应处理入口；
- 旧钩子映射（优先级从高到低）：
  - `RESR_UI_PAGE = image|video` → 超分处理页 + 对应媒体类型；`settings|about`
    行为不变；
  - `RESR_UI_PROCESSING_MODE = upscale` → 超分处理页；`= interpolate` → 插帧处理页；
  - `RESR_UI_INTERPOLATION = off` → 超分处理页；`= x2|x4` → 插帧处理页并选择倍数；
  - `RESR_UI_INTERPOLATION_MODEL` / `RESR_UI_SCENE_THRESHOLD` 仍作用于插帧页控件；
  - `RESR_UI_MODEL` / `RESR_UI_IMAGE_TYPE` / `RESR_UI_BATCH` / `RESR_UI_SHOT` 等不变。
- 设置 dump（`RESR_UI_DUMP_SETTINGS`）新增 `nav=upscale|interpolate`（当前入口，
  非翻译 token）；其余键（`kind` / `processing_mode` / `interpolation_mode` /
  `interpolation_model` / `scene_threshold` / `image_type` / `engine` / `model` /
  `scale_factor` / `video_encoding` / `video_quality` / `process_mode`）保持不变，
  `processing_mode` 仍由 `video_processing_mode()` 推导。

## 6. 旧插帧模型 ×4 限制

- `interpolation_model_supports_custom_frame_count()` /
  `interpolation_model_max_multiplier()` 的判定保留在 `VideoSettingsGroup`：
  旧模型（`rife-anime` / `rife-HD` / `rife-UHD`）不支持引擎 `-n`，插帧页选中这些
  模型时 ×4 条目仍禁用并回退 ×2，插帧提示追加「仅支持帧率 ×2」；切换到
  `rife-v4.6` 后恢复 ×4。该逻辑与改造前一致，改造未触碰领域 / 管线。

## 7. i18n 处理

- 新增 / 修改文案全部走 `tr()`：「超分处理」「插帧处理」「帧率 ×2/×4 · 原分辨率 ·
  保留原音轨」「图片超分 · 保持原始构图 · 输出原格式」「视频超分 · 重新编码 ·
  保留原音轨」「选择或拖入视频即可开始」等。
- 「处理方式」行只在布局上隐藏，**未删除**代码中的 tr 字符串与组合框控件，
  保证 `tests/test_i18n.cpp` 的翻译源断言与旧验收脚本继续成立；旧文案的
  lupdate / lrelease 与新增文案补译由 lead 合并后统一处理，本分支不改
  `resources/i18n/**`。
- `tests/test_i18n.cpp` 仅做一处健壮性修正：读取 `app_en.ts` 后统一 CRLF → LF 再
  匹配多行源串（Windows `core.autocrlf=true` 的工作区行尾不再影响校验）。

## 8. 实现文件

- `src/view/mainwindow.{h,cpp}`：侧栏四入口、入口解析 / 收敛、页头、模式提示、
  恢复默认、收集语义、`RESR_UI_NAV` 与旧钩子映射、dump `nav`；
- `src/view/panels/videosettingsgroup.{h,cpp}`：入口锁定处理方式、隐藏「处理方式」
  行、按入口渲染插帧三行、插帧两步提示、引擎可用性不再回退处理方式；
- `src/view/widgets/sidebar_nav.*`：未改（通用 add_item 已满足）；
- `tests/test_i18n.cpp`：仅上述行尾归一化；`docs/design/ui-redesign.md`：本文。

## 9. 与既有文档的差异 / 风险

- [interpolation.md](interpolation.md) §7.1「UI：视频设置卡转场阈值…」与
  [interpolation-enhancements.md](interpolation-enhancements.md) §5.2 描述的
  「处理方式」下拉已由侧栏入口取代（控件保留但隐藏）；钩子与收集语义未变，
  插帧管线 / 领域契约完全未动。旧文档待 lead 合并后统一更新。
- 编码格式 / 质量是两页共用的同一组控件（工作台共用一套视频设置卡）：
  切入口不重置，但两页不分别保存不同的编码值；如后续要求每页独立记忆，
  可在 `MainWindow` 增加按入口保存 / 恢复的少量状态。
- 插帧引擎缺失时插帧页保持插帧入口语义并禁用相关行，开始处理时由控制器报
  「插帧不可用」错误（错误文案仍按旧「处理方式：插帧」表述，属控制器文案，
  本任务未改动）。
- 无法在 agent 侧启动 GUI 截图：所有可见性 / 选中态结论待 lead 用
  `RESR_UI_NAV` / 旧钩子 + `RESR_UI_SHOT` / `RESR_UI_DUMP_SETTINGS` 截图验收。

## 10. 构建与测试证据（本分支）

- 配置 / 构建：`cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 -DRESR_BUILD_TESTS=ON` +
  `cmake --build build-win -j 8`：0 error；改动文件重编译 0 warning；
- `ctest --test-dir build-win --output-on-failure`：**8/8 通过**。

# UI 打磨规格（基于 ui-critic 报告）

状态：**已实现（task-12，分支 `feat/ui-polish`）**。本文档是规格契约；实现说明 /
验收钩子 / 偏差记录见文末「§5 实现说明」。lead 需做截图 / 回归 / 打包验收。

## 1. 目标

在不改变「侧栏四入口 + 两页」信息架构的前提下，修复批评报告中的 P0 可用性问题，并落实
高价值 P1 文案/交互改进；不允许引入新的重复表达或更长提示。

## 2. 必做项（P0）

### P0-1 插帧页去掉空卡与无效控件（价值）

- 「插帧处理」入口下隐藏整个「基本设置」卡（该卡在此页已无任何控件，只剩一句与页头/
  卡内提示重复的说明）；保留控件与 tr 字符串，仅按入口 setVisible(false)。切回超分页恢复。
- 「高级参数」折叠卡在插帧入口下隐藏 **图块大小** 与 **TTA 模式** 两行（插帧管线不使用：
  TTA 被强制 false、图块参数根本不传给 RIFE），其余（输出格式 / GPU / 线程数）保留。
  超分页三行行为不变；图片页 TTA/图块保留。
- 验收：中英文截图——插帧页右栏首卡=视频设置；展开高级参数只剩 输出格式/GPU/线程数；
  dump 与处理行为不变；超分页/图片页不回归。

### P0-2 「开始处理」可见化

- 处理进度卡的主操作从「纯图标」改为「图标 + 文字」的 PRIMARY 按钮：
  空闲「开始处理」、运行中「暂停」/「继续」、完成/失败后回到「开始处理」；停止按钮只在
  忙碌（运行/暂停）时出现。保留 Ctrl+Enter / Ctrl+Shift+X 快捷键与现有 tooltip。
- 保持 ProgressPanel 的公开 API/信号不变（只改内部视图组装），不破坏 controller 接线。
- 验收：截图（空闲/中文、英文）+ 代码检查；ctest 不变。

### P0-3 跨入口切换不再清空/弹窗（状态保持）

- 现状：插帧页选好视频后点「超分处理」，工作台强制切回图片模式，controller 判定输入类型
  不匹配 → 清空输入并弹「已清除与当前模式不匹配的输入」。
- 目标：入口切换尽量保持输入与处理中不误清：
  - 切到「超分处理」时，若当前已有输入且其类型为视频，则超分页自动切到「视频处理」
    （而不是默认图片），输入保留、不弹窗；
  - 切到「插帧处理」时若当前输入为图片：不弹窗（避免中断），保留输入但给出内联提示
    「插帧处理只支持视频，请重新选择视频」，并禁用开始（或切回超分页时恢复可用）；
  - 仅当用户**主动**在页内切换媒体类型且输入确实不兼容时，才允许现有清空逻辑（保留原行为）。
  - 实现方式自定（视图记录每入口媒体类型 + 在入口切换时选择兼容类型，尽量不改 controller；
    若必须给 `mode_changed` 增加来源标记，改动要小而清晰）。
- 验收（新增开发用环境钩子，仅 mainwindow 调试钩子，不影响正常路径）：
  - `RESR_UI_INPUT=<文件路径>`：启动时预载输入（图片或视频）；
  - `RESR_UI_SWITCH_TO=upscale|interpolate`：完成启动初始化后再切一次入口（用于无人值守
    复现切页路径）；
  - dump 增加 `input_count=N` 与 `input_kind=image|video|none`（非翻译 token）；
  - 组合 `RESR_UI_NAV=interpolate RESR_UI_INPUT=<视频> RESR_UI_SWITCH_TO=upscale` →
    nav=upscale、input_kind=video、input_count=1、无弹窗（截图无模态框）、kind=video；
  - 组合 `RESR_UI_NAV=upscale RESR_UI_INPUT=<图片> RESR_UI_SWITCH_TO=interpolate` →
    nav=interpolate、input_count=1、input_kind=image、开始按钮禁用 + 内联提示可见。

### P0-4 RIFE 不可用错误态可行动

- 去掉整段红字长绝对路径墙；错误区改为：一句结论 + 简短原因 + 明确下一步
  （「前往设置页检查引擎路径」按钮或可点击链接，若代价小；否则至少给出去设置页的文字指引）。
- 插帧页在 RIFE 不可用时：不再展示一组全禁用控件 + 描述输出语义的提示；应显示安装/路径
  指引优先，控件区可折叠/淡化。
- 验收：临时把 bin/rife 改名模拟（可逆）→ 截图中文错误态；恢复后正常。不得启动真实引擎。

## 3. 必做项（P1，文案与提示）

### P1-1 提示瘦身与去重

- 插帧卡片内提示收敛为 **≤2 行**：
  - 第 1 行参数语义：`输出帧率 = 原帧率 ×2，分辨率不变。`
  - 第 2 行转场：`0 = 关闭；场景切换处保持前一帧，不生成插值帧。`
  - 「需要更高分辨率？」提示做成一句独立短句（可与页头二选一，不要同时出现 3 次）。
- 删除右上「选择或拖入…即可开始」提示（与空态/进度卡重复）；批量语义放到空态文案。
- 插帧页副标题改为：`提升帧率 · 保持原分辨率 · 保留原音轨`（不写 ×2/×4，避免与旧模型
  ×2 限制/实际选择冲突）；超分页副标题去掉「输出原格式」。
- 旧模型限制提示缩短为：`当前模型仅支持 ×2。`
- 行标签：`插帧设置` → `帧率倍数`；`转场阈值` 行标签保持简短，hint 内给
  `0 = 关闭` 与推荐区间（tooltip 保留详细说明）。
- 插帧页输入卡按钮文案：`选择文件` → `选择视频`（英文 `Select video`）。
- 输出空态文案：`输出目录可选` → `可选；默认保存在输入文件旁`。
- 视频信息（若成本低）：输入卡显示分辨率/帧率/时长（插帧页尤其需要看原帧率）；
  成本高可降级为只加帧率/分辨率。

### P1-2 播放与忙碌态

- 输出预览开始播放时：输入预览暂停并静音（避免双音轨/双播放）。
- 处理中（busy）侧栏导航应有禁用视觉与 tooltip（「处理中不可切换」），不能只是点击无效。

### P1-3 文案一致性

- appcontroller 中引用已不存在的「处理方式：插帧/超分」的报错文案，改为当前入口语义
  （插帧处理/超分处理），仅改文案，不改控制流。
- 「视频设置」卡右上刷新按钮 tooltip 改为「恢复本卡默认」（区别于全局重置）。

## 4. 禁止 / 约束

- 只改 `src/view/**`、`src/controller/appcontroller.cpp`（仅文案/小改）、
  `tests/test_i18n.cpp`（如需文案断言）、`docs/design/ui-polish.md`（新建实现说明）；
- 不改 domain / model / infrastructure / CMakeLists / 不新增源文件 / 不改 `resources/i18n/**`
  （lead 合并后统一 lupdate/lrelease + 翻译）；
- 保留所有 `RESR_UI_*` 旧钩子、dump 既有键与语义；新增钩子仅用于调试；
- 不删除 tr 字符串（`test_i18n` 与旧脚本依赖）；隐藏控件而不是删。
- 只能构建 + ctest；禁止启动软件本体/GUI/截图/真实引擎；完成后 rebase master、中文提交、
  报告改动/证据/偏差/lead 需截图验收点。

## 5. 实现说明（task-12，分支 `feat/ui-polish`）

实现日期：2026-11-28。未改 domain / model / infrastructure / CMakeLists / `resources/i18n/**`，
未新增源文件；`tests/test_i18n.cpp` 未改（旧 tr 源字符串全部保留，翻译源校验无需调整）。

### 5.1 改动文件

- `src/view/mainwindow.{h,cpp}`：入口收敛（媒体类型以已选输入为准 / 隐藏基本设置卡 /
  高级参数按入口渲染）、跨入口兼容状态与内联提示、开始按钮禁用、页头副标题、
  删除右上模式提示、`RESR_UI_INPUT` / `RESR_UI_SWITCH_TO` 钩子、dump
  `input_count` / `input_kind`、busy 侧栏锁定、Ctrl+Enter 兼容拦截；
- `src/view/mainviewinterface.h`：`mode_changed(MediaKind, bool v_from_entry)` 增加
  入口来源标记（规格 §P0-3 授权的最小控制器契约改动）；
- `src/controller/appcontroller.{h,cpp}`：`on_mode_changed` 接收来源标记（入口切换
  不清空输入 / 不弹窗，页内主动切媒体类型仍保留原「清空 + 提示」行为）；
  插帧不可用报错文案去掉已不存在的「处理方式」引用（改为「当前为插帧处理」）；
- `src/view/widgets/action_button.{h,cpp}`：`set_button_text()`（运行中更新按钮文字）；
- `src/view/widgets/sidebar_nav.{h,cpp}`：`set_locked_item_ids()`（busy 禁用视觉 +
  「处理中不可切换」tooltip，只锁两个处理入口，设置 / 关于仍可进入）；
- `src/view/panels/progresspanel.{h,cpp}`：主操作改 `PRIMARY` 图标 + 文字
  （开始处理 / 暂停处理 / 继续处理），停止按钮仅 `ControlState::m_busy` 时可见；
  API / 信号 / 快捷键不变；
- `src/view/panels/basicsettingspanel.*`：未改（整卡由主窗口按入口隐藏）；
- `src/view/panels/advancedsettingspanel.{h,cpp}`：`set_interpolation_entry()` 隐藏
  图块大小 / TTA 两行（控件与 tr 字符串保留，超分 / 图片页恢复）；
- `src/view/panels/videosettingsgroup.{h,cpp}`：「帧率倍数」行标签、插帧提示瘦身为
  两行（0 = 关闭 + 推荐区间）、旧模型提示缩短为「当前模型仅支持 ×2。」、刷新按钮
  tooltip「恢复本卡默认」、RIFE 不可用错误态（短结论 + 短原因 + 「前往设置页」按钮，
  完整原因只放 tooltip；不可用时隐藏插帧三行与输出语义提示）、旧长文案保留为
  hint tooltip（同时保住翻译源字符串）；
- `src/view/panels/mediapreviewpanel.{h,cpp}`：视频模式按钮「选择视频」、输出空态
  「可选；默认保存在输入文件旁」、输入媒体类型查询（供兼容判断 / dump）、
  视频信息（分辨率 / 帧率 / 时长）、输出播放时暂停并静音输入播放器；
- `src/view/panels/mediaplayerwidget.{h,cpp}`：`pause_and_mute()` / `set_muted()` /
  `media_info_changed`（QMediaPlayer 元数据）。

### 5.2 P0 落点

- **P0-1**：`apply_workbench_entry()` 在插帧入口 `m_basic->setVisible(false)`、
  `m_advanced->set_interpolation_entry(true)`；超分 / 图片页恢复。高级参数卡本身仍可
  展开，展开后只剩 输出格式 / GPU 设备 / 线程数。
- **P0-2**：`ProgressPanel` 主按钮 `Variant::PRIMARY`，文案随 `PrimaryAction`
  切换；停止按钮 `setVisible(v_state.m_busy)`。`ProgressPanel` 公开 API / 信号 /
  Ctrl+Enter / Ctrl+Shift+X / tooltip 均未变。
- **P0-3**：`mode_changed` 增加 `v_from_entry`。视图在入口切换时把超分页媒体类型
  收敛为「与已选输入兼容」（视频输入 → 视频处理）；插帧页保留图片输入时不弹窗、
  不清空，`update_entry_input_compatibility()` 置位后内联提示
  「插帧处理只支持视频，请重新选择视频」并禁用开始（按钮 + Ctrl+Enter），
  切回超分页或重新选择视频后自动恢复。仅用户在页内主动切换图片 / 视频
  （`v_from_entry=false`）保留原「清空 + 提示」逻辑。控制器只加来源标记，不改
  其它控制流。
- **P0-4**：RIFE 不可用时插帧页不再渲染全禁用控件：隐藏 帧率倍数 / 插帧模型 /
  转场阈值三行与输出语义提示，显示「插帧模式不可用：<短原因>」+「请安装 RIFE
  引擎（bin/rife）或前往设置页检查引擎路径。」+「前往设置页」按钮；完整原因
  （含绝对路径）只在 tooltip。超分页不涉及插帧，不再展示该提示（降噪）。

### 5.3 P1 落点

- 页头副标题：插帧「提升帧率 · 保持原分辨率 · 保留原音轨」；超分图片
  「图片超分 · 保持原始构图」（去掉「输出原格式」），视频不变。
- 删除右上「选择或拖入…即可开始」；批量语义由输入空态文案表达。
- 插帧卡提示（默认 v4.6，两行）：`输出帧率 = 原帧率 ×%1，分辨率不变。` +
  `0 = 关闭，推荐 0.20～0.35；场景切换处保持前一帧，不生成插值帧。`；
  旧模型额外一行「当前模型仅支持 ×2。」。
- 「插帧设置」→「帧率倍数」；插帧页输入按钮「选择视频」；输出空态
  「可选；默认保存在输入文件旁」；视频设置卡刷新 tooltip「恢复本卡默认」；
  appcontroller 插帧不可用报错去掉「处理方式」。
- 输出预览开始播放 → 输入预览暂停 + 静音；输出停止 / 暂停后输入解除静音。
- busy 时侧栏两个处理入口置灰 + 悬停「处理中不可切换」（设置 / 关于不受影响）。
- 输入卡视频信息：容器 / 体积 · 分辨率 · 帧率 · 时长（元数据就绪后异步补全；
  插帧页可直接看到原帧率）。图片维持原分辨率显示。

### 5.4 验收钩子（新增，仅调试）

- `RESR_UI_INPUT=<文件路径>`：启动初始化完成后预载输入。走真实 `files_dropped`
  通道（控制器会话 / 开始按钮状态与手工拖入一致）；拖入前按扩展名同步控制器
  会话媒体类型，避免双入口强制类型只在视图层导致误弹框。仅接受可识别的单文件，
  目录 / 未知扩展名会被静默跳过（避免验收自动化被模态提示阻塞）。
- `RESR_UI_SWITCH_TO=upscale|interpolate`：预载输入后再切一次入口。
- dump 新增 `input_count=N`（单文件 1 / 目录可处理数 / 空 0）与
  `input_kind=image|video|none`（非翻译 token）；既有键
  （`nav` / `kind` / `processing_mode` / ...）顺序与语义不变。

组合路径（lead 截图 / dump 验收）：

```
# 1) 插帧页选视频 → 切超分：输入保留、不弹窗、超分页自动视频模式
set RESR_UI_NAV=interpolate
set RESR_UI_INPUT=C:\...\sample.mp4
set RESR_UI_SWITCH_TO=upscale
set RESR_UI_SHOT=...\shot-combo1.png
set RESR_UI_DUMP_SETTINGS=...\dump-combo1.txt
# 期望：nav=upscale、kind=video、input_count=1、input_kind=video；截图无模态框

# 2) 图片输入 → 切插帧：输入保留 + 内联提示 + 开始禁用（不弹窗）
set RESR_UI_NAV=upscale
set RESR_UI_INPUT=C:\...\sample.png
set RESR_UI_SWITCH_TO=interpolate
set RESR_UI_SHOT=...\shot-combo2.png
set RESR_UI_DUMP_SETTINGS=...\dump-combo2.txt
# 期望：nav=interpolate、input_count=1、input_kind=image；开始按钮禁用、
#       模式行右侧出现内联提示；截图无模态框
```

### 5.5 偏差 / 说明

- `mode_changed` 增加 `bool v_from_entry` 是规格 §P0-3「若必须给 mode_changed
  增加来源标记」授权的改动；控制器仅新增该分支（入口切换不清空输入、不弹窗），
  其余控制流未动。
- 「输出原格式」从图片超分副标题删除（规格 P1-1 明确要求）；超分视频副标题不变。
- 插帧卡提示第二行在规格「0 = 关闭；场景切换处保持前一帧…」基础上补「推荐
  0.20～0.35」（规格同段要求 hint 内给推荐区间）；旧两行长文案 +
  「如需更高分辨率…」两步提示保留为 hint tooltip（不删除 tr 字符串）。
- 旧模型限制提示为第 3 行短句（规格要求缩短而非删除；默认 v4.6 下仍为 2 行）。
- busy 侧栏只锁定「超分处理 / 插帧处理」；设置 / 关于仍可进入（与既有「处理中可
  查看设置、页头任务 chip 可回工作台」语义一致）。
- 被删除 / 改写的可见提示（右上模式提示、输出目录可选、恢复视频默认设置、
  页头旧副标题、控制器旧报错）按规格要求替换；`resources/i18n/**` 未动，lead
  合并后统一 lupdate / lrelease 即可（旧条目会变为 obsolete，可清理）。
- 受纪律限制（只能构建 + ctest），本分支未启动 GUI / 真实引擎：钩子组合与截图
  验收点需 lead 按 §5.4 跑一次确认。

### 5.6 构建与测试证据

- 配置：`cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 -DRESR_BUILD_TESTS=ON`；
- `cmake --build build-win -j 8`：0 error，改动文件重编译 0 warning；
- `ctest --test-dir build-win --output-on-failure`：**8/8 通过**。

### 5.7 lead 截图验收清单

1. 中文 / 英文：超分处理页空闲（开始处理按钮为「图标 + 文字」、停止按钮不显示）；
2. 中文 / 英文：插帧处理页（右栏首卡 = 视频设置；展开高级参数只剩 输出格式 /
   GPU / 线程数；插帧卡提示两行；输入按钮「选择视频」；
   输入视频后显示分辨率 / 帧率 / 时长）；
3. 插帧处理 + RIFE 缺失（临时改名 `bin/rife`）：错误态为短文案 + 原因 +
   「前往设置页」按钮，无绝对路径墙；恢复后正常；
4. 组合 1 截图 + dump（§5.4）：无模态框、nav=upscale、kind=video、
   input_count=1、input_kind=video；
5. 组合 2 截图 + dump：无模态框、输入保留、内联提示可见、开始按钮禁用；
6. 处理中（`RESR_UI_DEMO_STATE=running`）侧栏两个处理入口置灰，
   悬停 tooltip「处理中不可切换」；
7. 输出预览有视频时播放 → 输入预览暂停且静音（无双音轨）。


## 6. lead 验收记录（2026-11-28 晚）

Windows 实机截图 + 钩子/dump 验收（发布前最终态）：

| 项目 | 命令/方式 | 结果 |
|---|---|---|
| 跨入口保持输入（视频→超分） | `RESR_UI_NAV=interpolate RESR_UI_INPUT=<mp4> RESR_UI_SWITCH_TO=upscale` | dump `nav=upscale kind=video input_count=1 input_kind=video`；截图无模态框、输入保留、超分页自动视频模式 |
| 跨入口保持输入（图片→插帧） | `RESR_UI_NAV=upscale RESR_UI_INPUT=<png> RESR_UI_SWITCH_TO=interpolate` | dump `nav=interpolate input_count=1 input_kind=image`；截图见内联提示「插帧处理只支持视频，请重新选择视频」+ 开始按钮禁用、无弹窗 |
| 插帧页右栏 | `RESR_UI_NAV=interpolate` | 首卡=视频设置；基本设置空卡消失；展开高级参数仅 输出格式/GPU/线程数（图块/TTA 隐藏） |
| 开始按钮可见化 | 空闲 / `RESR_UI_DEMO_STATE=running` | 空闲「▶ 开始处理」、运行中「⏸ 暂停处理」+ 停止按钮；忙碌时侧栏两个处理入口置灰 |
| RIFE 不可用 | 临时改名 `bin/rife`（已恢复） | 插帧三行与输出语义提示隐藏；显示一句结论 + 短原因 + 「前往设置页」按钮，无红色绝对路径墙 |
| 提示瘦身 | 中英文截图 | 插帧卡提示 2 行（+旧模型短第三行）、右上冗余提示删除、页头副标题中性化、输入按钮「选择视频」、输出空态「可选；默认保存在输入文件旁」 |
| 输入信息 | 视频/图片预载 | 视频显示容器/体积/分辨率/帧率/时长（如 `MP4 · 13.0 KB · 160 × 90 · 12 fps · 00:02`）；图片显示 PNG/体积/分辨率 |
| 回归 | ctest | 8/8 全绿；构建 0 warning；i18n `unfinished=0` |

新增调试钩子（仅视觉回归用，正常启动无影响）：`RESR_UI_INPUT`、`RESR_UI_SWITCH_TO`、
`RESR_UI_EXPAND_ADVANCED`；dump 新增 `input_count` / `input_kind`。
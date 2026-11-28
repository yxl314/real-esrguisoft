# 多引擎安装与参数矩阵（Real-CUGAN / waifu2x / RealSR / RIFE）

本文是 [多引擎与插帧契约](multi-engine-and-interpolation.md) 的**落地说明**：
引擎怎么装、装在哪些目录、每个引擎的命令行差异、模型权重文件命名规则、
可用性判断语义、图片链路如何按模型分派，以及常见故障的排查方法。

代码位置：

| 层 | 文件 | 职责 |
| --- | --- | --- |
| 领域 | `src/domain/mediasettings.h/.cpp` | 引擎族 / 模型静态表 / 插帧枚举 |
| 基础设施 | `src/infrastructure/execommand.h/.cpp` | 引擎定位、模型权重命名、各引擎参数构造 |
| 基础设施 | `src/infrastructure/enginecatalog.h/.cpp` | 只读可用性探测（引擎 / 模型 / RIFE） |
| 模型 | `src/model/imageprocessservice.h/.cpp` | 图片链路按模型分派引擎族并前置校验 |
| 工具 | `tools/fetch-engines.ps1` / `tools/fetch-engines.sh` | 新引擎下载安装 |
| 测试 | `tests/test_engines.cpp` | 模型表 / 参数矩阵 / 可用性 / 分派 |

---

## 1. bin 目录布局

```
bin/
  realesrgan/   realesrgan-ncnn-vulkan.exe  models/                       （随仓库入库）
  realcugan/    realcugan-ncnn-vulkan.exe   models-se/ models-pro/ models-nose/
  waifu2x/      waifu2x-ncnn-vulkan.exe     models-cunet/ models-upconv_*/ ...
  realsr/       realsr-ncnn-vulkan.exe      models-DF2K/ models-DF2K_JPEG/
  rife/         rife-ncnn-vulkan.exe        rife-v4.6/ rife-anime/ rife-HD/ rife-UHD/
```

- `bin/realesrgan/` 随仓库提供；`bin/rife|realcugan|waifu2x|realsr/` **不入库**
  （见 `.gitignore`），由下载脚本或手动安装。
- 应用必须容忍引擎缺失：`EngineCatalog` 只展示真正可用的模型，缺失引擎在
  设置页给出安装提示（`EngineStatus::m_unavailable_reason` / `interpolation_unavailable_reason()`）。
- 可执行文件名按平台区分（契约 e027f43）：Windows 为
  `<family>-ncnn-vulkan.exe`，Linux/macOS 无 `.exe` 后缀
  （`engine_executable_name()` 是唯一来源，测试不要硬编码后缀）。
- 开发机上 `bin/<family>` 可能是指向真实引擎目录的 **junction / 符号链接**：
  下载脚本检测到链接时会拒绝覆盖，避免污染真实目录。

---

## 2. 安装与更新

### 2.1 一键下载（推荐）

```powershell
# Windows：四个引擎（rife / realcugan / waifu2x / realsr）
tools/fetch-engines.ps1

# 只装 / 校验部分引擎；--check-only 不联网、不写文件（CI 可用）
tools/fetch-engines.ps1 -Engine rife,waifu2x
tools/fetch-engines.ps1 -CheckOnly
```

```bash
# Linux / macOS
tools/fetch-engines.sh
tools/fetch-engines.sh --engine rife --check-only
```

脚本保证：

- **幂等**：目标布局（可执行文件 + 应用实际用到的关键模型权重）完整时跳过；
  `-Force` / `--force` 强制重装。
- **不硬编码版本**：通过 GitHub API 解析 release 资产名（`*-windows.zip` /
  `*-ubuntu.zip` / `*-macos.zip`）；`-Tag` 可锁定版本。
- **布局校验**：解压后复制可执行文件所在目录的全部内容，再逐项校验必需文件；
  失败会列出缺失文件，便于排查网络中断 / 代理缓存损坏。
- **不下载 realesrgan**（已入库，重复下载没有意义）。

可选环境变量：

| 变量 | 作用 |
| --- | --- |
| `GITHUB_TOKEN` | GitHub API 限流时提高配额 |
| `RESR_ENGINE_MIRROR` | 下载 URL 前缀，例如 `https://ghproxy.com/` |
| `RESR_ENGINE_ARCHIVE_DIR` | 本地压缩包目录（离线安装 / 内网镜像），设置后不联网 |

### 2.2 手动安装

从各引擎的 GitHub Releases 下载对应平台压缩包，解压后把**可执行文件所在目录的
全部内容**放进 `bin/<family>/` 即可。最低要求：

| 引擎 | 必需文件（相对 `bin/<family>/`） |
| --- | --- |
| rife | `rife-ncnn-vulkan[.exe]`、`rife-v4.6/flownet.param`、`rife-v4.6/flownet.bin`（默认模型；`rife-anime` / `rife-HD` / `rife-UHD` 另需 `contextnet` / `fusionnet` 权重） |
| realcugan | `realcugan-ncnn-vulkan[.exe]`、`models-se/up{2,3,4}x-no-denoise.{param,bin}`、`models-pro/up{2,3}x-no-denoise.{param,bin}` |
| waifu2x | `waifu2x-ncnn-vulkan[.exe]`、`models-cunet/noise0_scale2.0x_model.{param,bin}` |
| realsr | `realsr-ncnn-vulkan[.exe]`、`models-DF2K/x4.{param,bin}` |

> 缺某些模型只影响对应模型在 UI 中的可用性，不影响整个引擎。

---

## 3. 参数矩阵

`ExeCommand::upscale_arguments(EngineFamily, ...)` 按引擎族生成参数；
Real-ESRGAN 分支委托旧 overload，**逐字符等价于改造前**（既有测试与用户配置依赖）。

| 项 | Real-ESRGAN | Real-CUGAN | waifu2x | RealSR |
| --- | --- | --- | --- | --- |
| 可执行文件 | `realesrgan-ncnn-vulkan` | `realcugan-ncnn-vulkan` | `waifu2x-ncnn-vulkan` | `realsr-ncnn-vulkan` |
| `-n` 语义 | 模型名（`realesrgan-x4plus` / `realesr-animevideov3` …） | **降噪等级**（-1/0/1/2/3，本项目取模型表默认 0 = no-denoise） | **降噪等级**（-1/0/1/2/3，默认 0） | **无 `-n`** |
| `-s` 支持 | 2/3/4（4 为默认，**不传 `-s`** 以保持旧行为） | 1/2/3/4 | 1/2/4/8/16/32 | 仅 4 |
| 本项目暴露倍数 | 见模型表（legacy 行为不受限） | 2/3/4（SE）、2/3（PRO） | 2 | 4 |
| `-c` syncgap | 无 | **`-c 3`**（默认最稳，显式锁定） | 无 | 无 |
| `-t` 图块 | 总是显式传（自动=256；clamp 32..1024） | 同左 | 同左 | 同左 |
| `-j` 线程 | 总是显式传（默认 `1:1:2`） | 同左 | 同左 | 同左 |
| `-x` TTA | 支持 | 支持 | 支持 | 支持 |
| `-f` 输出格式 | jpg/png/webp；auto 不传 | jpg/png/webp（jpeg→jpg，未知回退 auto） | 同左 | 同左 |
| `-m` 模型目录 | `bin/realesrgan/models` | `bin/realcugan/models-se` / `models-pro` | `bin/waifu2x/models-cunet` | `bin/realsr/models-DF2K` |

硬化规则（新引擎族，非法输入回退并 `LOG_WARNING`）：

- 倍数按模型表收敛（`ExeCommand::model_effective_scale()`）：例如 waifu2x 请求
  4 倍 → 2 倍；Real-CUGAN PRO 请求 4 倍 → 3 倍；RealSR 一律 `-s 4`。
- 降噪等级越界（不在 -1..3）回退 0；输出格式未知回退 auto；`-j` 非法回退
  `1:1:2`；`-t` 越界 clamp 到 `[32, 1024]`。
- 引擎族与模型归属不一致时以**模型归属**为准（否则 `-n`/`-c` 会落到错误引擎）。
- 崩溃降级重试（`v_safe_retry=true`，仅引擎异常退出后自动重试一次）：
  `-t 128` + `-j 1:1:1`，覆盖图块 / 线程，不写回用户设置。

RIFE 插帧参数（`ExeCommand::interpolate_arguments()`）：

```
-i <帧目录> -o <输出目录> -n <目标输出帧数> -f png [-g N] [-x] -j load:proc:save [-m <bin/rife/rife-v4.6>]
```

> **注意（契约 6d864c4）**：RIFE 的 `-n` 是**目标输出帧数（绝对值）**，不是倍数。
> 输入 N 帧、帧率 ×2 → 传 `2N`；×4 → `4N`。`-n <= 1` 视为非法，不传 `-n`，
> 回退引擎默认（输入帧数 ×2）并告警。RIFE 没有 `-t`。

---

## 4. 模型权重文件命名

`ExeCommand::model_weight_stem(ModelType, scale)` 按引擎实际加载规则推导权重
主名（不含 `.param` / `.bin`），供可用性探测复用：

| 模型 | 规则 | 示例 |
| --- | --- | --- |
| realesrgan-x4plus / x4plus-anime | 单倍数模型，无后缀 | `realesrgan-x4plus` |
| realesr-animevideov3 | 多倍数模型，带 `-x{scale}` | `realesr-animevideov3-x2` |
| Real-CUGAN | `up{scale}x-{降噪段}`（-1 conservative / 0 no-denoise / n denoise{n}x） | `up2x-no-denoise` |
| waifu2x | 1 倍 `noise{n}_model`；>1 倍 `noise{n}_scale{scale}.0x_model` | `noise0_scale2.0x_model` |
| RealSR | `x{scale}` | `x4` |
| RIFE | `flownet`（`rife-v4.6/`）；anime / HD / UHD 为三网络 `flownet` + `contextnet` + `fusionnet` | `flownet.param` |

模型目录由模型表 `m_model_directory` 描述（`ExeCommand::models_directory(bin, model)`）。

---

## 5. 可用性语义（EngineCatalog）

`EngineCatalog` 只做**只读探测**，每次调用都重新计算；UI 与模型层只通过它判断
可用性，不要自己拼路径。

| API | 语义 |
| --- | --- |
| `detect(bin)` | 四个超分引擎族的状态（`m_installed` / `m_models` / `m_unavailable_reason`） |
| `available_models(bin)` | 已安装引擎且**默认倍数权重齐全**的模型列表（UI 模型下拉只列这些） |
| `model_available(bin, model)` | 单个模型可用（默认倍数权重齐全） |
| `model_scale_available(bin, model, scale)` | 该倍数权重齐全（UI 按倍数过滤缩放选项时逐个调用） |
| `model_unavailable_reason(bin, model, [scale])` | 不可用原因（引擎未安装 / 模型目录缺失 / 权重文件缺失，含具体路径） |
| `engine_unavailable_reason(bin, family)` | 引擎族不可用原因（未安装 / 该族没有任何完整模型） |
| `interpolation_available(bin, model)` | 指定插帧模型可用：可执行文件 + 该模型目录与必需权重齐全 |
| `interpolation_unavailable_reason(bin, model)` | 指定模型缺失原因（含模型名与缺失文件；空 = 可用） |
| `interpolation_available(bin)` / `interpolation_unavailable_reason(bin)` | 默认模型 `rife-v4.6` 的薄封装（旧接口） |

判定规则：

- **引擎可用** = 可执行文件存在（`EngineInfo::m_installed`）。
- **模型可用** = 引擎可用 + 模型目录存在 + 该模型**默认倍数**的
  `.param` 与 `.bin` 都存在且非空（0 字节残缺下载不算安装完整）。
- **某倍数可用** = 该倍数权重齐全；只有默认倍数齐全时模型整体才算可用。
- **RIFE 模型可用** = 可执行文件 + 该模型目录存在 + 该模型必需权重文件齐全
  （`rife-v4.6` 需 `flownet.{param,bin}`；`rife-anime` / `rife-HD` /
  `rife-UHD` 还需 `contextnet.{param,bin}`、`fusionnet.{param,bin}`）。

---

## 6. 图片链路分派（ImageProcessService）

`ImageProcessService::engine_invocation()` 是「选模型 → 选引擎」的单一实现，
`start_engine` / 崩溃重试都调用它（也是单测的可测点）：

1. 由 `model_descriptor(settings.m_basic.m_model_type).m_engine` 得到引擎族；
2. 程序 = `bin/<family>/<engine>-ncnn-vulkan[.exe]`；
3. 模型目录 = `ExeCommand::models_directory(bin, model)`；
4. 参数 = `ExeCommand::upscale_arguments(family, ...)`（倍数按模型表收敛）。

行为约束：

- **Real-ESRGAN 保持改造前路径逐字符不变**：走旧 overload、
  `bin/realesrgan/models`、不前置校验模型文件（既有假引擎回归测试与旧配置依赖）。
- **新引擎族前置校验**：引擎未安装 / 所选倍数权重缺失时**不启动进程**，直接以
  `finished(false, "处理失败: 超分引擎未安装：… / 模型权重文件缺失：…")` 报告，
  避免整批图片或视频拆帧白跑。
- 白名单 / 输出路径 / 暂存（`.<name>.resr-part.png` → 原子改名）/ 批量进度 /
  崩溃降级重试逻辑全部保留：引擎只产出无损 PNG，目标格式统一由本项目收尾转换。
- 失败文案中的模型目录按实际引擎族给出（不再写死 `bin/realesrgan/models`）。

---

## 7. 故障排查

| 症状 | 原因 | 处理 |
| --- | --- | --- |
| 设置页看不到某模型 | 引擎未安装 / 权重文件缺失 | 运行 `tools/fetch-engines.ps1`，或看 `EngineStatus::m_unavailable_reason` 指出的路径 |
| 任务失败：`超分引擎未安装` | `bin/<family>` 下没有可执行文件 | 下载对应引擎；Windows 注意 `.exe` 后缀 |
| 任务失败：`模型权重文件缺失` | 引擎目录不完整（下载中断 / 只复制了 exe） | 重新执行下载脚本（幂等，会补全） |
| 引擎运行后报 `_wfopen … failed` | 引擎自己找不到模型文件（`-m` 指向的目录不完整） | 检查 `-m` 目录；本项目的图片链路已前置校验，视频链路仍在拆帧前校验 |
| 引擎报 `encode image … failed` 但退出码 0 | 输出目录不可写 / 磁盘满；某些受限沙箱下引擎子进程只能写工作目录树内 | 换可写输出目录；本机沙箱验证时把 `TEMP`/`TMP` 指向工程目录树内 |
| 引擎异常退出（`0xC0000409`） | Vulkan / 驱动 / 图块过大触发 TDR | 本项目自动以 `-t 128 -j 1:1:1` 重试一次；仍失败按设置页降压（图块 256→128，线程 1:1:2） |
| `找不到 Vulkan GPU` | 驱动未装 / 远程桌面 / 显卡不支持 | 安装最新显卡驱动；确认 `vulkan-1.dll` 可用 |
| 下载脚本报「是 junction / 符号链接，拒绝覆盖」 | 开发机 `bin/<family>` 是预置链接 | 保留链接、手动更新真实目录；或先删除链接再下载 |
| RIFE 输出帧数不对 | `-n` 是目标帧数（绝对），不是倍数 | 传 `输入帧数 × 倍数`；本项目由 `interpolate_arguments` 统一处理 |
| 下载脚本 403 / 限流 | GitHub API 未认证限流 | 设置 `GITHUB_TOKEN`；或 `RESR_ENGINE_ARCHIVE_DIR` 离线安装 |

---

## 8. 测试与验收

```powershell
cmake -S . -B build-win -G Ninja -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 `
      -DCMAKE_BUILD_TYPE=Release -DRESR_BUILD_TESTS=ON
cmake --build build-win -j8
ctest --test-dir build-win --output-on-failure
```

`tests/test_engines.cpp`（`resr_engine_tests`，默认 ctest 中运行）覆盖：

- 模型描述表完整性 / 未知枚举回退 / 三个既有 Real-ESRGAN 模型行为不变；
- 权重文件命名（每个模型每个倍数）与倍数收敛；
- 参数矩阵：Real-ESRGAN 逐字符基线、Real-CUGAN（`-n/-s/-c/-t/-j/-m/-x`）、
  waifu2x（`-n/-s` 无 `-c`）、RealSR（固定 `-s 4` 无 `-n`）、RIFE（目标帧数、
  无 `-t`）、非法输入回退与 `-t 128 / -j 1:1:1` 降级重试；
- 可用性探测：伪造 bin 布局全可用 / 权重缺失 / 整族目录缺失 / RIFE 原因文案；
- 图片链路分派：`engine_invocation()` 对四种引擎的 exe / 模型目录 / 参数，
  以及引擎或模型缺失时的同步失败（不启动进程）；
- 真实 bin 布局可用性（缺引擎时跳过，装了才断言）。

真实 GPU 冒烟测试默认不注册（见 `tests/CMakeLists.txt` 的
`RESR_BUILD_ENGINE_TESTS` 与 `RESR_TEST_ENGINE=1`）：

```powershell
$env:RESR_TEST_ENGINE='1'
# 本机受限沙箱下建议把临时目录放到工程目录树内（真实用户环境无此限制）
$env:TEMP='C:\path\to\worktree\.tmp-engines'; $env:TMP=$env:TEMP
cmake -S . -B build-engine -G Ninja -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 `
      -DCMAKE_BUILD_TYPE=Release -DRESR_BUILD_TESTS=ON -DRESR_BUILD_ENGINE_TESTS=ON
cmake --build build-engine -j8
ctest --test-dir build-engine -R 'resr_engine_tests|resr_tests' --output-on-failure
```

---

## 9. 当前范围与后续

- 图片链路已完成多引擎分派；**视频链路**（`videoprocessservice.cpp`）仍走
  Real-ESRGAN 参数路径，多引擎 / 插帧接线属于视频管线任务（契约第 5 节）。
- Real-CUGAN 的 `-n` 目前使用模型表默认降噪等级（0 = no-denoise）；若要开放
  降噪档位选择，应在模型表 / 设置页扩展，而不是在参数层硬编码。
- waifu2x 引擎本身支持 1/2/4/8/16/32 倍，但随包模型只有 1 倍与 2 倍权重，
  本项目只暴露 2 倍；扩展需同时补模型权重与模型表。
- RIFE 默认模型目录为 `rife-v4.6`（`interpolation_model_directory(RIFE_V46)`），
  可选 `rife-anime` / `rife-HD` / `rife-UHD`（`interpolation_model_descriptor()`
  描述目录、必需权重文件与展示名）；新增模型需同时补模型权重与下载脚本的
  布局校验清单。

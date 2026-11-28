#ifndef ENGINECATALOG_H
#define ENGINECATALOG_H

// ============================================================================
// 基础设施层 - 引擎目录 / 模型可用性目录
//
// 多引擎（Real-ESRGAN / Real-CUGAN / waifu2x / RealSR + RIFE 插帧）场景下，
// 不同引擎可能只安装了一部分。本模块负责：
//   - 扫描 bin 目录，报告每个引擎族的安装状态与可执行文件路径；
//   - 根据「引擎是否安装 + 模型目录与权重文件（.param/.bin）是否齐全」得出
//     当前可用的模型列表，供 UI 只展示可用项、并在缺失时给出安装提示；
//   - 插帧引擎（RIFE）的可用性与缺失原因。
//
// 约定：本模块只做只读探测，不修改任何文件；每次调用都重新计算（可独立测试）。
// 可用性语义（engines.md 有完整说明）：
//   - 引擎可用 = 可执行文件存在；
//   - 模型可用 = 引擎可用 + 模型目录存在 + 默认倍数的权重文件齐全；
//   - 模型在某个倍数可用 = 该倍数的权重文件齐全（UI 按倍数过滤时使用）；
//   - RIFE 模型可用 = 可执行文件 + 该模型目录存在 + 该模型必需权重文件齐全
//     （rife-v4.6 需 flownet.param|bin；anime/HD/UHD 还需 contextnet /
//     fusionnet 的 param|bin，见 interpolation_model_descriptor()）。
// ============================================================================

#include "execommand.h"
#include "mediasettings.h"

#include <QList>
#include <QString>

namespace EngineCatalog
{

struct EngineStatus
{
	EngineFamily m_family = EngineFamily::REAL_ESRGAN;
	QString m_executable;  // bin/<family>/<engine>-ncnn-vulkan.exe
	QString m_models_root; // bin/<family>
	bool m_installed = false;
	// 该引擎下可用的模型（引擎未安装或权重缺失时为空）
	QList<ModelType> m_models;
	// 不可用原因（空 = 引擎已安装且至少有一个可用模型）：引擎未安装 /
	// 模型权重文件缺失（含具体路径）。供设置页安装提示，不参与可用性判断。
	QString m_unavailable_reason;
};

// 探测全部超分引擎族的状态（顺序与 all_engine_families() 一致；RIFE 插帧不在
// 该列表内，请使用 interpolation_* 接口）。
QList<EngineStatus>
detect(const QString &v_bin_dir);

// 当前可用模型（仅包含已安装引擎且默认倍数权重文件齐全的模型）
QList<ModelType>
available_models(const QString &v_bin_dir);

// 单个模型是否可用（默认倍数权重齐全）
bool
model_available(const QString &v_bin_dir, ModelType v_model);

// 模型在指定放大倍数下权重是否齐全（v_scale <= 0 时用模型默认倍数）。
// 模型整体可用只要求默认倍数齐全；UI 按倍数过滤时应逐个调用本函数，
// 避免展示引擎实际没有对应权重文件的倍数。
bool
model_scale_available(const QString &v_bin_dir, ModelType v_model, int v_scale);

// 模型不可用的可读原因（空 = 可用）：引擎未安装 / 模型目录缺失 /
// 权重文件缺失（含具体路径）。v_scale <= 0 时检查默认倍数。
QString
model_unavailable_reason(const QString &v_bin_dir, ModelType v_model,
						 int v_scale = 0);

// 引擎族不可用的可读原因（空 = 可用）：引擎未安装 / 该族没有任何完整模型。
// RIFE 族走插帧可用性判断（见 interpolation_unavailable_reason）。
QString
engine_unavailable_reason(const QString &v_bin_dir, EngineFamily v_family);

// 插帧引擎（RIFE）是否可用：可执行文件 + 指定模型的目录与必需权重文件齐全。
// 模型清单与必需文件来自 domain::interpolation_model_descriptor()（单一来源）。
bool
interpolation_available(const QString &v_bin_dir, InterpolationModel v_model);
// RIFE 不可用的可读原因（空 = 可用）：引擎未安装 / 模型目录缺失 / 权重缺失
// （错误信息包含模型名与具体缺失文件路径）。
QString
interpolation_unavailable_reason(const QString &v_bin_dir,
								 InterpolationModel v_model);
// 旧无参接口：默认模型（rife-v4.6）的薄封装（保持单一实现）。
bool
interpolation_available(const QString &v_bin_dir);
QString
interpolation_unavailable_reason(const QString &v_bin_dir);
QString
interpolation_executable(const QString &v_bin_dir);
QString
interpolation_models_root(const QString &v_bin_dir);

} // namespace EngineCatalog

#endif // ENGINECATALOG_H

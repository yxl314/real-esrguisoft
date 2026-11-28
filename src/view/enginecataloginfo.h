#ifndef ENGINECATALOGINFO_H
#define ENGINECATALOGINFO_H

// ============================================================================
// 视图层 - 引擎目录探测结果（视图 / 控制器之间的数据契约）
//
// 控制器用 EngineCatalog 只读探测当前 bin 目录后填充本结构并下发；视图只按
// 这份数据渲染：
//   - 模型下拉按引擎分组、只展示 m_available_models；
//   - 缩放下拉按 m_model_scales 过滤（权重文件齐全的倍数）；
//   - 引擎不可用时展示 m_unavailable_engine_reasons（安装 / 权重缺失原因）；
//   - RIFE 插帧可用性及其不可用原因。
// 视图不自行拼路径、不探测文件系统：可用性语义统一由 EngineCatalog 决定。
// ============================================================================

#include "mediasettings.h"

#include <QList>
#include <QString>

struct EngineCatalogInfo
{
	// 可实际运行的模型（默认倍数权重齐全；顺序即 UI 展示顺序）
	QList<ModelType> m_available_models;

	// 模型 -> 该模型权重齐全的放大倍数（缩放下拉只展示这些）
	struct ModelScaleInfo
	{
		ModelType m_model = ModelType::REAL_ESRGAN_X4PLUS;
		QList<int> m_scales;
	};
	QList<ModelScaleInfo> m_model_scales;

	// 不可用引擎族的可读原因（引擎未安装 / 模型目录或权重缺失，含具体路径）；
	// 可用性语义见 docs/design/engines.md §5
	struct EngineReason
	{
		EngineFamily m_family = EngineFamily::REAL_ESRGAN;
		QString m_reason;
	};
	QList<EngineReason> m_unavailable_engine_reasons;

	// RIFE 插帧引擎可用性；不可用时给出可读原因。
	// 语义保持为「RIFE 引擎本体可用」（含默认模型 rife-v4.6 权重齐全），供现有
	// 「插帧选项是否可选」判断；模型级不可用见 m_interpolation_models，只禁用
	// 对应模型条目。
	bool m_interpolation_available = false;
	QString m_interpolation_unavailable_reason;

	// 每个插帧模型的可用性（顺序即 UI 顺序；不可用时原因含模型名与缺失文件）
	struct InterpolationModelInfo
	{
		InterpolationModel m_model = InterpolationModel::RIFE_V46;
		bool m_available = false;
		QString m_reason;
	};
	QList<InterpolationModelInfo> m_interpolation_models;
};

#endif // ENGINECATALOGINFO_H

#ifndef ENGINECATALOG_H
#define ENGINECATALOG_H

// ============================================================================
// 基础设施层 - 引擎目录 / 模型可用性目录
//
// 多引擎（Real-ESRGAN / Real-CUGAN / waifu2x / RealSR + RIFE 插帧）场景下，
// 不同引擎可能只安装了一部分。本模块负责：
//   - 扫描 bin 目录，报告每个引擎族的安装状态与可执行文件路径；
//   - 根据「引擎是否安装 + 模型目录是否存在」得出当前可用的模型列表，
//     供 UI 只展示可用项、并在缺失时给出安装提示；
//   - 插帧引擎（RIFE）的可用性判断。
//
// 约定：本模块只做只读探测，不修改任何文件；每次调用都重新计算（可独立测试）。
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
	QString m_executable;	// bin/<family>/<engine>-ncnn-vulkan.exe
	QString m_models_root;	// bin/<family>
	bool m_installed = false;
	// 该引擎下可用的模型（引擎未安装时为空）
	QList<ModelType> m_models;
};

// 探测全部引擎族的状态（顺序与 all_engine_families() 一致）
QList<EngineStatus>
detect(const QString &v_bin_dir);

// 当前可用模型（仅包含已安装引擎且模型目录存在的模型）
QList<ModelType>
available_models(const QString &v_bin_dir);

// 单个模型是否可用
bool
model_available(const QString &v_bin_dir, ModelType v_model);

// 插帧引擎（RIFE）是否可用 / 其可执行文件与模型根目录
bool
interpolation_available(const QString &v_bin_dir);
QString
interpolation_executable(const QString &v_bin_dir);
QString
interpolation_models_root(const QString &v_bin_dir);

} // namespace EngineCatalog

#endif // ENGINECATALOG_H

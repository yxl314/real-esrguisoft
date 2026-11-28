#include "enginecatalog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStringList>

namespace
{

// 模型权重文件（.param + .bin）的绝对路径：bin/<引擎族>/<模型目录>/<stem>.*
// 权重主名由 ExeCommand 按各引擎命名规则推导（见 model_weight_stem）。
QStringList
model_weight_paths(const QString &v_bin_dir, ModelType v_model, int v_scale)
{
	const QString models_dir = ExeCommand::models_directory(v_bin_dir, v_model);
	const QString stem = ExeCommand::model_weight_stem(v_model, v_scale);
	return { QDir(models_dir).filePath(stem + QStringLiteral(".param")),
			 QDir(models_dir).filePath(stem + QStringLiteral(".bin")) };
}

// 返回权重文件里第一个缺失的文件路径（空 = 全部齐全）。
// 只认非空常规文件：0 字节的残缺下载不算安装完整。
QString
first_missing_weight(const QStringList &v_paths)
{
	for (const QString &path : v_paths)
	{
		const QFileInfo info(path);
		if (!info.isFile() || info.size() <= 0)
		{
			return path;
		}
	}
	return QString();
}

// 模型目录是否存在于 bin/<family>/<model dir>（不判断权重是否齐全）
bool
model_directory_exists(const QString &v_bin_dir, ModelType v_model)
{
	return QFileInfo(ExeCommand::models_directory(v_bin_dir, v_model)).isDir();
}

} // namespace

namespace EngineCatalog
{

bool
model_scale_available(const QString &v_bin_dir, ModelType v_model, int v_scale)
{
	return model_unavailable_reason(v_bin_dir, v_model, v_scale).isEmpty();
}

QString
model_unavailable_reason(const QString &v_bin_dir, ModelType v_model,
						 int v_scale)
{
	if (v_bin_dir.isEmpty())
	{
		return QCoreApplication::translate("EngineCatalog", "引擎目录未找到");
	}

	const ModelDescriptor &descriptor = model_descriptor(v_model);
	const ExeCommand::EngineInfo info
		= ExeCommand::engine_info(v_bin_dir, descriptor.m_engine);
	if (!info.m_installed)
	{
		return QCoreApplication::translate("EngineCatalog",
										   "引擎未安装：找不到 %1")
			.arg(info.m_executable);
	}
	if (!model_directory_exists(v_bin_dir, v_model))
	{
		return QCoreApplication::translate("EngineCatalog", "模型目录缺失：%1")
			.arg(ExeCommand::models_directory(v_bin_dir, v_model));
	}
	const QString missing
		= first_missing_weight(model_weight_paths(v_bin_dir, v_model, v_scale));
	if (!missing.isEmpty())
	{
		return QCoreApplication::translate("EngineCatalog",
										   "模型权重文件缺失：%1")
			.arg(missing);
	}
	return QString();
}

bool
model_available(const QString &v_bin_dir, ModelType v_model)
{
	return model_unavailable_reason(v_bin_dir, v_model).isEmpty();
}

QString
interpolation_executable(const QString &v_bin_dir)
{
	if (v_bin_dir.isEmpty())
	{
		return QString();
	}
	return ExeCommand::engine_info(v_bin_dir, EngineFamily::RIFE).m_executable;
}

QString
interpolation_models_root(const QString &v_bin_dir)
{
	if (v_bin_dir.isEmpty())
	{
		return QString();
	}
	return ExeCommand::engine_info(v_bin_dir, EngineFamily::RIFE).m_directory;
}

QString
interpolation_unavailable_reason(const QString &v_bin_dir,
								 InterpolationModel v_model)
{
	if (v_bin_dir.isEmpty())
	{
		return QCoreApplication::translate("EngineCatalog", "引擎目录未找到");
	}

	const QString executable = interpolation_executable(v_bin_dir);
	if (!QFileInfo(executable).isFile())
	{
		return QCoreApplication::translate("EngineCatalog",
										   "RIFE 插帧引擎未安装：找不到 %1")
			.arg(executable);
	}

	// 模型目录 + 必需权重文件：清单来自 domain 描述表，不在本层重复维护。
	const InterpolationModelDescriptor descriptor
		= interpolation_model_descriptor(v_model);
	const QString models_root = interpolation_models_root(v_bin_dir);
	const QString model_dir
		= QDir(models_root).filePath(descriptor.m_directory);
	if (!QFileInfo(model_dir).isDir())
	{
		return QCoreApplication::translate("EngineCatalog",
										   "RIFE 模型目录缺失（%1）：%2")
			.arg(descriptor.m_display_name, model_dir);
	}
	QStringList weight_paths;
	for (const QString &file_name : descriptor.m_required_files)
	{
		weight_paths.append(QDir(model_dir).filePath(file_name));
	}
	const QString missing = first_missing_weight(weight_paths);
	if (!missing.isEmpty())
	{
		return QCoreApplication::translate("EngineCatalog",
										   "RIFE 模型权重文件缺失（%1）：%2")
			.arg(descriptor.m_display_name, missing);
	}
	return QString();
}

bool
interpolation_available(const QString &v_bin_dir, InterpolationModel v_model)
{
	return interpolation_unavailable_reason(v_bin_dir, v_model).isEmpty();
}

QString
interpolation_unavailable_reason(const QString &v_bin_dir)
{
	// 旧无参接口：默认模型（rife-v4.6）的薄封装，保持单一实现。
	return interpolation_unavailable_reason(v_bin_dir,
											InterpolationModel::RIFE_V46);
}

bool
interpolation_available(const QString &v_bin_dir)
{
	return interpolation_unavailable_reason(v_bin_dir).isEmpty();
}

QString
engine_unavailable_reason(const QString &v_bin_dir, EngineFamily v_family)
{
	if (v_bin_dir.isEmpty())
	{
		return QCoreApplication::translate("EngineCatalog", "引擎目录未找到");
	}
	if (v_family == EngineFamily::RIFE)
	{
		return interpolation_unavailable_reason(v_bin_dir);
	}

	const ExeCommand::EngineInfo info
		= ExeCommand::engine_info(v_bin_dir, v_family);
	if (!info.m_installed)
	{
		return QCoreApplication::translate("EngineCatalog",
										   "引擎未安装：找不到 %1")
			.arg(info.m_executable);
	}

	const QList<ModelType> models = model_types_for_engine(v_family);
	for (const ModelType model : models)
	{
		if (model_available(v_bin_dir, model))
		{
			return QString();
		}
	}
	if (models.isEmpty())
	{
		return QCoreApplication::translate("EngineCatalog",
										   "引擎未关联任何模型：%1")
			.arg(engine_family_name(v_family));
	}
	// 引擎已安装但该族没有任何完整模型：给出第一个模型的缺失原因（含路径）
	return model_unavailable_reason(v_bin_dir, models.first());
}

QList<EngineStatus>
detect(const QString &v_bin_dir)
{
	QList<EngineStatus> result;
	if (v_bin_dir.isEmpty())
	{
		return result;
	}
	for (const EngineFamily family : all_engine_families())
	{
		const ExeCommand::EngineInfo info
			= ExeCommand::engine_info(v_bin_dir, family);
		EngineStatus status;
		status.m_family = family;
		status.m_executable = info.m_executable;
		status.m_models_root = info.m_directory;
		status.m_installed = info.m_installed;
		if (status.m_installed)
		{
			for (const ModelType model : model_types_for_engine(family))
			{
				if (model_available(v_bin_dir, model))
				{
					status.m_models.append(model);
				}
			}
		}
		if (!status.m_installed || status.m_models.isEmpty())
		{
			status.m_unavailable_reason
				= engine_unavailable_reason(v_bin_dir, family);
		}
		result.append(status);
	}
	return result;
}

QList<ModelType>
available_models(const QString &v_bin_dir)
{
	QList<ModelType> result;
	for (const EngineStatus &status : detect(v_bin_dir))
	{
		result.append(status.m_models);
	}
	return result;
}

} // namespace EngineCatalog

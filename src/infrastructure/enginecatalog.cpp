#include "enginecatalog.h"

#include <QDir>
#include <QFileInfo>

namespace
{

// 模型目录是否存在于 bin/<family>/<model dir>
bool
model_directory_exists(const QString &v_bin_dir, ModelType v_model)
{
	const ModelDescriptor &descriptor = model_descriptor(v_model);
	const QString dir = QDir(v_bin_dir).filePath(
		engine_family_name(descriptor.m_engine) + QLatin1Char('/')
		+ descriptor.m_model_directory);
	return QFileInfo(dir).isDir();
}

} // namespace

namespace EngineCatalog
{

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
		const ExeCommand::EngineInfo info = ExeCommand::engine_info(v_bin_dir, family);
		EngineStatus status;
		status.m_family = family;
		status.m_executable = info.m_executable;
		status.m_models_root = info.m_directory;
		status.m_installed = info.m_installed;
		if (status.m_installed)
		{
			for (const ModelType model : model_types_for_engine(family))
			{
				if (model_directory_exists(v_bin_dir, model))
				{
					status.m_models.append(model);
				}
			}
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

bool
model_available(const QString &v_bin_dir, ModelType v_model)
{
	return available_models(v_bin_dir).contains(v_model);
}

bool
interpolation_available(const QString &v_bin_dir)
{
	return QFileInfo(interpolation_executable(v_bin_dir)).isFile();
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

} // namespace EngineCatalog

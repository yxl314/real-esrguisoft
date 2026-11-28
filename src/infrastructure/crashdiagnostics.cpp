#include "crashdiagnostics.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>

namespace CrashDiagnostics
{

QStringList
known_third_party_overlay_modules()
{
	// TODO(T4): 按本机实测补齐（GPP64.dll / GameViewer / mksSandbox 等）。
	return QStringList { QStringLiteral("gpp64.dll") };
}

QStringList
detect_known_injections(const QStringList &v_loaded_module_paths)
{
	QStringList detected;
	const QStringList known = known_third_party_overlay_modules();
	for (const QString &path : v_loaded_module_paths)
	{
		const QString file_name = QFileInfo(path).fileName().toLower();
		for (const QString &module : known)
		{
			if (file_name == module)
			{
				detected << QFileInfo(path).fileName();
				break;
			}
		}
	}
	detected.removeDuplicates();
	return detected;
}

QString
injection_guidance(const QStringList &v_detected_modules)
{
	if (v_detected_modules.isEmpty())
	{
		return QString();
	}
	// TODO(T4): 生成完整可操作建议（区分 GamePP / GameViewer / VMware）。
	return QStringLiteral("检测到第三方注入模块：%1")
		.arg(v_detected_modules.join(QStringLiteral(", ")));
}

QStringList
loaded_module_paths()
{
	// TODO(T4): Windows 实现（EnumProcessModules / Toolhelp32Snapshot）。
	return QStringList();
}

void
install_crash_handlers()
{
	// TODO(T4): SetUnhandledExceptionFilter / 终止处理，写 logs/crash-*.log。
}

QString
last_crash_log_path()
{
	return QString();
}

} // namespace CrashDiagnostics

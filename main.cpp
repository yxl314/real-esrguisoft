#include "appcontroller.h"
#include "crashdiagnostics.h"
#include "language_manager.h"
#include "logger.h"
#include "mainwindow.h"
#include "qtdialogservice.h"

#include <QApplication>
#include <QDir>
#include <QMessageBox>
#include <QTimer>
#include <memory>
#include <singleproc/singleproc.hpp>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{

/// 应用唯一 key，用于单实例锁与二次启动门铃。
constexpr const char *kInstanceKey = "real-esrguisoft";

/// 门铃轮询间隔；POSIX 与 Windows 共用 QTimer，避免平台相关的 fd 接入。
constexpr int kDoorbellPollIntervalMs = 200;

/// 受限环境下的单实例锁目录：程序目录下的 singleproc/。
///
/// 库默认使用 XDG_RUNTIME_DIR / %TEMP%；沙箱或只读临时目录里可能不可写。
/// 这时退回程序目录，保证单实例判定在受限环境下依然可用。
QString
fallback_runtime_dir()
{
	const QString directory = QCoreApplication::applicationDirPath()
							  + QStringLiteral("/singleproc");
	(void)QDir().mkpath(directory);
	return directory;
}

// ---------------------------------------------------------------------------
// 崩溃诊断 / 第三方注入提示（问题 1：软件启动约 2s 后崩溃）
//
// 2026-11-28 本机取证：real-esrguisoft.exe 在 GPP64.dll（GamePP 注入 overlay，
// 版本 3.7.63.725）内 0xc0000005 崩溃。软件无法阻止第三方 DLL 在自身进程内
// 访问违例，但可以：启动时检测已知注入并给用户一次性非阻塞提示；崩溃时由
// CrashDiagnostics 的未处理异常过滤器落盘诊断日志。
// 设计说明见 docs/design/crash-diagnostics.md。
// ---------------------------------------------------------------------------

/// 已告警过的注入模块文件名（大小写不敏感），避免三轮检测重复刷日志/提示。
QStringList g_reported_injection_modules;

/// 已告警过的注入者进程名（如 GPPPlatform.exe），同样避免重复。
QStringList g_reported_injection_processes;

/// 用户可见的非模态提示只弹一次（"一次性"要求）。
bool g_injection_notice_shown = false;

/// 首轮注入检测的结果已写日志（避免每轮检测都写一条 INFO）。
bool g_injection_first_check_logged = false;

/// 读取"分号/逗号分隔的名字列表"环境变量（验收钩子用）。
QStringList
environment_name_list(const char *v_variable)
{
	QString raw = qEnvironmentVariable(v_variable);
	if (raw.trimmed().isEmpty())
	{
		return QStringList();
	}
	raw.replace(QLatin1Char(','), QLatin1Char(';'));
	QStringList names;
	for (const QString &part : raw.split(QLatin1Char(';'), Qt::SkipEmptyParts))
	{
		const QString trimmed = part.trimmed();
		if (!trimmed.isEmpty())
		{
			names << trimmed;
		}
	}
	return names;
}

/// 验收钩子：模拟已注入模块列表（分号/逗号分隔，见 crash-diagnostics.md）。
/// 仅用于 lead 视觉验收"提示是否出现"，不影响真实检测结果。
QStringList
simulated_injection_module_paths()
{
	return environment_name_list("RESR_CRASH_DIAG_SIMULATE_INJECTION");
}

/// 验收钩子：模拟正在运行的注入者进程名（如 GPPPlatform.exe）。
QStringList
simulated_injection_process_names()
{
	return environment_name_list("RESR_CRASH_DIAG_SIMULATE_PROCESS");
}

/// 检测结果中是否包含 GamePP（游戏加加）家族：用户决定不再考虑与 GamePP
/// 共存，用户指引对它是强制要求，提示标题/文案需要与普通 overlay 区分。
bool
contains_gamepp(const QStringList &v_modules, const QStringList &v_processes)
{
	for (const QString &module : v_modules)
	{
		if (CrashDiagnostics::injection_product_name(module).contains(
				QStringLiteral("GamePP")))
		{
			return true;
		}
	}
	for (const QString &process : v_processes)
	{
		if (CrashDiagnostics::process_product_name(process).contains(
				QStringLiteral("GamePP")))
		{
			return true;
		}
	}
	return false;
}

/// 一次性、非模态的注入告警提示。
///
/// 关键约束：只能用 show() 的非模态对话框；不得用 exec()/静态 QMessageBox
/// （会阻塞启动流程，而被注入进程的启动窗口可能只有 1~2s）。
void
show_injection_notice(QWidget *v_parent, const QStringList &v_modules,
					  const QStringList &v_processes, const QString &v_guidance,
					  bool v_gamepp_detected)
{
	QStringList detected;
	if (!v_modules.isEmpty())
	{
		detected << QStringLiteral("已注入模块：%1")
						.arg(v_modules.join(QStringLiteral("、")));
	}
	if (!v_processes.isEmpty())
	{
		detected << QStringLiteral("正在运行的注入者进程：%1")
						.arg(v_processes.join(QStringLiteral("、")));
	}
	const QString title
		= v_gamepp_detected
			  ? QStringLiteral("运行前提未满足：请完全退出 GamePP（游戏加加）")
			  : QStringLiteral("检测到第三方游戏叠加层/注入模块");
	const QString notice_text
		= v_gamepp_detected
			  ? QStringLiteral(
					"检测到 GamePP（游戏加加）正在运行或已注入本程序进程。"
					"本软件不支持与 GamePP 共存：\n%1\n\n%2")
					.arg(detected.join(QStringLiteral("\n")), v_guidance)
			  : QStringLiteral(
					"检测到以下第三方软件正在运行或已注入本程序进程：\n%1\n\n%2")
					.arg(detected.join(QStringLiteral("\n")), v_guidance);
	auto *notice = new QMessageBox(QMessageBox::Warning, title, notice_text,
								   QMessageBox::Ok, v_parent);
	notice->setObjectName(QStringLiteral("crash_diagnostics_injection_notice"));
	notice->setAttribute(Qt::WA_DeleteOnClose);
	notice->setWindowModality(Qt::NonModal);
	notice->setModal(false);
	notice->show();
	notice->raise();
	LOG_INFO(
		QStringLiteral("已显示第三方注入非模态提示（一次性，不阻塞启动）"));
}

/// 检测已知第三方注入/覆盖层模块与注入者进程；命中时写 WARNING 并弹一次性
/// 非模态提示。检测失败/未命中均不影响启动流程。
void
check_known_injections(QWidget *v_window)
{
	const QStringList loaded = CrashDiagnostics::loaded_module_paths();
	const QStringList simulated = simulated_injection_module_paths();
	QStringList processes = CrashDiagnostics::running_process_names();
	const QStringList simulated_processes = simulated_injection_process_names();
	processes += simulated_processes;
	QStringList modules = loaded;
	modules += simulated;

	const QStringList detected_modules
		= CrashDiagnostics::detect_known_injections(modules);
	const QStringList detected_processes
		= CrashDiagnostics::detect_known_processes(processes);

	if (!g_injection_first_check_logged)
	{
		g_injection_first_check_logged = true;
		LOG_INFO(
			QStringLiteral("启动注入检测：已加载模块 %1 个%2、运行进程 %3 个，"
						   "命中已知注入模块 %4 个、注入者进程 %5 个")
				.arg(loaded.size())
				.arg(simulated.isEmpty() ? QString()
										 : QStringLiteral("（含模拟 %1 个）")
											   .arg(simulated.size()))
				.arg(processes.size())
				.arg(detected_modules.size())
				.arg(detected_processes.size()));
	}

	QStringList newly_detected_modules;
	for (const QString &module : detected_modules)
	{
		if (!g_reported_injection_modules.contains(module, Qt::CaseInsensitive))
		{
			newly_detected_modules << module;
		}
	}
	QStringList newly_detected_processes;
	for (const QString &process : detected_processes)
	{
		if (!g_reported_injection_processes.contains(process,
													 Qt::CaseInsensitive))
		{
			newly_detected_processes << process;
		}
	}
	if (newly_detected_modules.isEmpty() && newly_detected_processes.isEmpty())
	{
		return;
	}
	g_reported_injection_modules += newly_detected_modules;
	g_reported_injection_processes += newly_detected_processes;

	const QString guidance = CrashDiagnostics::injection_guidance(
		newly_detected_modules, newly_detected_processes);
	const bool gamepp_detected
		= contains_gamepp(newly_detected_modules, newly_detected_processes);

	QStringList warning_parts;
	if (!newly_detected_modules.isEmpty())
	{
		warning_parts << QStringLiteral("已注入模块 %1")
							 .arg(newly_detected_modules.join(
								 QStringLiteral("、")));
	}
	if (!newly_detected_processes.isEmpty())
	{
		warning_parts << QStringLiteral("注入者进程 %1")
							 .arg(newly_detected_processes.join(
								 QStringLiteral("、")));
	}
	if (gamepp_detected)
	{
		// 用户决定：不与 GamePP 共存，日志也按强制口径写。
		LOG_WARNING(
			QStringLiteral("检测到 GamePP（游戏加加）正在运行或已注入：%1；"
						   "GamePP 运行期间本软件会崩溃（约 2-3 秒后 "
						   "0xC0000005），必须完全退出 GamePP（含 "
						   "GPPPlatform.exe）后重启本软件，不支持共存。%2")
				.arg(warning_parts.join(QStringLiteral("；")), guidance));
	}
	else
	{
		LOG_WARNING(
			QStringLiteral("检测到第三方注入风险：%1；可能造成启动期崩溃。%2")
				.arg(warning_parts.join(QStringLiteral("；")), guidance));
	}

	// RESR_CRASH_DIAG_NO_NOTICE 用于自动化/截图验收时抑制弹窗（日志仍会写）。
	if (g_injection_notice_shown
		|| qEnvironmentVariableIsSet("RESR_CRASH_DIAG_NO_NOTICE"))
	{
		return;
	}
	g_injection_notice_shown = true;
	show_injection_notice(v_window, newly_detected_modules,
						  newly_detected_processes, guidance, gamepp_detected);
}

/// 验收钩子：RESR_CRASH_DIAG_SIMULATE_CRASH=1 时在窗口显示后制造一次未处理
/// 访问违例，用于验证"崩溃日志是否真的落盘"。未设置该变量时完全不执行。
void
maybe_simulate_crash(QObject *v_context)
{
	const QString flag = qEnvironmentVariable("RESR_CRASH_DIAG_SIMULATE_CRASH")
							 .trimmed()
							 .toLower();
	if (flag != QLatin1String("1") && flag != QLatin1String("true"))
	{
		return;
	}
#ifdef Q_OS_WIN
	LOG_WARNING(QStringLiteral(
		"RESR_CRASH_DIAG_SIMULATE_CRASH=1：2.5s 后触发模拟崩溃以验证崩溃日志"
		"（仅验收用，正常启动不会触发）"));
	QTimer::singleShot(
		2500, v_context,
		[]()
		{
			LOG_WARNING(QStringLiteral(
				"触发模拟崩溃：RaiseException(0xC0000005)（验收钩子）"));
			// [0]=0 表示读取访问，[1]=目标地址 0；报告会据此写出"访问类型/目标地址"。
			ULONG_PTR arguments[2] = { 0, 0 };
			::RaiseException(0xC0000005UL, EXCEPTION_NONCONTINUABLE, 2,
							 arguments);
		});
#else
	Q_UNUSED(v_context);
	LOG_WARNING(QStringLiteral(
		"RESR_CRASH_DIAG_SIMULATE_CRASH 仅在 Windows 生效，当前平台未触发模拟崩溃"));
#endif
}

} // namespace

int
main(int argc, char *argv[])
{
	QApplication a(argc, argv);

	// QSettings 统一使用 QCoreApplication 的组织/应用身份（QSettings 默认构造），
	// 生产与测试保持同一路径；测试通过 setDefaultFormat + setPath 隔离到临时目录。
	QCoreApplication::setOrganizationName(QStringLiteral("real-esrguisoft"));
	QCoreApplication::setApplicationName(QStringLiteral("real-esrguisoft"));

	// 版本号由 CMakeLists.txt 的 project(VERSION ...) 经 RESR_APP_VERSION 注入，
	// 关于页等界面读取 QCoreApplication::applicationVersion()，避免源码硬编码漂移。
	a.setApplicationVersion(QString::fromLatin1(RESR_APP_VERSION));

	// 崩溃诊断句柄必须尽早安装：启动期就是 GPP64.dll 等第三方注入 overlay 的
	// 高危窗口（2026-11-28 实测启动约 2s 后崩溃）。句柄只写日志、不弹框，
	// 不会影响启动；重复调用幂等。
	CrashDiagnostics::install_crash_handlers();
	LOG_INFO(QStringLiteral(
		"已安装崩溃诊断句柄（崩溃日志写入 <程序目录>/logs/crash-*.log）"));

	// 界面语言必须在任何界面对象之前初始化（决定所有 tr() 的初始取词），
	// 顺序：RESR_UI_LANG 钩子 > QSettings(ui/language) > 跟随系统。
	LanguageManager::instance().initialize();

	// 单实例判定放在 QApplication 构造之后、界面构造之前。
	singleproc::guard instance_guard(kInstanceKey);
	std::unique_ptr<singleproc::guard> fallback_guard;
	if (instance_guard.state() == singleproc::guard::status::error)
	{
		fallback_guard.reset(new singleproc::guard(
			kInstanceKey, fallback_runtime_dir().toStdString()));
	}
	singleproc::guard *active_guard
		= fallback_guard ? fallback_guard.get() : &instance_guard;

	if (active_guard->state() == singleproc::guard::status::error)
	{
		LOG_ERROR(QStringLiteral("Single instance check failed (error code %1)")
					  .arg(active_guard->error_code()));
		return 1;
	}
	if (!active_guard->is_primary())
	{
		// 二次实例：门铃已在 guard 构造时发出，这里只记录并退出。
		LOG_INFO(QStringLiteral(
			"Another instance is already running, notified it and exiting"));
		return 0;
	}

	// 主题与全局样式表由 ThemeManager 在 MainWindow 构造时统一初始化
	// （QSS 模板做 {{token}} 替换），这里不再加载旧的 :/style.qss。
	QtDialogService dialogs;
	MainWindow w;
	AppController controller(&w, &dialogs);
	controller.initialize();

	w.show();

	// 启动后检测第三方注入：注入一般发生在进程创建早期，所以立即查一次；
	// 2026-11-28 实测崩溃发生在启动约 2s 后，因此在 ~2.5s 内再复查两次以覆盖
	// 延迟注入。检测/提示失败都不影响启动（check_known_injections 内部吞掉异常
	// 路径并只写日志）。非模态提示只弹一次。
	QTimer::singleShot(0, &a, [&w]() { check_known_injections(&w); });
	QTimer::singleShot(1000, &a, [&w]() { check_known_injections(&w); });
	QTimer::singleShot(2500, &a, [&w]() { check_known_injections(&w); });

	// 验收钩子：未设置 RESR_CRASH_DIAG_SIMULATE_CRASH 时为空操作。
	maybe_simulate_crash(&a);

	// 二次启动：门铃回调在主线程由定时器分发，只负责把已有窗口前置。
	active_guard->set_doorbell_handler(
		[&w]()
		{
			w.showNormal();
			w.raise();
			w.activateWindow();
			LOG_INFO(QStringLiteral(
				"Second instance detected, activating main window"));
		});

	QTimer doorbell_timer;
	QObject::connect(&doorbell_timer, &QTimer::timeout, &a,
					 [active_guard]() { active_guard->process_doorbell(0); });
	doorbell_timer.start(kDoorbellPollIntervalMs);

	const int exit_code = a.exec();

	// 主实例退出前关闭日志文件，确保缓冲内容落盘。
	Logger::instance()->shutdown();
	return exit_code;
}

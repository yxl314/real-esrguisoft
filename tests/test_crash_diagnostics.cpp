// 崩溃防护与诊断（T4）测试。
//
// 背景：2026-11-28 软件本体启动约 2s 后在 GPP64.dll（GamePP 注入 overlay，
// 版本 3.7.63.725）内 0xc0000005 崩溃（见 Application 日志 APPCRASH）。软件
// 无法阻止第三方 DLL 在自身进程内访问违例，但可以：
//   1) 启动时检测已知注入模块并给出可操作提示；
//   2) 装全局未处理异常过滤，崩溃时落盘诊断信息（模块列表/异常码/日志尾部）。
//
// 要求：注入检测、匹配、建议文案、日志命名都必须是纯函数（不在测试中加载真实
// 注入 DLL、不启动 GUI、不制造真实崩溃）。loaded_module_paths() 只枚举本测试
// 进程的模块，不碰软件本体。
// 纪律见 docs/design/agent-verification-rules.md。

#include "crashdiagnostics.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QTime>
#include <QtTest/QtTest>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{

#ifdef Q_OS_WIN
/// 列出目录下已有的崩溃日志（绝对路径），用于区分本次测试新产生的文件。
/// 仅 Windows 端到端崩溃用例使用；Linux 下不定义，避免 -Wunused-function。
QSet<QString>
crash_log_files(const QString &v_directory)
{
	QSet<QString> result;
	QDir directory(v_directory);
	const QStringList names = directory.entryList(
		QStringList{ QStringLiteral("crash-*.log") }, QDir::Files);
	for (const QString &name : names)
	{
		result.insert(directory.absoluteFilePath(name));
	}
	return result;
}
#endif // Q_OS_WIN

} // namespace

class CrashDiagnosticsTest : public QObject
{
	Q_OBJECT

  private slots:
	void
	known_patterns_cover_required_families();
	void
	pattern_matching_is_case_insensitive_and_path_aware();
	void
	pattern_matching_supports_prefix_suffix_contains();
	void
	pattern_matching_rejects_empty_and_wildcard_only_patterns();
	void
	detect_injections_handles_case_and_windows_paths();
	void
	detect_injections_dedupes_by_file_name();
	void
	detect_injections_ignores_unrelated_modules();
	void
	detect_injections_accepts_empty_input();
	void
	known_process_patterns_cover_gamepp_injectors();
	void
	detect_processes_handles_case_and_dedupe();
	void
	detect_processes_ignores_unrelated();
	void
	process_product_name_maps_gamepp();
	void
	product_name_maps_known_families();
	void
	guidance_empty_without_hits();
	void
	guidance_mentions_gamepp_and_actions();
	void
	guidance_with_processes_requires_exit_gamepp();
	void
	guidance_aggregates_multiple_products();
	void
	guidance_handles_unknown_modules();
	void
	crash_log_file_name_has_fixed_format();
	void
	crash_log_file_name_invalid_datetime();
	void
	exception_code_description_known_and_unknown();
	void
	handlers_install_idempotent();
	void
	loaded_module_paths_smoke();
	void
	crash_writer_report_for_crashed_child();
	void
	crash_writer_child_trigger();
};

void
CrashDiagnosticsTest::known_patterns_cover_required_families()
{
	const QStringList patterns
		= CrashDiagnostics::known_third_party_overlay_modules();
	QVERIFY(!patterns.isEmpty());
	// 2026-11-28 实测的 GamePP overlay 必须覆盖。
	QVERIFY(patterns.contains(QStringLiteral("gpp64.dll")));

	// GameViewer* / mksSandbox* 必须以"前缀通配"覆盖各版本 DLL 文件名。
	bool has_gameviewer_prefix = false;
	bool has_mkssandbox_prefix = false;
	for (const QString &pattern : patterns)
	{
		// 匹配表约定：ASCII 小写（大小写不敏感的匹配在函数内完成）。
		QCOMPARE(pattern, pattern.toLower());
		QVERIFY(!pattern.trimmed().isEmpty());
		if (pattern.startsWith(QStringLiteral("gameviewer"))
			&& pattern.endsWith(QLatin1Char('*')))
		{
			has_gameviewer_prefix = true;
		}
		if (pattern.startsWith(QStringLiteral("mkssandbox"))
			&& pattern.endsWith(QLatin1Char('*')))
		{
			has_mkssandbox_prefix = true;
		}
	}
	QVERIFY(has_gameviewer_prefix);
	QVERIFY(has_mkssandbox_prefix);
}

void
CrashDiagnosticsTest::pattern_matching_is_case_insensitive_and_path_aware()
{
	// 大小写不敏感。
	QVERIFY(CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("GPP64.DLL"), QStringLiteral("gpp64.dll")));
	QVERIFY(CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("gpp64.dll"), QStringLiteral("GPP64.DLL")));
	// 只比较文件名部分（Windows 反斜杠 / POSIX 斜杠都接受）。
	QVERIFY(CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("C:\\Users\\yxl\\AppData\\Local\\GamePPSdk\\Gpp64.dll"),
		QStringLiteral("gpp64.dll")));
	QVERIFY(CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("C:/Windows/System32/GameViewerHook.dll"),
		QStringLiteral("gameviewer*")));
	// 不得误命中：后缀不同、目录名相同但文件名不同。
	QVERIFY(!CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("GPP64.dll.bak"), QStringLiteral("gpp64.dll")));
	QVERIFY(!CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("not-gpp64.dll"), QStringLiteral("gpp64.dll")));
	QVERIFY(!CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("C:\\GamePP\\kernel32.dll"),
		QStringLiteral("gpp64.dll")));
	QVERIFY(!CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral(""), QStringLiteral("gpp64.dll")));
}

void
CrashDiagnosticsTest::pattern_matching_supports_prefix_suffix_contains()
{
	// 前缀（末尾 *）。
	QVERIFY(CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("GameViewerHook64.dll"), QStringLiteral("gameviewer*")));
	QVERIFY(CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("mksSandboxx64.dll"), QStringLiteral("mkssandbox*")));
	QVERIFY(!CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("xGameViewerHook.dll"), QStringLiteral("gameviewer*")));
	// 后缀（开头 *）。
	QVERIFY(CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("GPP64.dll"), QStringLiteral("*64.dll")));
	QVERIFY(!CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("mksSandbox.dll"), QStringLiteral("*64.dll")));
	// 包含（两端 *）。
	QVERIFY(CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("mksSandboxx64.dll"), QStringLiteral("*sandbox*")));
	QVERIFY(!CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("mksDisplayx64.dll"), QStringLiteral("*sandbox*")));
}

void
CrashDiagnosticsTest::
	pattern_matching_rejects_empty_and_wildcard_only_patterns()
{
	// 仅通配符的模式（"*" / "**"）不得匹配一切，否则提示会永远出现。
	QVERIFY(!CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("anything.dll"), QStringLiteral("*")));
	QVERIFY(!CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("anything.dll"), QStringLiteral("**")));
	QVERIFY(!CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("anything.dll"), QStringLiteral("")));
	QVERIFY(!CrashDiagnostics::module_name_matches_pattern(
		QStringLiteral("anything.dll"), QStringLiteral("   ")));
}

void
CrashDiagnosticsTest::detect_injections_handles_case_and_windows_paths()
{
	const QStringList loaded{
		QStringLiteral("C:\\Windows\\System32\\kernel32.dll"),
		// 本机实测路径（GamePP SDK 1.2.1618.725，版本 3.7.63.725）。
		QStringLiteral(
			"C:\\Users\\yxl\\AppData\\Local\\GamePPSdk\\1.2.1618.725\\GPP64.dll"),
		QStringLiteral(
			"C:/Program Files/Netease/GameViewer/bin/GameViewerHook.dll"),
		QStringLiteral("C:\\Windows\\System32\\Qt6Core.dll"),
	};

	const QStringList detected
		= CrashDiagnostics::detect_known_injections(loaded);
	QCOMPARE(detected.size(), 2);
	// 保留入参中的原始文件名写法，顺序与入参一致。
	QCOMPARE(detected.at(0), QStringLiteral("GPP64.dll"));
	QCOMPARE(detected.at(1), QStringLiteral("GameViewerHook.dll"));
}

void
CrashDiagnosticsTest::detect_injections_dedupes_by_file_name()
{
	const QStringList loaded{
		QStringLiteral("C:\\GamePP\\GPP64.dll"),
		QStringLiteral("D:\\backup\\gpp64.dll"),
		QStringLiteral("C:\\GamePP\\GPP64.DLL"),
		QStringLiteral("E:\\vmware\\mksSandbox64.dll"),
	};
	const QStringList detected
		= CrashDiagnostics::detect_known_injections(loaded);
	// 同一文件名的不同路径/大小写只报一次。
	QCOMPARE(detected.size(), 2);
	QCOMPARE(detected.at(0), QStringLiteral("GPP64.dll"));
	QCOMPARE(detected.at(1), QStringLiteral("mksSandbox64.dll"));
}

void
CrashDiagnosticsTest::detect_injections_ignores_unrelated_modules()
{
	const QStringList loaded{
		QStringLiteral("C:\\Windows\\System32\\ntdll.dll"),
		QStringLiteral("C:\\Windows\\System32\\kernel32.dll"),
		QStringLiteral("C:\\Windows\\System32\\Qt6Widgets.dll"),
		QStringLiteral("C:\\Program Files\\App\\app.exe"),
		QStringLiteral("C:\\GamePP\\GPP64.dll.bak"),
	};
	QVERIFY(CrashDiagnostics::detect_known_injections(loaded).isEmpty());
}

void
CrashDiagnosticsTest::detect_injections_accepts_empty_input()
{
	QVERIFY(CrashDiagnostics::detect_known_injections(QStringList()).isEmpty());
	QVERIFY(CrashDiagnostics::detect_known_injections(
				QStringList{ QStringLiteral("") })
				.isEmpty());
}

void
CrashDiagnosticsTest::known_process_patterns_cover_gamepp_injectors()
{
	const QStringList patterns
		= CrashDiagnostics::known_third_party_overlay_processes();
	QVERIFY(!patterns.isEmpty());
	// 2026-11-28 现场实验认定的注入者：GPPPlatform.exe（至少结束它可让本软件
	// 存活 12s+）；GamePP.exe 为 GamePP 主程序。
	QVERIFY(patterns.contains(QStringLiteral("gppplatform.exe")));
	QVERIFY(patterns.contains(QStringLiteral("gamepp.exe")));
	for (const QString &pattern : patterns)
	{
		QCOMPARE(pattern, pattern.toLower());
		QVERIFY(pattern.endsWith(QStringLiteral(".exe")));
	}
}

void
CrashDiagnosticsTest::detect_processes_handles_case_and_dedupe()
{
	const QStringList running{
		QStringLiteral("explorer.exe"),	   QStringLiteral("GPPPlatform.exe"),
		QStringLiteral("gppplatform.EXE"), QStringLiteral("GamePP.exe"),
		QStringLiteral("Code.exe"),
	};
	const QStringList detected
		= CrashDiagnostics::detect_known_processes(running);
	QCOMPARE(detected.size(), 2);
	QCOMPARE(detected.at(0), QStringLiteral("GPPPlatform.exe"));
	QCOMPARE(detected.at(1), QStringLiteral("GamePP.exe"));
}

void
CrashDiagnosticsTest::detect_processes_ignores_unrelated()
{
	const QStringList running{
		QStringLiteral("explorer.exe"),
		QStringLiteral("QtCreator.exe"),
		QStringLiteral("vmware-vmx.exe"),
		QStringLiteral("notgamepp.exe"),
	};
	QVERIFY(CrashDiagnostics::detect_known_processes(running).isEmpty());
	QVERIFY(CrashDiagnostics::detect_known_processes(QStringList()).isEmpty());
}

void
CrashDiagnosticsTest::process_product_name_maps_gamepp()
{
	QCOMPARE(CrashDiagnostics::process_product_name(
				 QStringLiteral("C:\\GamePPSdk\\GPPPlatform.exe")),
			 QStringLiteral("GamePP（游戏加加）"));
	QVERIFY(CrashDiagnostics::process_product_name(
				QStringLiteral("GamePPLauncher.exe"))
				.contains(QStringLiteral("GamePP")));
	QVERIFY(
		CrashDiagnostics::process_product_name(QStringLiteral("explorer.exe"))
			.isEmpty());
}

void
CrashDiagnosticsTest::product_name_maps_known_families()
{
	QCOMPARE(CrashDiagnostics::injection_product_name(
				 QStringLiteral("C:\\x\\GPP64.dll")),
			 QStringLiteral("GamePP（游戏加加）"));
	QVERIFY(CrashDiagnostics::injection_product_name(
				QStringLiteral("C:\\x\\GPP32.dll"))
				.contains(QStringLiteral("GamePP")));
	QVERIFY(CrashDiagnostics::injection_product_name(
				QStringLiteral("C:\\x\\GameViewerHook64.dll"))
				.contains(QStringLiteral("GameViewer")));
	QVERIFY(CrashDiagnostics::injection_product_name(
				QStringLiteral("C:\\x\\mksSandbox.dll"))
				.contains(QStringLiteral("VMware")));
	QVERIFY(CrashDiagnostics::injection_product_name(
				QStringLiteral("C:\\Windows\\System32\\kernel32.dll"))
				.isEmpty());
}

void
CrashDiagnosticsTest::guidance_empty_without_hits()
{
	QVERIFY(CrashDiagnostics::injection_guidance(QStringList()).isEmpty());
	QVERIFY(CrashDiagnostics::injection_guidance(QStringList{ QString() })
				.isEmpty());
	QVERIFY(CrashDiagnostics::injection_guidance(QStringList(), QStringList())
				.isEmpty());
	QVERIFY(CrashDiagnostics::injection_guidance(QStringList{ QString() },
												 QStringList{ QString() })
				.isEmpty());
}

void
CrashDiagnosticsTest::guidance_mentions_gamepp_and_actions()
{
	// 用户决定（2026-11-28）：不再考虑与 GamePP 共存，指引必须是强制要求。
	const QString guidance = CrashDiagnostics::injection_guidance(
		QStringList{ QStringLiteral("GPP64.dll") });
	QVERIFY(!guidance.isEmpty());
	QVERIFY(guidance.contains(QStringLiteral("GPP64.dll")));
	QVERIFY(guidance.contains(QStringLiteral("GamePP")));
	QVERIFY(guidance.contains(QStringLiteral("退出")));
	QVERIFY(guidance.contains(QStringLiteral("crash-*.log")));
	// 强制要求与关闭步骤（用户可见文案的唯一口径）。
	QVERIFY(guidance.contains(QStringLiteral("强制要求")));
	QVERIFY(guidance.contains(QStringLiteral("必须完全退出")));
	QVERIFY(guidance.contains(QStringLiteral("GPPPlatform.exe")));
	QVERIFY(guidance.contains(QStringLiteral("不支持共存")));
	QVERIFY(guidance.contains(QStringLiteral("关闭步骤")));
	QVERIFY(guidance.contains(QStringLiteral("任务管理器")));
	QVERIFY(guidance.contains(QStringLiteral("GamePlusPlus")));
	// 用户可见文案不得出现"可共存/管理员规避/更新再试"等弱化口径。
	QVERIFY(!guidance.contains(QStringLiteral("管理员")));
	QVERIFY(!guidance.contains(QStringLiteral("更新或卸载")));
	QVERIFY(!guidance.contains(QStringLiteral("建议退出")));
	QVERIFY(!guidance.contains(QStringLiteral("至少结束")));
}

void
CrashDiagnosticsTest::guidance_with_processes_requires_exit_gamepp()
{
	// 注入者进程已运行但尚未注入（模块列表为空）时也必须给出强制提示。
	const QString guidance = CrashDiagnostics::injection_guidance(
		QStringList(), QStringList{ QStringLiteral("GPPPlatform.exe"),
									QStringLiteral("GamePP.exe") });
	QVERIFY(!guidance.isEmpty());
	QVERIFY(guidance.contains(QStringLiteral("GPPPlatform.exe")));
	QVERIFY(guidance.contains(QStringLiteral("正在运行的注入者进程")));
	QVERIFY(guidance.contains(QStringLiteral("必须完全退出")));
	QVERIFY(guidance.contains(QStringLiteral("不支持共存")));
	QVERIFY(!guidance.contains(QStringLiteral("管理员")));
	// 模块 + 进程同时命中时只在建议里说明一次 GamePP（去重聚合）。
	const QString both = CrashDiagnostics::injection_guidance(
		QStringList{ QStringLiteral("GPP64.dll") },
		QStringList{ QStringLiteral("GPPPlatform.exe") });
	QVERIFY(both.contains(QStringLiteral("已注入模块")));
	QVERIFY(both.contains(QStringLiteral("正在运行的注入者进程")));
	QCOMPARE(both.count(QStringLiteral("强制要求")), 1);
}

void
CrashDiagnosticsTest::guidance_aggregates_multiple_products()
{
	const QString guidance = CrashDiagnostics::injection_guidance(
		QStringList{ QStringLiteral("GPP64.dll"), QStringLiteral("GPP32.dll"),
					 QStringLiteral("GameViewerHook.dll"),
					 QStringLiteral("mksSandbox64.dll") });
	QVERIFY(guidance.contains(QStringLiteral("GamePP")));
	QVERIFY(guidance.contains(QStringLiteral("GameViewer")));
	QVERIFY(guidance.contains(QStringLiteral("VMware")));
	// 同一产品的多个 DLL 只给一条建议，避免重复刷屏。
	QCOMPARE(guidance.count(QStringLiteral("GamePP（游戏加加）")), 1);
}

void
CrashDiagnosticsTest::guidance_handles_unknown_modules()
{
	const QString guidance = CrashDiagnostics::injection_guidance(
		QStringList{ QStringLiteral("some-overlay.dll") });
	QVERIFY(!guidance.isEmpty());
	QVERIFY(guidance.contains(QStringLiteral("some-overlay.dll")));
	QVERIFY(guidance.contains(QStringLiteral("卸载")));
}

void
CrashDiagnosticsTest::crash_log_file_name_has_fixed_format()
{
	const QDateTime when(QDate(2026, 11, 28), QTime(18, 8, 5));
	QCOMPARE(CrashDiagnostics::crash_log_file_name(when),
			 QStringLiteral("crash-20261128-180805.log"));

	// 固定格式 crash-yyyyMMdd-HHmmss.log（设计文档与用户反馈路径都依赖它）。
	const QRegularExpression pattern(
		QStringLiteral("^crash-\\d{8}-\\d{6}\\.log$"));
	const QString current
		= CrashDiagnostics::crash_log_file_name(QDateTime::currentDateTime());
	QVERIFY(pattern.match(current).hasMatch());
}

void
CrashDiagnosticsTest::crash_log_file_name_invalid_datetime()
{
	QVERIFY(CrashDiagnostics::crash_log_file_name(QDateTime()).isEmpty());
}

void
CrashDiagnosticsTest::exception_code_description_known_and_unknown()
{
	// 2026-11-28 实测崩溃码。
	QVERIFY(CrashDiagnostics::exception_code_description(0xC0000005u)
				.contains(QStringLiteral("访问冲突")));
	QVERIFY(CrashDiagnostics::exception_code_description(0xC0000409u)
				.contains(QStringLiteral("STACK_BUFFER_OVERRUN")));
	const QString unknown
		= CrashDiagnostics::exception_code_description(0x12345678u);
	QVERIFY(unknown.contains(QStringLiteral("0x12345678")));
}

void
CrashDiagnosticsTest::handlers_install_idempotent()
{
	// 只是安装进程级过滤器（不制造崩溃、不启动 GUI）：重复调用必须安全。
	CrashDiagnostics::install_crash_handlers();
	CrashDiagnostics::install_crash_handlers();
	// 未发生崩溃时不应有崩溃日志路径。
	QVERIFY(CrashDiagnostics::last_crash_log_path().isEmpty());
}

void
CrashDiagnosticsTest::loaded_module_paths_smoke()
{
#ifdef Q_OS_WIN
	// 枚举本测试进程的模块：非空、含 DLL，且对"系统 DLL"不得误报为注入。
	const QStringList modules = CrashDiagnostics::loaded_module_paths();
	QVERIFY(!modules.isEmpty());
	bool has_dll = false;
	for (const QString &module : modules)
	{
		if (module.endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive))
		{
			has_dll = true;
			break;
		}
	}
	QVERIFY(has_dll);

	const QStringList detected
		= CrashDiagnostics::detect_known_injections(modules);
	QVERIFY(!detected.contains(QStringLiteral("kernel32.dll"),
							   Qt::CaseInsensitive));
	QVERIFY(
		!detected.contains(QStringLiteral("ntdll.dll"), Qt::CaseInsensitive));
#else
	// 非 Windows 平台不枚举模块。
	QVERIFY(CrashDiagnostics::loaded_module_paths().isEmpty());
#endif
}

void
CrashDiagnosticsTest::crash_writer_report_for_crashed_child()
{
#ifdef Q_OS_WIN
	// 端到端验证崩溃报告落盘：本测试进程以 env 令牌启动自身的一个子进程，
	// 子进程安装崩溃句柄后制造一次未处理异常并崩溃；父进程检查 logs/crash-*.log
	// 是否按约定生成且包含关键字段。整个过程不启动软件本体、不碰 GUI/引擎。
	const QString logs_directory
		= QCoreApplication::applicationDirPath() + QStringLiteral("/logs");
	QVERIFY(QDir().mkpath(logs_directory));
	const QSet<QString> before = crash_log_files(logs_directory);

	QProcess child;
	QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
	environment.insert(QStringLiteral("RESR_CRASH_DIAG_TEST_CHILD"),
					   QStringLiteral("1"));
	child.setProcessEnvironment(environment);
	child.setProcessChannelMode(QProcess::MergedChannels);
	child.start(QCoreApplication::applicationFilePath(),
				QStringList{ QStringLiteral("crash_writer_child_trigger") });
	QVERIFY2(child.waitForStarted(10000), "崩溃子测试进程未能启动");
	QVERIFY2(child.waitForFinished(20000), "崩溃子测试进程未在超时内退出");
	QCOMPARE(child.exitStatus(), QProcess::CrashExit);
	child.close();

	// 崩溃报告在子进程内 CloseHandle 后才终止，正常情况下已可见；留少量轮询余量。
	QString report;
	QString report_path;
	for (int attempt = 0; attempt < 20 && report.isEmpty(); ++attempt)
	{
		const QSet<QString> after = crash_log_files(logs_directory);
		for (const QString &path : after)
		{
			if (before.contains(path))
			{
				continue;
			}
			QFile file(path);
			if (!file.open(QIODevice::ReadOnly))
			{
				continue;
			}
			report = QString::fromUtf8(file.readAll());
			report_path = path;
			break;
		}
		if (report.isEmpty())
		{
			QTest::qWait(100);
		}
	}
	QVERIFY2(!report.isEmpty(), "崩溃子进程未写出 logs/crash-*.log");

	// 报告关键字段（缺任何一项都说明崩溃路径实现回退或写盘失败）。
	QVERIFY2(report.contains(QStringLiteral("崩溃诊断报告")),
			 qPrintable(report_path));
	QVERIFY(report.contains(QStringLiteral("异常代码：0xC0000005")));
	QVERIFY(report.contains(QStringLiteral("崩溃模块：")));
	QVERIFY(report.contains(QStringLiteral("崩溃日志：")));
	QVERIFY(report.contains(QStringLiteral("已加载模块清单")));
	QVERIFY(report.contains(QStringLiteral("命中已知注入模块")));
	QVERIFY(report.contains(QStringLiteral("已知第三方注入者进程")));
	QVERIFY(report.contains(QStringLiteral("最近日志尾部")));
	QVERIFY(report.contains(QStringLiteral("访问类型：读取")));
	QVERIFY(report.contains(QStringLiteral("处置提示")));
	QVERIFY(report.contains(QStringLiteral("强制要求")));

	// 清理本次测试产生的日志，避免污染后续测试/构建目录。
	(void)QFile::remove(report_path);
#else
	QSKIP("崩溃报告落盘测试仅在 Windows 运行");
#endif
}

void
CrashDiagnosticsTest::crash_writer_child_trigger()
{
#ifdef Q_OS_WIN
	// 该"测试"只由 crash_writer_report_for_crashed_child 以子进程方式调用；
	// 全量 ctest 直接跑到这里时必须 QSKIP，绝不能真崩掉测试进程。
	if (qEnvironmentVariableIsEmpty("RESR_CRASH_DIAG_TEST_CHILD"))
	{
		QSKIP("仅由 crash_writer_report_for_crashed_child 以子进程方式调用");
		return;
	}
	// 关闭 WER 错误框，避免子进程崩溃时阻塞父进程等待。
	(void)::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX
						 | SEM_NOOPENFILEERRORBOX);
	CrashDiagnostics::install_crash_handlers();
	// 制造一次未处理的结构化异常（与 2026-11-28 实测 GPP64.dll 崩溃同异常码
	// 0xC0000005；参数 [0]=0 读、[1]=目标地址 0，报告会记录"访问类型/目标地址"）。
	ULONG_PTR arguments[2] = { 0, 0 };
	::RaiseException(0xC0000005UL, EXCEPTION_NONCONTINUABLE, 2, arguments);
	QVERIFY2(false, "RaiseException 返回说明未处理异常过滤器未生效");
#else
	QSKIP("崩溃报告落盘测试仅在 Windows 运行");
#endif
}

QTEST_GUILESS_MAIN(CrashDiagnosticsTest)
#include "test_crash_diagnostics.moc"

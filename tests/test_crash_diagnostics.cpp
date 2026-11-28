// 崩溃防护与诊断（T4）测试骨架。
//
// 背景：2026-11-28 软件本体启动约 2s 后在 GPP64.dll（GamePP 注入 overlay）
// 内 0xc0000005 崩溃（见 Application 日志 APPCRASH）。软件无法阻止第三方 DLL
// 在自身进程内访问违例，但可以：
//   1) 启动时检测已知注入模块并给出可操作提示；
//   2) 装全局未处理异常过滤，崩溃时落盘诊断信息（模块列表/异常码/日志尾部）。
//
// 要求：注入检测与诊断分类必须是纯函数（不在测试中加载真实 DLL、不启动 GUI）。
// 本骨架仅保证构建/ctest 注册可用。

#include <QtTest/QtTest>

class CrashDiagnosticsTest : public QObject
{
	Q_OBJECT

  private slots:
	void skeleton_builds()
	{
		QVERIFY(true);
	}
};

QTEST_GUILESS_MAIN(CrashDiagnosticsTest)
#include "test_crash_diagnostics.moc"

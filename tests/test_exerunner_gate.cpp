// 跨进程引擎互斥（T3）测试骨架。
//
// 背景（2026-11-28 事故复盘）：ExeRunner 的「同一时刻最多一个引擎进程 +
// 500ms 冷却」是进程内静态状态，跨进程无效；多个测试进程/开发副本各自拉起
// Vulkan 引擎会打挂本机 NVIDIA 驱动（nvlddmkm 153 刷屏）。
//
// 任务 T3 负责实现跨进程命名互斥（Windows CreateMutex / POSIX flock）并在此
// 文件补齐测试；本骨架仅保证构建/ctest 注册可用。
//
// 纪律：本测试不得启动真实 AI 引擎（realesrgan/rife/...），只能使用
// 假可执行文件（fake engine）或纯逻辑断言。

#include <QtTest/QtTest>

class ExeRunnerGateTest : public QObject
{
	Q_OBJECT

  private slots:
	void skeleton_builds()
	{
		QVERIFY(true);
	}
};

QTEST_GUILESS_MAIN(ExeRunnerGateTest)
#include "test_exerunner_gate.moc"

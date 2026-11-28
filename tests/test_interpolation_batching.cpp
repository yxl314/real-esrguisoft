// 插帧分批（T4）测试骨架。
//
// 背景：项目历史加固 A-8（docs/design/交接文档.md）要求视频帧按 50 帧/批、
// 批间冷却，避免单个引擎进程连续处理整段帧触发 nvlddmkm 153/TDR；该加固此前
// 只覆盖超分阶段，插帧（RIFE）仍是一段帧一次性处理。任务 T4 负责补齐分批。
//
// 纪律：本测试不得启动真实 AI 引擎（rife-ncnn-vulkan 等）；分批规划与
// 拼接逻辑必须可纯函数化测试（必要时用 QImage 生成假帧）。

#include <QtTest/QtTest>

class InterpolationBatchingTest : public QObject
{
	Q_OBJECT

  private slots:
	void skeleton_builds()
	{
		QVERIFY(true);
	}
};

QTEST_GUILESS_MAIN(InterpolationBatchingTest)
#include "test_interpolation_batching.moc"

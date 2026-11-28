// ============================================================================
// 视频插帧（RIFE）单元测试
//
// 覆盖：插帧设置枚举/倍数换算、插帧参数构造、帧数换算；真实引擎用例在设置
// RESR_TEST_ENGINE=1 时才运行（由插帧分支补充）。
// ============================================================================

#include "execommand.h"
#include "mediasettings.h"

#include <QStringList>
#include <QtTest>

class InterpolationTest : public QObject
{
	Q_OBJECT

  private slots:
	void
	mode_round_trip();
	void
	multiplier_mapping();
	void
	interpolate_arguments_shape();
};

void
InterpolationTest::mode_round_trip()
{
	QCOMPARE(string_to_interpolation_mode(QStringLiteral("off")),
			 InterpolationMode::OFF);
	QCOMPARE(string_to_interpolation_mode(QStringLiteral("x2")),
			 InterpolationMode::X2);
	QCOMPARE(string_to_interpolation_mode(QStringLiteral("x4")),
			 InterpolationMode::X4);
	QCOMPARE(interpolation_mode_to_string(InterpolationMode::OFF),
			 QStringLiteral("关闭"));
	QVERIFY(!interpolation_mode_to_string(InterpolationMode::X2).isEmpty());
}

void
InterpolationTest::multiplier_mapping()
{
	QCOMPARE(interpolation_multiplier(InterpolationMode::OFF), 1);
	QCOMPARE(interpolation_multiplier(InterpolationMode::X2), 2);
	QCOMPARE(interpolation_multiplier(InterpolationMode::X4), 4);
}

void
InterpolationTest::interpolate_arguments_shape()
{
	const QStringList args = ExeCommand::interpolate_arguments(
		QStringLiteral("in"), QStringLiteral("out"), 4, GPUDevice::GPU1, true,
		QStringLiteral("bad-thread-value"),
		QStringLiteral("C:/bin/rife/rife-v4.6"), false);
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-n")) + 1),
			 QStringLiteral("4"));
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-g")) + 1),
			 QStringLiteral("1"));
	QVERIFY(args.contains(QStringLiteral("-x")));
	// 非法线程配置回退到安全默认
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-j")) + 1),
			 safe_default_thread_count());
}

QTEST_GUILESS_MAIN(InterpolationTest)
#include "test_interpolation.moc"

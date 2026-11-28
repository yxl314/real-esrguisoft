// ============================================================================
// 多引擎（Real-ESRGAN / Real-CUGAN / waifu2x / RealSR + RIFE）单元测试
//
// 覆盖：模型描述表、引擎族映射、参数构造（各引擎命令行差异）、引擎可用性探测。
// 不依赖真实 GPU / 引擎可执行文件（只用临时目录构造假布局）。
// ============================================================================

#include "enginecatalog.h"
#include "execommand.h"
#include "mediasettings.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

class EngineCatalogTest : public QObject
{
	Q_OBJECT

  private slots:
	void
	model_descriptor_table_covers_all_models();
	void
	engine_family_mapping();
	void
	realesrgan_arguments_unchanged();
	void
	realcugan_arguments();
	void
	waifu2x_arguments();
	void
	realsr_arguments();
	void
	interpolation_arguments();
	void
	engine_detection_on_fake_layout();
};

void
EngineCatalogTest::model_descriptor_table_covers_all_models()
{
	const QList<ModelType> all = all_model_types();
	QVERIFY(!all.isEmpty());
	for (const ModelType model : all)
	{
		const ModelDescriptor &descriptor = model_descriptor(model);
		QCOMPARE(descriptor.m_type, model);
		QVERIFY(!descriptor.m_engine_model.isEmpty());
		QVERIFY(!descriptor.m_supported_scales.isEmpty());
		QVERIFY(descriptor.m_supported_scales.contains(descriptor.m_default_scale));
	}
	// 三大 Real-ESRGAN 模型行为必须保持原样
	QCOMPARE(model_file_name(ModelType::REAL_ESRGAN_X4PLUS),
			 QStringLiteral("realesrgan-x4plus"));
	QCOMPARE(model_default_scale(ModelType::REAL_ESR_ANIMEVIDEOV3), 2);
}

void
EngineCatalogTest::engine_family_mapping()
{
	QCOMPARE(engine_family_name(EngineFamily::REAL_ESRGAN),
			 QStringLiteral("realesrgan"));
	QCOMPARE(engine_family_name(EngineFamily::RIFE), QStringLiteral("rife"));
	QCOMPARE(engine_executable_name(EngineFamily::REAL_CUGAN),
			 QStringLiteral("realcugan-ncnn-vulkan.exe"));
	QCOMPARE(string_to_engine_family(QStringLiteral("rife")),
			 EngineFamily::RIFE);
	QCOMPARE(model_descriptor(ModelType::REALCUGAN_SE).m_engine,
			 EngineFamily::REAL_CUGAN);
}

void
EngineCatalogTest::realesrgan_arguments_unchanged()
{
	const QStringList args = ExeCommand::upscale_arguments(
		EngineFamily::REAL_ESRGAN, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::REAL_ESRGAN_X4PLUS, 4,
		QStringLiteral("png"), GPUDevice::AUTO, false, QStringLiteral("自动"),
		QStringLiteral("1:1:2"), QStringLiteral("C:/bin/realesrgan/models"),
		false);
	QCOMPARE(args.value(0), QStringLiteral("-i"));
	QCOMPARE(args.value(1), QStringLiteral("in.png"));
	QVERIFY(args.contains(QStringLiteral("-n")));
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-n")) + 1),
			 QStringLiteral("realesrgan-x4plus"));
	// 4 倍为引擎默认，不显式传 -s
	QVERIFY(!args.contains(QStringLiteral("-s")));
	QVERIFY(args.contains(QStringLiteral("-t")));
	QVERIFY(args.contains(QStringLiteral("-j")));
}

void
EngineCatalogTest::realcugan_arguments()
{
	const QStringList args = ExeCommand::upscale_arguments(
		EngineFamily::REAL_CUGAN, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::REALCUGAN_SE, 3,
		QStringLiteral("png"), GPUDevice::GPU0, true,
		QStringLiteral("256"), QStringLiteral("1:1:2"),
		QStringLiteral("C:/bin/realcugan/models-se"), false);
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-n")) + 1),
			 QStringLiteral("0")); // 降噪等级
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-s")) + 1),
			 QStringLiteral("3"));
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-m")) + 1),
			 QStringLiteral("C:/bin/realcugan/models-se"));
	QVERIFY(args.contains(QStringLiteral("-c"))); // syncgap
	QVERIFY(args.contains(QStringLiteral("-x"))); // tta
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-g")) + 1),
			 QStringLiteral("0"));
}

void
EngineCatalogTest::waifu2x_arguments()
{
	const QStringList args = ExeCommand::upscale_arguments(
		EngineFamily::WAIFU2X, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::WAIFU2X_CUNET, 2,
		QStringLiteral("png"), GPUDevice::AUTO, false,
		QStringLiteral("自动"), QString(), QString(), false);
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-s")) + 1),
			 QStringLiteral("2"));
	QVERIFY(args.contains(QStringLiteral("-n")));
	QVERIFY(!args.contains(QStringLiteral("-c")));
}

void
EngineCatalogTest::realsr_arguments()
{
	const QStringList args = ExeCommand::upscale_arguments(
		EngineFamily::REAL_SR, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::REALSR_X4, 4,
		QStringLiteral("png"), GPUDevice::AUTO, false,
		QStringLiteral("自动"), QString(), QStringLiteral("C:/bin/realsr/models-DF2K"),
		false);
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-s")) + 1),
			 QStringLiteral("4"));
	QVERIFY(!args.contains(QStringLiteral("-n"))); // realsr 无 -n
}

void
EngineCatalogTest::interpolation_arguments()
{
	const QStringList args = ExeCommand::interpolate_arguments(
		QStringLiteral("frames"), QStringLiteral("interp"), 2,
		GPUDevice::AUTO, false, QStringLiteral("1:1:2"),
		QStringLiteral("C:/bin/rife/rife-v4.6"), false);
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-n")) + 1),
			 QStringLiteral("2"));
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-f")) + 1),
			 QStringLiteral("png"));
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-m")) + 1),
			 QStringLiteral("C:/bin/rife/rife-v4.6"));
	QVERIFY(!args.contains(QStringLiteral("-t"))); // rife 无图块参数
}

void
EngineCatalogTest::engine_detection_on_fake_layout()
{
	// 用测试进程当前目录下的临时目录，避免依赖 TEMP 环境是否可用
	QTemporaryDir dir(QDir::current().filePath(
		QStringLiteral("resr_engine_catalog_XXXXXX")));
	QVERIFY2(dir.isValid(), qPrintable(QDir::currentPath()));
	QDir root(dir.path());
	QVERIFY(root.mkpath(QStringLiteral("realesrgan/models")));
	QFile exe(root.filePath(QStringLiteral(
		"realesrgan/realesrgan-ncnn-vulkan.exe")));
	QVERIFY(exe.open(QIODevice::WriteOnly));
	exe.write("x");
	exe.close();

	const QList<EngineCatalog::EngineStatus> statuses
		= EngineCatalog::detect(dir.path());
	QVERIFY(!statuses.isEmpty());
	const auto find_status = [&statuses](EngineFamily family)
	{
		for (const EngineCatalog::EngineStatus &status : statuses)
		{
			if (status.m_family == family)
			{
				return status;
			}
		}
		return EngineCatalog::EngineStatus{};
	};
	QVERIFY(find_status(EngineFamily::REAL_ESRGAN).m_installed);
	QVERIFY(!find_status(EngineFamily::REAL_CUGAN).m_installed);
	QVERIFY(EngineCatalog::available_models(dir.path())
				.contains(ModelType::REAL_ESRGAN_X4PLUS));
	QVERIFY(!EngineCatalog::interpolation_available(dir.path()));
}

QTEST_GUILESS_MAIN(EngineCatalogTest)
#include "test_engines.moc"

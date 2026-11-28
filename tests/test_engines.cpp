// ============================================================================
// 多引擎（Real-ESRGAN / Real-CUGAN / waifu2x / RealSR + RIFE）单元测试
//
// 覆盖：模型描述表、引擎族映射、权重文件命名、参数构造（各引擎命令行差异 /
// 非法输入回退 / 降级重试）、引擎可用性探测（真实 bin + 伪造目录 + 权重缺失）、
// 图片链路「选模型 → 选引擎」分派与前置失败。
// 除 real_bin_layout_availability 外均不依赖真实 GPU / 引擎，只用临时目录
// 构造假布局；真实布局用例在缺少 bin 时 QSKIP。
// ============================================================================

#include "enginecatalog.h"
#include "execommand.h"
#include "imageprocessservice.h"
#include "mediasettings.h"
#include "processrequest.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

namespace
{

// 写非空占位文件（可用性探测要求权重文件存在且非空）；自动创建父目录。
bool
write_stub_file(const QString &v_path)
{
	const QFileInfo info(v_path);
	if (!QDir().mkpath(info.absolutePath()))
	{
		return false;
	}
	QFile file(v_path);
	if (!file.open(QIODevice::WriteOnly))
	{
		return false;
	}
	file.write("stub");
	file.close();
	return true;
}

// 在临时 bin 布局下伪造某个模型在指定倍数的权重（.param + .bin）。
// 文件名由 ExeCommand::model_weight_stem 推导，与引擎实际加载规则一致。
bool
make_fake_model_weights(const QString &v_bin_root, ModelType v_model,
						int v_scale)
{
	const QString models_dir
		= ExeCommand::models_directory(v_bin_root, v_model);
	const QString stem = ExeCommand::model_weight_stem(v_model, v_scale);
	return write_stub_file(
			   QDir(models_dir).filePath(stem + QStringLiteral(".param")))
		   && write_stub_file(
			   QDir(models_dir).filePath(stem + QStringLiteral(".bin")));
}

// 在临时 bin 布局下伪造某个插帧模型目录下的全部必需权重文件
// （必需清单来自 domain::interpolation_model_descriptor()，不在测试里重复）。
bool
make_fake_interpolation_model(const QString &v_bin_root,
							  InterpolationModel v_model)
{
	const ExeCommand::EngineInfo info
		= ExeCommand::engine_info(v_bin_root, EngineFamily::RIFE);
	const InterpolationModelDescriptor descriptor
		= interpolation_model_descriptor(v_model);
	const QString model_dir
		= QDir(info.m_directory).filePath(descriptor.m_directory);
	for (const QString &file_name : descriptor.m_required_files)
	{
		if (!write_stub_file(QDir(model_dir).filePath(file_name)))
		{
			return false;
		}
	}
	return true;
}

// 在临时 bin 布局下伪造「引擎可执行文件 + 该族全部模型默认倍数权重」。
bool
make_fake_engine_layout(const QString &v_bin_root, EngineFamily v_family)
{
	const ExeCommand::EngineInfo info
		= ExeCommand::engine_info(v_bin_root, v_family);
	if (!write_stub_file(info.m_executable))
	{
		return false;
	}
	if (v_family == EngineFamily::RIFE)
	{
		// 真实安装可能只有部分插帧模型；假布局按「全部模型齐全」构造，便于
		// 验证每个模型的可用性判定。
		for (const InterpolationModel model : all_interpolation_models())
		{
			if (!make_fake_interpolation_model(v_bin_root, model))
			{
				return false;
			}
		}
		return true;
	}
	for (const ModelType model : model_types_for_engine(v_family))
	{
		const ModelDescriptor &descriptor = model_descriptor(model);
		// 真实安装包含模型全部受支持倍数的权重（如 realcugan up2x/up3x/up4x）
		for (const int scale : descriptor.m_supported_scales)
		{
			if (!make_fake_model_weights(v_bin_root, model, scale))
			{
				return false;
			}
		}
	}
	return true;
}

// 构造「四个超分引擎 + RIFE 全部安装、权重齐全」的假 bin 布局。
bool
make_full_fake_layout(const QString &v_bin_root)
{
	for (const EngineFamily family : all_engine_families())
	{
		if (!make_fake_engine_layout(v_bin_root, family))
		{
			return false;
		}
	}
	return make_fake_engine_layout(v_bin_root, EngineFamily::RIFE);
}

// 命令行参数里 flag 后面的值（不存在返回空串）
QString
argument_value(const QStringList &v_args, const QString &v_flag)
{
	const int index = v_args.indexOf(v_flag);
	if (index < 0 || index + 1 >= v_args.size())
	{
		return QString();
	}
	return v_args.at(index + 1);
}

// 图片链路设置（模型 / 缩放 / 输出格式）
MediaSettings
image_settings(ModelType v_model, ScaleFactor v_scale,
			   OutputFormat v_format = OutputFormat::PNG)
{
	MediaSettings settings;
	settings.m_kind = MediaKind::IMAGE;
	settings.m_basic.m_model_type = v_model;
	settings.m_basic.m_scale_factor = v_scale;
	settings.m_advanced.m_output_format = v_format;
	return settings;
}

// 从测试程序目录向上搜索工程根目录下的 bin（返回空串 = 没有真实布局）。
QString
find_project_bin_directory()
{
	QDir dir(QCoreApplication::applicationDirPath());
	for (int depth = 0; depth < 10 && dir.exists(); ++depth)
	{
		const QString candidate
			= QDir::cleanPath(dir.absoluteFilePath(QStringLiteral("bin")));
		const ExeCommand::EngineInfo info
			= ExeCommand::engine_info(candidate, EngineFamily::REAL_ESRGAN);
		if (QFileInfo(info.m_executable).isFile())
		{
			return candidate;
		}
		if (!dir.cdUp())
		{
			break;
		}
	}
	return QString();
}

} // namespace

class EngineCatalogTest : public QObject
{
	Q_OBJECT

  private slots:
	void
	model_descriptor_table_covers_all_models();
	void
	engine_family_mapping();
	void
	model_weight_file_names();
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
	void
	rife_availability_reasons();
	void
	image_invocation_dispatch();
	void
	image_missing_engine_start_fails();
	void
	real_bin_layout_availability();
};

void
EngineCatalogTest::model_descriptor_table_covers_all_models()
{
	const QList<ModelType> all = all_model_types();
	QVERIFY(!all.isEmpty());

	QList<ModelType> grouped;
	for (const EngineFamily family : all_engine_families())
	{
		grouped.append(model_types_for_engine(family));
	}
	QCOMPARE(grouped.size(), all.size());

	for (const ModelType model : all)
	{
		const ModelDescriptor &descriptor = model_descriptor(model);
		QCOMPARE(descriptor.m_type, model);
		QVERIFY(!descriptor.m_engine_model.isEmpty());
		QVERIFY(!descriptor.m_model_directory.isEmpty());
		QVERIFY(!descriptor.m_supported_scales.isEmpty());
		QVERIFY(
			descriptor.m_supported_scales.contains(descriptor.m_default_scale));
		// 命令行 -n 用的模型名与领域旧接口必须一致（既有配置兼容）
		QCOMPARE(model_file_name(model), descriptor.m_engine_model);
		// 只有 realcugan / waifu2x 支持 -n 降噪等级，其余模型表固定 -1（不支持）
		if (descriptor.m_engine == EngineFamily::REAL_CUGAN
			|| descriptor.m_engine == EngineFamily::WAIFU2X)
		{
			QVERIFY(descriptor.m_default_noise_level >= -1);
			QVERIFY(descriptor.m_default_noise_level <= 3);
		}
		else
		{
			QCOMPARE(descriptor.m_default_noise_level, -1);
		}
	}

	// 三个既有 Real-ESRGAN 模型行为必须保持原样
	QCOMPARE(model_file_name(ModelType::REAL_ESRGAN_X4PLUS),
			 QStringLiteral("realesrgan-x4plus"));
	QCOMPARE(model_file_name(ModelType::REAL_ESRGAN_X4PLUS_ANIME),
			 QStringLiteral("realesrgan-x4plus-anime"));
	QCOMPARE(model_file_name(ModelType::REAL_ESR_ANIMEVIDEOV3),
			 QStringLiteral("realesr-animevideov3"));
	QCOMPARE(model_default_scale(ModelType::REAL_ESR_ANIMEVIDEOV3), 2);

	// 越界 / 未知枚举回退到第一个模型描述（UI 历史配置兜底）
	const ModelDescriptor &fallback
		= model_descriptor(static_cast<ModelType>(999));
	QCOMPARE(fallback.m_type, ModelType::REAL_ESRGAN_X4PLUS);
}

void
EngineCatalogTest::engine_family_mapping()
{
	QCOMPARE(engine_family_name(EngineFamily::REAL_ESRGAN),
			 QStringLiteral("realesrgan"));
	QCOMPARE(engine_family_name(EngineFamily::REAL_CUGAN),
			 QStringLiteral("realcugan"));
	QCOMPARE(engine_family_name(EngineFamily::WAIFU2X),
			 QStringLiteral("waifu2x"));
	QCOMPARE(engine_family_name(EngineFamily::REAL_SR),
			 QStringLiteral("realsr"));
	QCOMPARE(engine_family_name(EngineFamily::RIFE), QStringLiteral("rife"));

	// 可执行文件名按平台区分（Windows .exe / Linux 无后缀，契约 e027f43）
	for (const EngineFamily family : all_engine_families())
	{
		const QString name = engine_executable_name(family);
		QVERIFY(name.startsWith(engine_family_name(family)));
		QVERIFY(name.contains(QStringLiteral("-ncnn-vulkan")));
#if defined(Q_OS_WIN)
		QVERIFY(name.endsWith(QStringLiteral(".exe")));
#else
		QVERIFY(!name.endsWith(QStringLiteral(".exe")));
#endif
		QCOMPARE(string_to_engine_family(engine_family_name(family)), family);
	}
	QCOMPARE(string_to_engine_family(QStringLiteral("rife")),
			 EngineFamily::RIFE);
	QCOMPARE(string_to_engine_family(QStringLiteral("REALCUGAN")),
			 EngineFamily::REAL_CUGAN);
	QCOMPARE(string_to_engine_family(QStringLiteral("unknown")),
			 EngineFamily::REAL_ESRGAN);

	QCOMPARE(model_descriptor(ModelType::REALCUGAN_SE).m_engine,
			 EngineFamily::REAL_CUGAN);
	QCOMPARE(model_descriptor(ModelType::WAIFU2X_CUNET).m_engine,
			 EngineFamily::WAIFU2X);
	QCOMPARE(model_descriptor(ModelType::REALSR_X4).m_engine,
			 EngineFamily::REAL_SR);
}

void
EngineCatalogTest::model_weight_file_names()
{
	// Real-ESRGAN：单倍数模型无后缀；多倍数模型带 -x{倍数}
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REAL_ESRGAN_X4PLUS, 4),
			 QStringLiteral("realesrgan-x4plus"));
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REAL_ESRGAN_X4PLUS, 2),
			 QStringLiteral("realesrgan-x4plus"));
	QCOMPARE(
		ExeCommand::model_weight_stem(ModelType::REAL_ESRGAN_X4PLUS_ANIME, 4),
		QStringLiteral("realesrgan-x4plus-anime"));
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REAL_ESR_ANIMEVIDEOV3, 2),
			 QStringLiteral("realesr-animevideov3-x2"));
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REAL_ESR_ANIMEVIDEOV3, 3),
			 QStringLiteral("realesr-animevideov3-x3"));
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REAL_ESR_ANIMEVIDEOV3, 4),
			 QStringLiteral("realesr-animevideov3-x4"));

	// Real-CUGAN：up{倍数}x-{降噪段}（默认 -n 0 → no-denoise）
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REALCUGAN_SE, 2),
			 QStringLiteral("up2x-no-denoise"));
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REALCUGAN_SE, 3),
			 QStringLiteral("up3x-no-denoise"));
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REALCUGAN_SE, 4),
			 QStringLiteral("up4x-no-denoise"));
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REALCUGAN_PRO, 2),
			 QStringLiteral("up2x-no-denoise"));
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REALCUGAN_PRO, 3),
			 QStringLiteral("up3x-no-denoise"));

	// waifu2x：>1 倍带 scale 后缀；RealSR：x{倍数}；RIFE：flownet
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::WAIFU2X_CUNET, 2),
			 QStringLiteral("noise0_scale2.0x_model"));
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REALSR_X4, 4),
			 QStringLiteral("x4"));
	QCOMPARE(ExeCommand::model_weight_stem(ModelType::REALSR_X4, 2),
			 QStringLiteral("x4")); // realsr 只有 4 倍：收敛后仍是 x4

	// 倍数收敛：<=0 用默认倍数；不受支持时取最近受支持倍数
	QCOMPARE(ExeCommand::model_effective_scale(ModelType::REALCUGAN_SE, 0), 2);
	QCOMPARE(ExeCommand::model_effective_scale(ModelType::REALCUGAN_SE, 1), 2);
	QCOMPARE(ExeCommand::model_effective_scale(ModelType::REALCUGAN_SE, 3), 3);
	QCOMPARE(ExeCommand::model_effective_scale(ModelType::REALCUGAN_SE, 8), 4);
	QCOMPARE(ExeCommand::model_effective_scale(ModelType::REALCUGAN_PRO, 4), 3);
	QCOMPARE(ExeCommand::model_effective_scale(ModelType::WAIFU2X_CUNET, 4), 2);
	QCOMPARE(ExeCommand::model_effective_scale(ModelType::REALSR_X4, 2), 4);
	QCOMPARE(
		ExeCommand::model_effective_scale(ModelType::REAL_ESR_ANIMEVIDEOV3, 3),
		3);
}

void
EngineCatalogTest::realesrgan_arguments_unchanged()
{
	// 旧 overload 的完整参数序列（逐字符行为基线，既有测试与用户配置依赖）
	const QStringList expected = {
		QStringLiteral("-i"), QStringLiteral("C:/in/a.jpg"),
		QStringLiteral("-o"), QStringLiteral("C:/out/a.png"),
		QStringLiteral("-n"), QStringLiteral("realesrgan-x4plus-anime"),
		QStringLiteral("-f"), QStringLiteral("png"),
		QStringLiteral("-t"), QStringLiteral("256"),
		QStringLiteral("-j"), QStringLiteral("1:1:2"),
		QStringLiteral("-m"), QStringLiteral("C:/bin/realesrgan/models"),
	};
	const QStringList old_args = ExeCommand::upscale_arguments(
		QStringLiteral("C:/in/a.jpg"), QStringLiteral("C:/out/a.png"),
		QStringLiteral("realesrgan-x4plus-anime"), 4, QStringLiteral("png"),
		GPUDevice::AUTO, false, QStringLiteral("自动"), QStringLiteral("1:1:2"),
		QStringLiteral("C:/bin/realesrgan/models"));
	QCOMPARE(old_args, expected);

	// 新通用 overload 对 REAL_ESRGAN 必须委托旧实现：任意倍数（含 4 倍省略 -s）
	const QStringList new_args = ExeCommand::upscale_arguments(
		EngineFamily::REAL_ESRGAN, QStringLiteral("C:/in/a.jpg"),
		QStringLiteral("C:/out/a.png"), ModelType::REAL_ESRGAN_X4PLUS_ANIME, 2,
		QStringLiteral("png"), GPUDevice::AUTO, false, QStringLiteral("自动"),
		QStringLiteral("1:1:2"), QStringLiteral("C:/bin/realesrgan/models"),
		false);
	const QStringList expected_scale2 = {
		QStringLiteral("-i"), QStringLiteral("C:/in/a.jpg"),
		QStringLiteral("-o"), QStringLiteral("C:/out/a.png"),
		QStringLiteral("-n"), QStringLiteral("realesrgan-x4plus-anime"),
		QStringLiteral("-s"), QStringLiteral("2"),
		QStringLiteral("-f"), QStringLiteral("png"),
		QStringLiteral("-t"), QStringLiteral("256"),
		QStringLiteral("-j"), QStringLiteral("1:1:2"),
		QStringLiteral("-m"), QStringLiteral("C:/bin/realesrgan/models"),
	};
	QCOMPARE(new_args, expected_scale2);

	// 成对引号路径规范化（与 Python core.NormalizePath 一致）
	const QStringList quoted_args = ExeCommand::upscale_arguments(
		QStringLiteral("\"C:/in/a b.jpg\""),
		QStringLiteral("\"C:/out/c d.png\""),
		QStringLiteral("realesrgan-x4plus"), 4, QString(), GPUDevice::GPU1,
		true, QStringLiteral("512"), QStringLiteral("2:2:2"),
		QStringLiteral("\"C:/bin/models\""));
	QCOMPARE(argument_value(quoted_args, QStringLiteral("-i")),
			 QStringLiteral("C:/in/a b.jpg"));
	QCOMPARE(argument_value(quoted_args, QStringLiteral("-o")),
			 QStringLiteral("C:/out/c d.png"));
	QCOMPARE(argument_value(quoted_args, QStringLiteral("-m")),
			 QStringLiteral("C:/bin/models"));
	QCOMPARE(argument_value(quoted_args, QStringLiteral("-g")),
			 QStringLiteral("1"));
	QCOMPARE(argument_value(quoted_args, QStringLiteral("-j")),
			 QStringLiteral("2:2:2"));
	QVERIFY(!quoted_args.contains(QStringLiteral("-f"))); // auto 不传 -f
	QVERIFY(quoted_args.contains(QStringLiteral("-x")));

	// 旧 overload 的崩溃降级重试：-t 128 / -j 1:1:1
	const QStringList retry_args = ExeCommand::upscale_arguments(
		QStringLiteral("C:/in/a.jpg"), QStringLiteral("C:/out/a.png"),
		QStringLiteral("realesrgan-x4plus"), 4, QString(), GPUDevice::AUTO,
		false, QStringLiteral("自动"), QStringLiteral("1:2:2"), QString(),
		true);
	QCOMPARE(argument_value(retry_args, QStringLiteral("-t")),
			 QString::number(128));
	QCOMPARE(argument_value(retry_args, QStringLiteral("-j")),
			 QStringLiteral("1:1:1"));
}

void
EngineCatalogTest::realcugan_arguments()
{
	// 完整参数序列：-n 降噪（0）/-s 倍数/-c syncgap 3/-f/-g/-x/-t/-j/-m
	const QStringList args = ExeCommand::upscale_arguments(
		EngineFamily::REAL_CUGAN, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::REALCUGAN_SE, 3,
		QStringLiteral("png"), GPUDevice::GPU0, true, QStringLiteral("256"),
		QStringLiteral("1:1:2"), QStringLiteral("C:/bin/realcugan/models-se"),
		false);
	const QStringList expected = {
		QStringLiteral("-i"),
		QStringLiteral("in.png"),
		QStringLiteral("-o"),
		QStringLiteral("out.png"),
		QStringLiteral("-n"),
		QStringLiteral("0"),
		QStringLiteral("-s"),
		QStringLiteral("3"),
		QStringLiteral("-c"),
		QStringLiteral("3"),
		QStringLiteral("-f"),
		QStringLiteral("png"),
		QStringLiteral("-g"),
		QStringLiteral("0"),
		QStringLiteral("-x"),
		QStringLiteral("-t"),
		QStringLiteral("256"),
		QStringLiteral("-j"),
		QStringLiteral("1:1:2"),
		QStringLiteral("-m"),
		QStringLiteral("C:/bin/realcugan/models-se"),
	};
	QCOMPARE(args, expected);
	QCOMPARE(argument_value(args, QStringLiteral("-n")), QStringLiteral("0"));
	QCOMPARE(argument_value(args, QStringLiteral("-c")), QStringLiteral("3"));

	// 倍数收敛：SE 支持 2/3/4，1 倍收敛到 2；PRO 支持 2/3，4 倍收敛到 3
	const QStringList clamped_low = ExeCommand::upscale_arguments(
		EngineFamily::REAL_CUGAN, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::REALCUGAN_SE, 1, QString(),
		GPUDevice::AUTO, false, QStringLiteral("自动"), QString(), QString(),
		false);
	QCOMPARE(argument_value(clamped_low, QStringLiteral("-s")),
			 QStringLiteral("2"));
	const QStringList clamped_pro = ExeCommand::upscale_arguments(
		EngineFamily::REAL_CUGAN, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::REALCUGAN_PRO, 4, QString(),
		GPUDevice::AUTO, false, QStringLiteral("自动"), QString(), QString(),
		false);
	QCOMPARE(argument_value(clamped_pro, QStringLiteral("-s")),
			 QStringLiteral("3"));

	// 输出格式：jpeg 归一到 jpg；不支持的 bmp 回退 auto（不传 -f）
	const QStringList jpeg_args = ExeCommand::upscale_arguments(
		EngineFamily::REAL_CUGAN, QStringLiteral("in.png"),
		QStringLiteral("out.jpg"), ModelType::REALCUGAN_SE, 2,
		QStringLiteral("JPEG"), GPUDevice::AUTO, false, QStringLiteral("自动"),
		QString(), QString(), false);
	QCOMPARE(argument_value(jpeg_args, QStringLiteral("-f")),
			 QStringLiteral("jpg"));
	const QStringList bmp_args = ExeCommand::upscale_arguments(
		EngineFamily::REAL_CUGAN, QStringLiteral("in.png"),
		QStringLiteral("out.bmp"), ModelType::REALCUGAN_SE, 2,
		QStringLiteral("bmp"), GPUDevice::AUTO, false, QStringLiteral("自动"),
		QString(), QString(), false);
	QVERIFY(!bmp_args.contains(QStringLiteral("-f")));

	// 非法线程配置回退安全默认 1:1:2；TDR 降级重试固定 -t 128 / -j 1:1:1
	const QStringList fallback_args = ExeCommand::upscale_arguments(
		EngineFamily::REAL_CUGAN, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::REALCUGAN_SE, 2, QString(),
		GPUDevice::AUTO, false, QStringLiteral("自动"), QStringLiteral("2:2"),
		QString(), false);
	QCOMPARE(argument_value(fallback_args, QStringLiteral("-j")),
			 QStringLiteral("1:1:2"));
	const QStringList retry_args = ExeCommand::upscale_arguments(
		EngineFamily::REAL_CUGAN, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::REALCUGAN_SE, 3, QString(),
		GPUDevice::AUTO, false, QStringLiteral("自动"), QStringLiteral("1:2:2"),
		QString(), true);
	QCOMPARE(argument_value(retry_args, QStringLiteral("-t")),
			 QString::number(128));
	QCOMPARE(argument_value(retry_args, QStringLiteral("-j")),
			 QStringLiteral("1:1:1"));
	QCOMPARE(argument_value(retry_args, QStringLiteral("-n")),
			 QStringLiteral("0"));
	QCOMPARE(argument_value(retry_args, QStringLiteral("-c")),
			 QStringLiteral("3"));

	// 引擎族与模型归属不一致时以模型归属为准（防 -c/-n 落到错误引擎）
	const QStringList mismatch_args = ExeCommand::upscale_arguments(
		EngineFamily::WAIFU2X, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::REALCUGAN_SE, 2, QString(),
		GPUDevice::AUTO, false, QStringLiteral("自动"), QString(), QString(),
		false);
	QVERIFY(mismatch_args.contains(QStringLiteral("-c")));
	QCOMPARE(argument_value(mismatch_args, QStringLiteral("-n")),
			 QStringLiteral("0"));
}

void
EngineCatalogTest::waifu2x_arguments()
{
	const QStringList args = ExeCommand::upscale_arguments(
		EngineFamily::WAIFU2X, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::WAIFU2X_CUNET, 2,
		QStringLiteral("png"), GPUDevice::AUTO, false, QStringLiteral("自动"),
		QString(), QString(), false);
	QCOMPARE(argument_value(args, QStringLiteral("-n")), QStringLiteral("0"));
	QCOMPARE(argument_value(args, QStringLiteral("-s")), QStringLiteral("2"));
	QCOMPARE(argument_value(args, QStringLiteral("-f")), QStringLiteral("png"));
	QCOMPARE(argument_value(args, QStringLiteral("-t")), QString::number(256));
	QCOMPARE(argument_value(args, QStringLiteral("-j")),
			 QStringLiteral("1:1:2"));
	QVERIFY(!args.contains(QStringLiteral("-c"))); // waifu2x 无 syncgap

	// waifu2x -s 引擎支持 1/2/4/8/16/32，但本项目只暴露 2 倍模型：
	// 4 倍请求必须收敛到 2，避免加载不存在的 noise0_scale4.0x_model
	const QStringList clamp_args = ExeCommand::upscale_arguments(
		EngineFamily::WAIFU2X, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::WAIFU2X_CUNET, 4, QString(),
		GPUDevice::AUTO, false, QStringLiteral("自动"), QString(), QString(),
		false);
	QCOMPARE(argument_value(clamp_args, QStringLiteral("-s")),
			 QStringLiteral("2"));

	// 降级重试 + 模型目录
	const QStringList retry_args = ExeCommand::upscale_arguments(
		EngineFamily::WAIFU2X, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::WAIFU2X_CUNET, 2, QString(),
		GPUDevice::AUTO, false, QStringLiteral("自动"), QStringLiteral("1:2:2"),
		QStringLiteral("C:/bin/waifu2x/models-cunet"), true);
	QCOMPARE(argument_value(retry_args, QStringLiteral("-t")),
			 QString::number(128));
	QCOMPARE(argument_value(retry_args, QStringLiteral("-j")),
			 QStringLiteral("1:1:1"));
	QCOMPARE(argument_value(retry_args, QStringLiteral("-m")),
			 QStringLiteral("C:/bin/waifu2x/models-cunet"));
}

void
EngineCatalogTest::realsr_arguments()
{
	// realsr 只有 4 倍模型、无 -n：请求 2 倍也必须固定 -s 4
	const QStringList args = ExeCommand::upscale_arguments(
		EngineFamily::REAL_SR, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::REALSR_X4, 4,
		QStringLiteral("png"), GPUDevice::AUTO, false, QStringLiteral("自动"),
		QString(), QStringLiteral("C:/bin/realsr/models-DF2K"), false);
	QCOMPARE(argument_value(args, QStringLiteral("-s")), QStringLiteral("4"));
	QVERIFY(!args.contains(QStringLiteral("-n"))); // realsr 无 -n
	QVERIFY(!args.contains(QStringLiteral("-c")));
	QCOMPARE(argument_value(args, QStringLiteral("-m")),
			 QStringLiteral("C:/bin/realsr/models-DF2K"));

	const QStringList clamp_args = ExeCommand::upscale_arguments(
		EngineFamily::REAL_SR, QStringLiteral("in.png"),
		QStringLiteral("out.png"), ModelType::REALSR_X4, 2, QString(),
		GPUDevice::AUTO, false, QStringLiteral("自动"), QString(), QString(),
		false);
	QCOMPARE(argument_value(clamp_args, QStringLiteral("-s")),
			 QStringLiteral("4"));
	QVERIFY(!clamp_args.contains(QStringLiteral("-n")));
}

void
EngineCatalogTest::interpolation_arguments()
{
	// 契约（6d864c4）：rife 的 -n 是目标输出帧数（绝对帧数），不是倍数
	const QStringList args = ExeCommand::interpolate_arguments(
		QStringLiteral("frames"), QStringLiteral("interp"), 2, GPUDevice::AUTO,
		false, QStringLiteral("1:1:2"), QStringLiteral("C:/bin/rife/rife-v4.6"),
		false);
	const QStringList expected = {
		QStringLiteral("-i"), QStringLiteral("frames"),
		QStringLiteral("-o"), QStringLiteral("interp"),
		QStringLiteral("-n"), QStringLiteral("2"),
		QStringLiteral("-f"), QStringLiteral("png"),
		QStringLiteral("-j"), QStringLiteral("1:1:2"),
		QStringLiteral("-m"), QStringLiteral("C:/bin/rife/rife-v4.6"),
	};
	QCOMPARE(args, expected);
	QVERIFY(!args.contains(QStringLiteral("-t"))); // rife 无图块参数

	// 8 帧 ×2 = 16 目标帧数（绝对值）用 -n 16；TTA + GPU1
	const QStringList absolute_args = ExeCommand::interpolate_arguments(
		QStringLiteral("frames"), QStringLiteral("interp"), 16, GPUDevice::GPU1,
		true, QStringLiteral("1:1:2"),
		QStringLiteral("\"C:/bin/rife/rife-v4.6\""), false);
	QCOMPARE(argument_value(absolute_args, QStringLiteral("-n")),
			 QStringLiteral("16"));
	QCOMPARE(argument_value(absolute_args, QStringLiteral("-g")),
			 QStringLiteral("1"));
	QCOMPARE(argument_value(absolute_args, QStringLiteral("-m")),
			 QStringLiteral("C:/bin/rife/rife-v4.6"));
	QVERIFY(absolute_args.contains(QStringLiteral("-x")));

	// 非法目标帧数（<=1）不传 -n：回退引擎默认（输入帧数 ×2）
	const QStringList invalid_args = ExeCommand::interpolate_arguments(
		QStringLiteral("frames"), QStringLiteral("interp"), 0, GPUDevice::AUTO,
		false, QString(), QString(), false);
	QVERIFY(!invalid_args.contains(QStringLiteral("-n")));
	QCOMPARE(argument_value(invalid_args, QStringLiteral("-f")),
			 QStringLiteral("png"));

	// 崩溃降级重试：rife 只降 -j（没有 -t）
	const QStringList retry_args = ExeCommand::interpolate_arguments(
		QStringLiteral("frames"), QStringLiteral("interp"), 16, GPUDevice::AUTO,
		false, QStringLiteral("1:2:2"), QString(), true);
	QCOMPARE(argument_value(retry_args, QStringLiteral("-j")),
			 QStringLiteral("1:1:1"));
	QCOMPARE(argument_value(retry_args, QStringLiteral("-n")),
			 QStringLiteral("16"));
	QVERIFY(!retry_args.contains(QStringLiteral("-t")));
}

void
EngineCatalogTest::engine_detection_on_fake_layout()
{
	// 用测试进程当前目录下的临时目录，避免依赖 TEMP 环境是否可用
	QTemporaryDir dir(
		QDir::current().filePath(QStringLiteral("resr_engine_catalog_XXXXXX")));
	QVERIFY2(dir.isValid(), qPrintable(QDir::currentPath()));
	QVERIFY2(make_full_fake_layout(dir.path()), "无法创建假引擎布局");

	const auto find_status
		= [](const QList<EngineCatalog::EngineStatus> &statuses,
			 EngineFamily family)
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

	// 五个引擎全部安装且权重齐全：超分引擎全部模型可用 + RIFE 可用
	const QList<EngineCatalog::EngineStatus> statuses
		= EngineCatalog::detect(dir.path());
	QCOMPARE(statuses.size(), all_engine_families().size());
	for (const EngineFamily family : all_engine_families())
	{
		const EngineCatalog::EngineStatus status
			= find_status(statuses, family);
		QVERIFY(status.m_installed);
		QCOMPARE(status.m_models, model_types_for_engine(family));
		QVERIFY(status.m_unavailable_reason.isEmpty());
		QVERIFY(EngineCatalog::engine_unavailable_reason(dir.path(), family)
					.isEmpty());
	}
	QCOMPARE(EngineCatalog::available_models(dir.path()), all_model_types());
	QVERIFY(EngineCatalog::interpolation_available(dir.path()));
	QCOMPARE(EngineCatalog::interpolation_unavailable_reason(dir.path()),
			 QString());
	// 假 RIFE 布局写齐了全部插帧模型的必需权重：每个模型都可用
	for (const InterpolationModel model : all_interpolation_models())
	{
		QVERIFY2(EngineCatalog::interpolation_available(dir.path(), model),
				 qPrintable(interpolation_model_to_token(model)));
	}

	// 权重文件缺失（目录还在）：模型整体仍可用，但具体倍数不可用，原因含路径
	const QString cugan_se_models
		= ExeCommand::models_directory(dir.path(), ModelType::REALCUGAN_SE);
	const QString up3x_param
		= QDir(cugan_se_models)
			  .filePath(QStringLiteral("up3x-no-denoise.param"));
	QVERIFY(QFileInfo(up3x_param).isFile());
	QVERIFY(QFile::remove(up3x_param));
	QVERIFY(
		EngineCatalog::model_available(dir.path(), ModelType::REALCUGAN_SE));
	QVERIFY(EngineCatalog::model_scale_available(dir.path(),
												 ModelType::REALCUGAN_SE, 2));
	QVERIFY(!EngineCatalog::model_scale_available(dir.path(),
												  ModelType::REALCUGAN_SE, 3));
	const QString missing_reason = EngineCatalog::model_unavailable_reason(
		dir.path(), ModelType::REALCUGAN_SE, 3);
	QVERIFY2(missing_reason.contains(QStringLiteral("up3x-no-denoise.param")),
			 qPrintable(missing_reason));

	// 单个 Real-ESRGAN 模型权重缺失：只影响该模型，引擎仍有其它可用模型
	const QString esrgan_models = ExeCommand::models_directory(
		dir.path(), ModelType::REAL_ESRGAN_X4PLUS);
	QVERIFY(QFile::remove(
		QDir(esrgan_models)
			.filePath(QStringLiteral("realesrgan-x4plus.param"))));
	QVERIFY(!EngineCatalog::model_available(dir.path(),
											ModelType::REAL_ESRGAN_X4PLUS));
	QVERIFY(EngineCatalog::model_available(
		dir.path(), ModelType::REAL_ESRGAN_X4PLUS_ANIME));
	const EngineCatalog::EngineStatus esrgan_status = find_status(
		EngineCatalog::detect(dir.path()), EngineFamily::REAL_ESRGAN);
	QVERIFY(esrgan_status.m_installed);
	QVERIFY(!esrgan_status.m_models.contains(ModelType::REAL_ESRGAN_X4PLUS));
	QVERIFY(esrgan_status.m_unavailable_reason.isEmpty());

	// 整族模型目录缺失：引擎已安装但无可用模型，给出安装提示原因
	const QString waifu2x_models
		= ExeCommand::models_directory(dir.path(), ModelType::WAIFU2X_CUNET);
	QVERIFY(QDir(waifu2x_models).removeRecursively());
	const EngineCatalog::EngineStatus waifu2x_status
		= find_status(EngineCatalog::detect(dir.path()), EngineFamily::WAIFU2X);
	QVERIFY(waifu2x_status.m_installed);
	QVERIFY(waifu2x_status.m_models.isEmpty());
	QVERIFY(!waifu2x_status.m_unavailable_reason.isEmpty());
	QVERIFY(!EngineCatalog::engine_unavailable_reason(dir.path(),
													  EngineFamily::WAIFU2X)
				 .isEmpty());

	// RIFE 可执行文件缺失：插帧不可用且原因可读
	const ExeCommand::EngineInfo rife_info
		= ExeCommand::engine_info(dir.path(), EngineFamily::RIFE);
	QVERIFY(QFile::remove(rife_info.m_executable));
	QVERIFY(!EngineCatalog::interpolation_available(dir.path()));
	QVERIFY(EngineCatalog::interpolation_unavailable_reason(dir.path())
				.contains(QStringLiteral("RIFE 插帧引擎未安装")));
}

void
EngineCatalogTest::rife_availability_reasons()
{
	// 空目录：不探测、不误报可用，原因文案可读
	QVERIFY(!EngineCatalog::interpolation_available(QString()));
	QCOMPARE(EngineCatalog::interpolation_unavailable_reason(QString()),
			 QStringLiteral("引擎目录未找到"));
	QCOMPARE(EngineCatalog::interpolation_executable(QString()), QString());
	QCOMPARE(EngineCatalog::interpolation_models_root(QString()), QString());

	QTemporaryDir dir(
		QDir::current().filePath(QStringLiteral("resr_rife_reason_XXXXXX")));
	QVERIFY2(dir.isValid(), qPrintable(QDir::currentPath()));
	const ExeCommand::EngineInfo info
		= ExeCommand::engine_info(dir.path(), EngineFamily::RIFE);
	QCOMPARE(EngineCatalog::interpolation_executable(dir.path()),
			 info.m_executable);
	QCOMPARE(EngineCatalog::interpolation_models_root(dir.path()),
			 info.m_directory);

	// 只有可执行文件：默认模型（v4.6）原因是模型目录缺失，且包含模型名
	QVERIFY(write_stub_file(info.m_executable));
	{
		const QString reason
			= EngineCatalog::interpolation_unavailable_reason(dir.path());
		QVERIFY(reason.contains(QStringLiteral("RIFE 模型目录缺失")));
		QVERIFY2(reason.contains(interpolation_model_descriptor(
									 InterpolationModel::RIFE_V46)
									 .m_display_name),
				 qPrintable(reason));
	}
	// 全部模型都不可用（同一个可执行文件、模型目录都缺）
	for (const InterpolationModel model : all_interpolation_models())
	{
		QVERIFY(!EngineCatalog::interpolation_available(dir.path(), model));
	}

	// v4.6 模型目录存在但没有权重：原因是具体权重文件缺失（含模型名）
	const InterpolationModelDescriptor v46_descriptor
		= interpolation_model_descriptor(InterpolationModel::RIFE_V46);
	const QString v46_model_dir
		= QDir(info.m_directory).filePath(v46_descriptor.m_directory);
	QVERIFY(QDir().mkpath(v46_model_dir));
	{
		const QString reason
			= EngineCatalog::interpolation_unavailable_reason(dir.path());
		QVERIFY2(reason.contains(QStringLiteral("flownet.param"))
					 || reason.contains(QStringLiteral("flownet.bin")),
				 qPrintable(reason));
		QVERIFY2(reason.contains(v46_descriptor.m_display_name),
				 qPrintable(reason));
	}

	// v4.6 权重齐全：默认模型可用，其它模型仍不可用（原因含各自模型名）
	QVERIFY(make_fake_interpolation_model(dir.path(),
										  InterpolationModel::RIFE_V46));
	QVERIFY(EngineCatalog::interpolation_available(dir.path()));
	QCOMPARE(EngineCatalog::interpolation_unavailable_reason(dir.path()),
			 QString());
	for (const InterpolationModel model :
		 { InterpolationModel::RIFE_ANIME, InterpolationModel::RIFE_HD,
		   InterpolationModel::RIFE_UHD })
	{
		QVERIFY(!EngineCatalog::interpolation_available(dir.path(), model));
		const QString model_reason
			= EngineCatalog::interpolation_unavailable_reason(dir.path(),
															  model);
		QVERIFY2(model_reason.contains(
					 interpolation_model_descriptor(model).m_display_name),
				 qPrintable(model_reason));
		QVERIFY2(model_reason.contains(QStringLiteral("RIFE 模型目录缺失")),
				 qPrintable(model_reason));
	}
	QVERIFY(
		EngineCatalog::engine_unavailable_reason(dir.path(), EngineFamily::RIFE)
			.isEmpty());

	// anime 权重齐全后可用；删掉一个必需文件（fusionnet.bin）→ 原因含模型名
	// 与具体缺失文件，且只影响 anime，不影响默认模型 v4.6。
	QVERIFY(make_fake_interpolation_model(dir.path(),
										  InterpolationModel::RIFE_ANIME));
	QVERIFY(EngineCatalog::interpolation_available(
		dir.path(), InterpolationModel::RIFE_ANIME));
	const InterpolationModelDescriptor anime_descriptor
		= interpolation_model_descriptor(InterpolationModel::RIFE_ANIME);
	const QString anime_dir
		= QDir(info.m_directory).filePath(anime_descriptor.m_directory);
	QVERIFY(QFile::remove(
		QDir(anime_dir).filePath(QStringLiteral("fusionnet.bin"))));
	{
		const QString anime_reason
			= EngineCatalog::interpolation_unavailable_reason(
				dir.path(), InterpolationModel::RIFE_ANIME);
		QVERIFY2(anime_reason.contains(anime_descriptor.m_display_name),
				 qPrintable(anime_reason));
		QVERIFY2(anime_reason.contains(QStringLiteral("fusionnet.bin")),
				 qPrintable(anime_reason));
	}
	QVERIFY(EngineCatalog::interpolation_available(dir.path()));

	// 0 字节权重不算完整（残缺下载）：写回空文件后 anime 仍不可用。
	{
		QFile empty_weight(
			QDir(anime_dir).filePath(QStringLiteral("fusionnet.bin")));
		QVERIFY(empty_weight.open(QIODevice::WriteOnly));
		empty_weight.close();
	}
	QVERIFY(!EngineCatalog::interpolation_available(
		dir.path(), InterpolationModel::RIFE_ANIME));
	QVERIFY(make_fake_interpolation_model(dir.path(),
										  InterpolationModel::RIFE_ANIME));

	// HD / UHD 权重齐全后全部模型可用。
	QVERIFY(
		make_fake_interpolation_model(dir.path(), InterpolationModel::RIFE_HD));
	QVERIFY(make_fake_interpolation_model(dir.path(),
										  InterpolationModel::RIFE_UHD));
	for (const InterpolationModel model : all_interpolation_models())
	{
		QVERIFY2(EngineCatalog::interpolation_available(dir.path(), model),
				 qPrintable(interpolation_model_to_token(model)));
		QCOMPARE(
			EngineCatalog::interpolation_unavailable_reason(dir.path(), model),
			QString());
	}

	// 删除 UHD 模型目录：只有 UHD 不可用，其余模型与默认模型不受影响。
	const QString uhd_dir = QDir(info.m_directory)
								.filePath(interpolation_model_descriptor(
											  InterpolationModel::RIFE_UHD)
											  .m_directory);
	QVERIFY(QDir(uhd_dir).removeRecursively());
	QVERIFY(EngineCatalog::interpolation_available(dir.path()));
	QVERIFY(EngineCatalog::interpolation_available(
		dir.path(), InterpolationModel::RIFE_ANIME));
	QVERIFY(!EngineCatalog::interpolation_available(
		dir.path(), InterpolationModel::RIFE_UHD));
	{
		const QString uhd_reason
			= EngineCatalog::interpolation_unavailable_reason(
				dir.path(), InterpolationModel::RIFE_UHD);
		QVERIFY2(uhd_reason.contains(QStringLiteral("RIFE 模型目录缺失")),
				 qPrintable(uhd_reason));
	}
}

void
EngineCatalogTest::image_invocation_dispatch()
{
	QTemporaryDir dir(
		QDir::current().filePath(QStringLiteral("resr_image_dispatch_XXXXXX")));
	QVERIFY2(dir.isValid(), qPrintable(QDir::currentPath()));
	QVERIFY2(make_full_fake_layout(dir.path()), "无法创建假引擎布局");
	const QString bin = dir.path();
	const QString input = QDir(bin).filePath(QStringLiteral("in.png"));
	const QString output = QDir(bin).filePath(QStringLiteral("out.png"));

	// Real-ESRGAN：与旧 overload 逐字符一致（走旧 models 目录）
	{
		const MediaSettings settings = image_settings(
			ModelType::REAL_ESRGAN_X4PLUS_ANIME, ScaleFactor::SCALE4X);
		const ImageProcessService::EngineInvocation invocation
			= ImageProcessService::engine_invocation(
				bin, settings, input, output, QStringLiteral("png"), false);
		QVERIFY2(invocation.m_error.isEmpty(), qPrintable(invocation.m_error));
		QCOMPARE(invocation.m_family, EngineFamily::REAL_ESRGAN);
		QCOMPARE(invocation.m_program, ExeCommand::realesrgan_executable(bin));
		QCOMPARE(invocation.m_models_directory,
				 ExeCommand::models_directory(bin));
		const QStringList expected = ExeCommand::upscale_arguments(
			input, output, model_file_name(ModelType::REAL_ESRGAN_X4PLUS_ANIME),
			4, QStringLiteral("png"), GPUDevice::AUTO, false,
			settings.m_advanced.m_tile_size, settings.m_advanced.m_thread_count,
			ExeCommand::models_directory(bin), false);
		QCOMPARE(invocation.m_arguments, expected);
	}

	// Real-CUGAN SE 3 倍：realesrgan 之外的引擎族按模型分派 exe / 模型目录 / 参数
	{
		const MediaSettings settings
			= image_settings(ModelType::REALCUGAN_SE, ScaleFactor::SCALE3X);
		const ImageProcessService::EngineInvocation invocation
			= ImageProcessService::engine_invocation(
				bin, settings, input, output, QStringLiteral("png"), false);
		QVERIFY2(invocation.m_error.isEmpty(), qPrintable(invocation.m_error));
		QCOMPARE(invocation.m_family, EngineFamily::REAL_CUGAN);
		QCOMPARE(invocation.m_program,
				 ExeCommand::engine_executable(bin, ModelType::REALCUGAN_SE));
		QCOMPARE(invocation.m_models_directory,
				 ExeCommand::models_directory(bin, ModelType::REALCUGAN_SE));
		QCOMPARE(argument_value(invocation.m_arguments, QStringLiteral("-s")),
				 QStringLiteral("3"));
		QCOMPARE(argument_value(invocation.m_arguments, QStringLiteral("-n")),
				 QStringLiteral("0"));
		QCOMPARE(argument_value(invocation.m_arguments, QStringLiteral("-c")),
				 QStringLiteral("3"));
	}

	// waifu2x（-n + -s，无 -c）与 RealSR（只有 -s 4，无 -n）
	{
		const MediaSettings waifu2x_settings
			= image_settings(ModelType::WAIFU2X_CUNET, ScaleFactor::SCALE2X);
		const ImageProcessService::EngineInvocation waifu2x_invocation
			= ImageProcessService::engine_invocation(
				bin, waifu2x_settings, input, output, QStringLiteral("png"),
				false);
		QVERIFY2(waifu2x_invocation.m_error.isEmpty(),
				 qPrintable(waifu2x_invocation.m_error));
		QCOMPARE(waifu2x_invocation.m_program,
				 ExeCommand::engine_executable(bin, ModelType::WAIFU2X_CUNET));
		QCOMPARE(argument_value(waifu2x_invocation.m_arguments,
								QStringLiteral("-n")),
				 QStringLiteral("0"));
		QCOMPARE(argument_value(waifu2x_invocation.m_arguments,
								QStringLiteral("-s")),
				 QStringLiteral("2"));
		QVERIFY(!waifu2x_invocation.m_arguments.contains(QStringLiteral("-c")));

		const MediaSettings realsr_settings
			= image_settings(ModelType::REALSR_X4, ScaleFactor::SCALE4X);
		const ImageProcessService::EngineInvocation realsr_invocation
			= ImageProcessService::engine_invocation(
				bin, realsr_settings, input, output, QStringLiteral("png"),
				false);
		QVERIFY2(realsr_invocation.m_error.isEmpty(),
				 qPrintable(realsr_invocation.m_error));
		QCOMPARE(realsr_invocation.m_program,
				 ExeCommand::engine_executable(bin, ModelType::REALSR_X4));
		QCOMPARE(
			argument_value(realsr_invocation.m_arguments, QStringLiteral("-s")),
			QStringLiteral("4"));
		QVERIFY(!realsr_invocation.m_arguments.contains(QStringLiteral("-n")));
	}

	// Real-ESRGAN 保持旧行为：模型权重缺失也不前置失败（既有假引擎测试依赖）
	{
		QTemporaryDir esrgan_dir(QDir::current().filePath(
			QStringLiteral("resr_image_esrgan_only_XXXXXX")));
		QVERIFY(esrgan_dir.isValid());
		QVERIFY(
			write_stub_file(ExeCommand::engine_info(esrgan_dir.path(),
													EngineFamily::REAL_ESRGAN)
								.m_executable));
		QVERIFY(QDir().mkpath(ExeCommand::models_directory(esrgan_dir.path())));
		const MediaSettings settings = image_settings(
			ModelType::REAL_ESRGAN_X4PLUS, ScaleFactor::SCALE4X);
		const ImageProcessService::EngineInvocation invocation
			= ImageProcessService::engine_invocation(
				esrgan_dir.path(), settings, input, output,
				QStringLiteral("png"), false);
		QVERIFY2(invocation.m_error.isEmpty(), qPrintable(invocation.m_error));
		QVERIFY(!invocation.m_arguments.isEmpty());
	}

	// 新引擎族引擎缺失 / 权重缺失：前置失败并给出可读原因（不启动进程）
	{
		QTemporaryDir missing_dir(QDir::current().filePath(
			QStringLiteral("resr_image_missing_XXXXXX")));
		QVERIFY(missing_dir.isValid());
		const MediaSettings settings
			= image_settings(ModelType::REALCUGAN_SE, ScaleFactor::SCALE2X);
		const ImageProcessService::EngineInvocation missing
			= ImageProcessService::engine_invocation(
				missing_dir.path(), settings, input, output,
				QStringLiteral("png"), false);
		QVERIFY(!missing.m_error.isEmpty());
		QVERIFY2(missing.m_error.contains(QStringLiteral("超分引擎未安装")),
				 qPrintable(missing.m_error));
		QVERIFY(missing.m_arguments.isEmpty());

		// 引擎存在但模型目录为空：模型权重文件缺失
		QVERIFY(
			write_stub_file(ExeCommand::engine_info(missing_dir.path(),
													EngineFamily::REAL_CUGAN)
								.m_executable));
		QVERIFY(QDir().mkpath(ExeCommand::models_directory(
			missing_dir.path(), ModelType::REALCUGAN_SE)));
		const ImageProcessService::EngineInvocation no_weights
			= ImageProcessService::engine_invocation(
				missing_dir.path(), settings, input, output,
				QStringLiteral("png"), false);
		QVERIFY(!no_weights.m_error.isEmpty());
		QVERIFY2(
			no_weights.m_error.contains(QStringLiteral("模型权重文件缺失")),
			qPrintable(no_weights.m_error));
	}
}

void
EngineCatalogTest::image_missing_engine_start_fails()
{
	QTemporaryDir dir(QDir::current().filePath(
		QStringLiteral("resr_image_start_fail_XXXXXX")));
	QVERIFY2(dir.isValid(), qPrintable(QDir::currentPath()));
	const QString bin = QDir(dir.path()).filePath(QStringLiteral("bin"));
	QVERIFY(make_fake_engine_layout(bin, EngineFamily::REAL_ESRGAN));

	const QString input
		= QDir(dir.path()).filePath(QStringLiteral("input.png"));
	QImage image(8, 8, QImage::Format_RGB32);
	image.fill(Qt::red);
	QVERIFY(image.save(input, "PNG"));

	// 选了 Real-CUGAN 模型但只装了 Real-ESRGAN：任务必须同步失败（不启动进程），
	// 且通过 finished 信号给出「引擎未安装」的可读原因。
	{
		ProcessRequest request;
		request.m_kind = MediaKind::IMAGE;
		request.m_mode = ProcessMode::SINGLE_FILE;
		request.m_input_path = input;
		request.m_output_path
			= QDir(dir.path()).filePath(QStringLiteral("out"));
		request.m_settings
			= image_settings(ModelType::REALCUGAN_SE, ScaleFactor::SCALE2X);
		ImageProcessService service;
		service.set_bin_directory(bin);
		QSignalSpy finished_spy(&service, &MediaProcessService::finished);
		QVERIFY(!service.start(request));
		QCOMPARE(service.state(), ProcessState::FAILED);
		QCOMPARE(finished_spy.count(), 1);
		const QList<QVariant> arguments = finished_spy.at(0);
		QVERIFY(!arguments.at(0).toBool());
		QVERIFY2(arguments.at(1).toString().contains(
					 QStringLiteral("超分引擎未安装")),
				 qPrintable(arguments.at(1).toString()));
	}

	// 引擎已安装但模型权重缺失：同样同步失败，原因指向具体缺失文件。
	{
		QVERIFY(write_stub_file(
			ExeCommand::engine_info(bin, EngineFamily::REAL_CUGAN)
				.m_executable));
		QVERIFY(QDir().mkpath(
			ExeCommand::models_directory(bin, ModelType::REALCUGAN_SE)));
		ProcessRequest request;
		request.m_kind = MediaKind::IMAGE;
		request.m_mode = ProcessMode::SINGLE_FILE;
		request.m_input_path = input;
		request.m_output_path
			= QDir(dir.path()).filePath(QStringLiteral("out"));
		request.m_settings
			= image_settings(ModelType::REALCUGAN_SE, ScaleFactor::SCALE2X);
		ImageProcessService service;
		service.set_bin_directory(bin);
		QSignalSpy finished_spy(&service, &MediaProcessService::finished);
		QVERIFY(!service.start(request));
		QCOMPARE(service.state(), ProcessState::FAILED);
		QCOMPARE(finished_spy.count(), 1);
		QVERIFY2(finished_spy.at(0).at(1).toString().contains(
					 QStringLiteral("模型权重文件缺失")),
				 qPrintable(finished_spy.at(0).at(1).toString()));
	}
}

void
EngineCatalogTest::real_bin_layout_availability()
{
	const QString bin = find_project_bin_directory();
	if (bin.isEmpty())
	{
		QSKIP("未找到真实 bin 布局（引擎未入库或未执行 tools/fetch-engines），"
			  "跳过真实布局可用性检查");
	}

	// Real-ESRGAN 随仓库入库：三个既有模型必须可用
	const QList<ModelType> available = EngineCatalog::available_models(bin);
	QVERIFY(available.contains(ModelType::REAL_ESRGAN_X4PLUS));
	QVERIFY(available.contains(ModelType::REAL_ESRGAN_X4PLUS_ANIME));
	QVERIFY(available.contains(ModelType::REAL_ESR_ANIMEVIDEOV3));

	// 其它引擎：装了才断言（未下载引擎的开发机允许缺失，UI 只展示可用模型）
	for (const EngineFamily family : all_engine_families())
	{
		const ExeCommand::EngineInfo info
			= ExeCommand::engine_info(bin, family);
		if (!QFileInfo(info.m_executable).isFile())
		{
			continue;
		}
		QVERIFY2(
			EngineCatalog::engine_unavailable_reason(bin, family).isEmpty(),
			qPrintable(EngineCatalog::engine_unavailable_reason(bin, family)));
		for (const ModelType model : model_types_for_engine(family))
		{
			QVERIFY2(EngineCatalog::model_available(bin, model),
					 qPrintable(
						 EngineCatalog::model_unavailable_reason(bin, model)));
			for (const int scale : model_descriptor(model).m_supported_scales)
			{
				QVERIFY2(
					EngineCatalog::model_scale_available(bin, model, scale),
					qPrintable(EngineCatalog::model_unavailable_reason(
						bin, model, scale)));
			}
		}
	}

	// RIFE：装了才要求可用，且缺失原因必须为空
	if (QFileInfo(EngineCatalog::interpolation_executable(bin)).isFile())
	{
		QVERIFY(EngineCatalog::interpolation_available(bin));
		QCOMPARE(EngineCatalog::interpolation_unavailable_reason(bin),
				 QString());
	}
}

QTEST_GUILESS_MAIN(EngineCatalogTest)
#include "test_engines.moc"

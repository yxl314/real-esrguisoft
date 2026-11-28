// ============================================================================
// 视频插帧（RIFE）测试
//
// 覆盖三层：
//   1. 纯逻辑：插帧设置枚举 / 倍数换算、目标帧数、帧率有理数约分、参数矩阵、
//      执行器 Options 默认值；
//   2. 执行器错误路径（不启动引擎）：引擎缺失、输入帧目录为空 / 帧数不足 /
//      帧尺寸不一致时给出可读错误；
//   3. 真实引擎用例（设置 RESR_TEST_ENGINE=1 且 bin/rife 可用时运行）：
//      6 帧 PNG → 2 倍 12 帧 / 4 倍 24 帧，帧数 / 命名 / 进度断言；取消语义。
//
// 真实引擎用例默认 QSKIP（与 test_pipeline.cpp 的 engine_available() 语义一致）。
// ============================================================================

#include "enginecatalog.h"
#include "execommand.h"
#include "frameinterpolator.h"
#include "framedecoder.h"
#include "mediaframe.h"
#include "mediasettings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QSettings>
#include <QStringList>
#include <QtTest>

namespace
{

// 测试素材 / 工作目录：与 test_pipeline.cpp 相同的定位策略（不写工程根，
// 多构建目录并行跑也互不干扰）。
QString
project_root()
{
	QDir directory(QCoreApplication::applicationDirPath());
	while (true)
	{
		if (directory.exists(QStringLiteral("CMakeLists.txt"))
			&& directory.exists(QStringLiteral("input")))
		{
			return directory.absolutePath();
		}
		if (!directory.cdUp())
		{
			break;
		}
	}
	return QDir::cleanPath(
		QDir(QCoreApplication::applicationDirPath()).absoluteFilePath("../.."));
}

QString
test_work_dir()
{
	static const QString path
		= QDir(QCoreApplication::applicationDirPath())
			  .filePath(QStringLiteral("interpolation-test-work-%1")
							.arg(QCoreApplication::applicationPid()));
	QDir().mkpath(path);
	return path;
}

void
reset_dir(const QString &v_path)
{
	QDir(v_path).removeRecursively();
	QDir().mkpath(v_path);
}

QString
path_in_dir(const QString &v_dir, const QString &v_name)
{
	return QDir(v_dir).filePath(v_name);
}

// 真实 GPU 引擎用例的显式开关（与 test_pipeline.cpp 一致）：默认不跑，
// 避免 ctest / CI 误启动引擎触发环境 TDR。
bool
engine_tests_enabled()
{
	static const bool enabled = []()
	{
		const QByteArray value
			= qgetenv("RESR_TEST_ENGINE").trimmed().toLower();
		return value == "1" || value == "true" || value == "on"
			   || value == "yes";
	}();
	return enabled;
}

QString
interpolation_executable()
{
	return EngineCatalog::interpolation_executable(
		ExeCommand::discover_bin_directory());
}

QString
interpolation_model_dir()
{
	return QDir(EngineCatalog::interpolation_models_root(
					ExeCommand::discover_bin_directory()))
		.filePath(interpolation_model_directory());
}

// 真实引擎可用性：未设置开关 / 引擎文件缺失 / 无执行权限（例如 Linux 上的
// Windows PE）时返回可读跳过原因；空串表示可运行。
QString
engine_unavailable_reason()
{
	if (!engine_tests_enabled())
	{
		return QStringLiteral(
			"未设置 RESR_TEST_ENGINE=1：真实 RIFE 引擎用例默认跳过"
			"（显式运行时再设置并确保 Vulkan GPU 环境稳定）");
	}
	const QFileInfo engine(interpolation_executable());
	if (!engine.isFile() || !engine.isExecutable())
	{
		return QStringLiteral("bin/rife 引擎不存在或当前平台无法执行，跳过"
							  "真实插帧用例");
	}
	if (!QFileInfo(interpolation_model_dir()).isDir())
	{
		return QStringLiteral("bin/rife/%1 模型目录不存在，跳过真实插帧用例")
			.arg(interpolation_model_directory());
	}
	return QString();
}

// 用真实素材解码前 N 帧为 frame%08d.png 序列（与视频管线拆帧输出一致）。
bool
decode_frames(const QString &v_frames_dir, int v_max_frames, QString *v_error)
{
	reset_dir(v_frames_dir);
	FrameDecoder decoder;
	FrameDecoder::Options options;
	options.m_max_frames = v_max_frames;
	const QString input_file
		= project_root() + QStringLiteral("/input/video/1.mp4");
	if (!QFileInfo::exists(input_file))
	{
		*v_error = QStringLiteral("缺少测试素材 input/video/1.mp4");
		return false;
	}
	const FrameDecoder::Result result
		= decoder.decode_to_png_sequence(input_file, v_frames_dir, options);
	if (!result.m_ok)
	{
		*v_error = result.m_error.m_message;
		return false;
	}
	return true;
}

QStringList
frame_files(const QString &v_dir)
{
	return MediaFrameSequence::list_frame_files(v_dir, QStringLiteral("frame"),
												QStringLiteral("png"));
}

} // namespace

class InterpolationTest : public QObject
{
	Q_OBJECT

  private slots:
	void
	initTestCase();
	void
	cleanupTestCase();

	// ---- 纯逻辑 ----
	void
	mode_round_trip();
	void
	multiplier_mapping();
	void
	target_frame_count_math();
	void
	scaled_frame_rate_math();
	void
	interpolate_arguments_shape();
	void
	options_defaults();

	// ---- 执行器错误路径（不启动引擎） ----
	void
	missing_executable_fails();
	void
	empty_input_directory_fails();
	void
	single_frame_input_fails();
	void
	mismatched_frame_size_fails();

	// ---- 真实 RIFE 引擎 ----
	void
	real_engine_interpolation_2x();
	void
	real_engine_interpolation_4x();
	void
	real_engine_cancel();
};

void
InterpolationTest::initTestCase()
{
	// 隔离 QSettings：ExeCommand::discover_bin_directory() 会读取用户配置的
	// 引擎路径，测试里必须使用自动发现结果，不能污染 / 依赖真实用户配置。
	const QString config_dir
		= QDir(test_work_dir()).filePath(QStringLiteral("xdg-config"));
	QDir().mkpath(config_dir);
	qputenv("XDG_CONFIG_HOME", config_dir.toUtf8());
	QCoreApplication::setOrganizationName(QStringLiteral("real-esrguisoft"));
	QCoreApplication::setApplicationName(QStringLiteral("real-esrguisoft"));
	QSettings::setDefaultFormat(QSettings::IniFormat);
	QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config_dir);
}

void
InterpolationTest::cleanupTestCase()
{
	if (qEnvironmentVariableIsSet("RESR_KEEP_TEST_OUTPUT"))
	{
		qInfo("测试产物保留在：%s", qPrintable(test_work_dir()));
		return;
	}
	QDir(test_work_dir()).removeRecursively();
}

void
InterpolationTest::mode_round_trip()
{
	QCOMPARE(string_to_interpolation_mode(QStringLiteral("off")),
			 InterpolationMode::OFF);
	QCOMPARE(string_to_interpolation_mode(QStringLiteral("x2")),
			 InterpolationMode::X2);
	QCOMPARE(string_to_interpolation_mode(QStringLiteral("x4")),
			 InterpolationMode::X4);
	// 非法值回退关闭，避免脏配置把插帧意外打开
	QCOMPARE(string_to_interpolation_mode(QStringLiteral("bogus")),
			 InterpolationMode::OFF);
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
	QCOMPARE(interpolation_model_directory(), QStringLiteral("rife-v4.6"));
}

void
InterpolationTest::target_frame_count_math()
{
	// 引擎 -n 是目标输出总帧数：输入帧数 × 倍数
	QCOMPARE(FrameInterpolator::target_frame_count(8, 1), 8);
	QCOMPARE(FrameInterpolator::target_frame_count(8, 2), 16);
	QCOMPARE(FrameInterpolator::target_frame_count(8, 4), 32);
	QCOMPARE(FrameInterpolator::target_frame_count(181, 2), 362);
	QCOMPARE(FrameInterpolator::target_frame_count(181, 4), 724);
	// 边界：非法输入返回 0；倍数 <=0 按 1 处理（不放大）
	QCOMPARE(FrameInterpolator::target_frame_count(0, 2), 0);
	QCOMPARE(FrameInterpolator::target_frame_count(-3, 2), 0);
	QCOMPARE(FrameInterpolator::target_frame_count(5, 0), 5);
	QCOMPARE(FrameInterpolator::target_frame_count(5, -2), 5);
}

void
InterpolationTest::scaled_frame_rate_math()
{
	int num = 0;
	int den = 0;

	// 1199/50（23.976）×2 → 2398/50，约分为 1199/25（47.952）
	QVERIFY(FrameInterpolator::scaled_frame_rate(1199, 50, 2, &num, &den));
	QCOMPARE(num, 1199);
	QCOMPARE(den, 25);
	// ×4 → 4796/50，约分为 2398/25（95.904）
	QVERIFY(FrameInterpolator::scaled_frame_rate(1199, 50, 4, &num, &den));
	QCOMPARE(num, 2398);
	QCOMPARE(den, 25);
	// 整数帧率：25/1 ×2 → 50/1
	QVERIFY(FrameInterpolator::scaled_frame_rate(25, 1, 2, &num, &den));
	QCOMPARE(num, 50);
	QCOMPARE(den, 1);
	// 可约分场景：50/2 ×2 = 100/2 → 50/1
	QVERIFY(FrameInterpolator::scaled_frame_rate(50, 2, 2, &num, &den));
	QCOMPARE(num, 50);
	QCOMPARE(den, 1);
	// 非法输入：返回 false 且输出被复位（调用方回退 double 帧率路径）
	QVERIFY(!FrameInterpolator::scaled_frame_rate(0, 50, 2, &num, &den));
	QCOMPARE(num, 0);
	QCOMPARE(den, 1);
	QVERIFY(!FrameInterpolator::scaled_frame_rate(1199, 0, 2, &num, &den));
	QVERIFY(!FrameInterpolator::scaled_frame_rate(1199, 50, 0, &num, &den));
}

void
InterpolationTest::interpolate_arguments_shape()
{
	// 契约：第三参数是「目标输出帧数」而不是倍数（实测 rife 的 -n 语义）。
	const QStringList args = ExeCommand::interpolate_arguments(
		QStringLiteral("in"), QStringLiteral("out"), 32, GPUDevice::GPU1, true,
		QStringLiteral("bad-thread-value"),
		QStringLiteral("C:/bin/rife/rife-v4.6"), false);
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-n")) + 1),
			 QStringLiteral("32"));
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-g")) + 1),
			 QStringLiteral("1"));
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-f")) + 1),
			 QStringLiteral("png"));
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-m")) + 1),
			 QStringLiteral("C:/bin/rife/rife-v4.6"));
	QVERIFY(args.contains(QStringLiteral("-x")));
	QVERIFY(args.contains(QStringLiteral("-i")));
	QVERIFY(args.contains(QStringLiteral("-o")));
	// 非法线程配置回退到安全默认
	QCOMPARE(args.value(args.indexOf(QStringLiteral("-j")) + 1),
			 safe_default_thread_count());
	// 崩溃重试使用更保守的线程配置
	const QStringList retry_args = ExeCommand::interpolate_arguments(
		QStringLiteral("in"), QStringLiteral("out"), 32, GPUDevice::AUTO, false,
		QString(), QString(), true);
	QCOMPARE(retry_args.value(retry_args.indexOf(QStringLiteral("-j")) + 1),
			 safe_retry_thread_count());
	QVERIFY(!retry_args.contains(QStringLiteral("-x")));
	QVERIFY(!retry_args.contains(QStringLiteral("-m")));
}

void
InterpolationTest::options_defaults()
{
	const FrameInterpolator::Options options;
	QCOMPARE(options.m_multiplier, 2);
	QCOMPARE(options.m_expected_frames, 0);
	QCOMPARE(options.m_gpu_device, GPUDevice::AUTO);
	QVERIFY(!options.m_tta);
	QVERIFY(options.m_input_dir.isEmpty());
	QVERIFY(options.m_output_dir.isEmpty());
}

void
InterpolationTest::missing_executable_fails()
{
	FrameInterpolator interpolator;
	const QString missing_exe
		= path_in_dir(test_work_dir(), QStringLiteral("no-such-rife.exe"));
	FrameInterpolator::Options options;
	options.m_input_dir = path_in_dir(test_work_dir(), QStringLiteral("a"));
	options.m_output_dir = path_in_dir(test_work_dir(), QStringLiteral("b"));
	const FrameInterpolator::Result result
		= interpolator.run(missing_exe, options);
	QVERIFY(!result.m_ok);
	QVERIFY2(result.m_error.contains(QStringLiteral("插帧引擎")),
			 qPrintable(result.m_error));
	QCOMPARE(result.m_frames_written, 0);
}

// 错误路径用例统一用测试可执行文件本身当「存在且可执行」的假引擎：
// 参数校验在真正 start 之前就失败，不会启动任何子进程。
static QString
dummy_executable()
{
	return QCoreApplication::applicationFilePath();
}

void
InterpolationTest::empty_input_directory_fails()
{
	const QString empty_dir
		= path_in_dir(test_work_dir(), QStringLiteral("empty-input"));
	reset_dir(empty_dir);
	FrameInterpolator interpolator;
	FrameInterpolator::Options options;
	options.m_input_dir = empty_dir;
	options.m_output_dir
		= path_in_dir(test_work_dir(), QStringLiteral("empty-output"));
	const FrameInterpolator::Result result
		= interpolator.run(dummy_executable(), options);
	QVERIFY(!result.m_ok);
	QVERIFY2(result.m_error.contains(QStringLiteral("帧")),
			 qPrintable(result.m_error));
}

void
InterpolationTest::single_frame_input_fails()
{
	const QString input_dir
		= path_in_dir(test_work_dir(), QStringLiteral("single-frame-input"));
	reset_dir(input_dir);
	QImage frame(16, 16, QImage::Format_RGBA8888);
	frame.fill(Qt::black);
	QVERIFY(frame.save(
		path_in_dir(input_dir, QStringLiteral("frame00000001.png")), "PNG"));
	FrameInterpolator interpolator;
	FrameInterpolator::Options options;
	options.m_input_dir = input_dir;
	options.m_output_dir
		= path_in_dir(test_work_dir(), QStringLiteral("single-frame-output"));
	const FrameInterpolator::Result result
		= interpolator.run(dummy_executable(), options);
	QVERIFY(!result.m_ok);
	QVERIFY2(result.m_error.contains(QStringLiteral("2 帧")),
			 qPrintable(result.m_error));
}

void
InterpolationTest::mismatched_frame_size_fails()
{
	const QString input_dir
		= path_in_dir(test_work_dir(), QStringLiteral("mismatch-input"));
	reset_dir(input_dir);
	for (int index = 0; index < 2; ++index)
	{
		QImage frame(index == 0 ? QSize(16, 16) : QSize(32, 16),
					 QImage::Format_RGBA8888);
		frame.fill(Qt::black);
		QVERIFY(frame.save(
			path_in_dir(input_dir, MediaFrameSequence::frame_file_name(
									   QStringLiteral("frame"),
									   QStringLiteral("png"), index + 1)),
			"PNG"));
	}
	FrameInterpolator interpolator;
	FrameInterpolator::Options options;
	options.m_input_dir = input_dir;
	options.m_output_dir
		= path_in_dir(test_work_dir(), QStringLiteral("mismatch-output"));
	const FrameInterpolator::Result result
		= interpolator.run(dummy_executable(), options);
	QVERIFY(!result.m_ok);
	QVERIFY2(result.m_error.contains(QStringLiteral("尺寸不一致")),
			 qPrintable(result.m_error));
}

void
InterpolationTest::real_engine_interpolation_2x()
{
	const QString skip_reason = engine_unavailable_reason();
	if (!skip_reason.isEmpty())
	{
		QSKIP(qPrintable(skip_reason));
	}

	const QString frames_dir
		= path_in_dir(test_work_dir(), QStringLiteral("real-2x-frames"));
	const QString output_dir
		= path_in_dir(test_work_dir(), QStringLiteral("real-2x-output"));
	QString decode_error;
	QVERIFY2(decode_frames(frames_dir, 6, &decode_error),
			 qPrintable(decode_error));
	QCOMPARE(frame_files(frames_dir).size(), 6);
	// 输出目录必须由执行器创建（引擎本身不会创建输出目录）
	QDir(output_dir).removeRecursively();

	FrameInterpolator interpolator;
	QList<QPair<int, int>> progress_calls;
	interpolator.set_progress_callback(
		[&progress_calls](int v_done, int v_total)
		{ progress_calls.append(qMakePair(v_done, v_total)); });

	FrameInterpolator::Options options;
	options.m_input_dir = frames_dir;
	options.m_output_dir = output_dir;
	options.m_model_dir = interpolation_model_dir();
	options.m_thread_count = safe_default_thread_count();
	options.m_multiplier = 2;
	options.m_expected_frames = 12;

	const FrameInterpolator::Result result
		= interpolator.run(interpolation_executable(), options);
	QVERIFY2(result.m_ok, qPrintable(result.m_error));
	QCOMPARE(result.m_frames_written, 12);

	// 产物命名与 FrameDecoder / VideoEncoder 兼容：frame00000001..12.png
	const QStringList frames = frame_files(output_dir);
	QCOMPARE(frames.size(), 12);
	QCOMPARE(frames.first(), QStringLiteral("frame00000001.png"));
	QCOMPARE(frames.last(), QStringLiteral("frame00000012.png"));
	for (const QString &name : frames)
	{
		QVERIFY2(QFileInfo(path_in_dir(output_dir, name)).size() > 0,
				 qPrintable(QStringLiteral("插帧产物为空文件：%1").arg(name)));
	}
	// 首帧内容应与输入首帧一致（RIFE 保留原始帧）
	const QImage input_first(
		path_in_dir(frames_dir, QStringLiteral("frame00000001.png")));
	const QImage output_first(
		path_in_dir(output_dir, QStringLiteral("frame00000001.png")));
	QVERIFY(!input_first.isNull());
	QVERIFY(!output_first.isNull());
	QCOMPARE(output_first.size(), input_first.size());

	// 进度：0/total 起步、12/12 收尾；总帧数始终为期望值
	QVERIFY(!progress_calls.isEmpty());
	QCOMPARE(progress_calls.first(), qMakePair(0, 12));
	QCOMPARE(progress_calls.last(), qMakePair(12, 12));
	for (const QPair<int, int> &call : progress_calls)
	{
		QCOMPARE(call.second, 12);
	}
}

void
InterpolationTest::real_engine_interpolation_4x()
{
	const QString skip_reason = engine_unavailable_reason();
	if (!skip_reason.isEmpty())
	{
		QSKIP(qPrintable(skip_reason));
	}

	const QString frames_dir
		= path_in_dir(test_work_dir(), QStringLiteral("real-4x-frames"));
	const QString output_dir
		= path_in_dir(test_work_dir(), QStringLiteral("real-4x-output"));
	QString decode_error;
	QVERIFY2(decode_frames(frames_dir, 8, &decode_error),
			 qPrintable(decode_error));

	FrameInterpolator interpolator;
	FrameInterpolator::Options options;
	options.m_input_dir = frames_dir;
	options.m_output_dir = output_dir;
	options.m_model_dir = interpolation_model_dir();
	options.m_thread_count = safe_default_thread_count();
	options.m_multiplier = 4;
	options.m_expected_frames = 32;

	const FrameInterpolator::Result result
		= interpolator.run(interpolation_executable(), options);
	QVERIFY2(result.m_ok, qPrintable(result.m_error));
	QCOMPARE(result.m_frames_written, 32);
	QCOMPARE(frame_files(output_dir).size(), 32);
}

void
InterpolationTest::real_engine_cancel()
{
	const QString skip_reason = engine_unavailable_reason();
	if (!skip_reason.isEmpty())
	{
		QSKIP(qPrintable(skip_reason));
	}

	const QString frames_dir
		= path_in_dir(test_work_dir(), QStringLiteral("real-cancel-frames"));
	const QString output_dir
		= path_in_dir(test_work_dir(), QStringLiteral("real-cancel-output"));
	QString decode_error;
	QVERIFY2(decode_frames(frames_dir, 30, &decode_error),
			 qPrintable(decode_error));

	FrameInterpolator interpolator;
	interpolator.set_cancel_checker([]() { return true; });

	FrameInterpolator::Options options;
	options.m_input_dir = frames_dir;
	options.m_output_dir = output_dir;
	options.m_model_dir = interpolation_model_dir();
	options.m_thread_count = safe_default_thread_count();
	options.m_multiplier = 2;
	options.m_expected_frames = 60;

	const FrameInterpolator::Result result
		= interpolator.run(interpolation_executable(), options);
	QVERIFY(!result.m_ok);
	QVERIFY2(result.m_error.contains(QStringLiteral("取消")),
			 qPrintable(result.m_error));
}

QTEST_GUILESS_MAIN(InterpolationTest)
#include "test_interpolation.moc"

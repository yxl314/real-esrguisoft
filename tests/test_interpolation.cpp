// ============================================================================
// 视频插帧（RIFE）测试
//
// 覆盖三层：
//   1. 纯逻辑：插帧设置枚举 / 倍数换算、目标帧数、帧率有理数约分、参数矩阵、
//      执行器 Options 默认值；视频处理方式「超分 / 插帧互斥」契约
//      （video_processing_mode()）与插帧模式的管线分支纯逻辑断言；
//   2. 执行器错误路径（不启动引擎）：引擎缺失、输入帧目录为空 / 帧数不足 /
//      帧尺寸不一致时给出可读错误；
//   3. 真实引擎用例（设置 RESR_TEST_ENGINE=1 且 bin/rife 可用时运行）：
//      8 帧 PNG → 2 倍 16 帧 / 4 倍 32 帧，帧数 / 命名 / 进度断言；取消 / 暂停 /
//      崩溃重试用例；视频端到端：
//        - 插帧模式：跳过超分、保持原分辨率，帧数 / 帧率 ×倍数、时长不变；
//        - 超分模式（插帧关闭）：行为与改造前一致（超分尺寸、原帧率）。
//
// 真实引擎用例默认 QSKIP（与 test_pipeline.cpp 的 engine_available() 语义一致）。
// ============================================================================

#include "enginecatalog.h"
#include "execommand.h"
#include "frameinterpolator.h"
#include "framedecoder.h"
#include "mediaframe.h"
#include "mediaprobe.h"
#include "mediasettings.h"
#include "processrequest.h"
#include "processservice.h"
#include "videoencoder.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QSettings>
#include <QStringList>
#include <QtTest>

#include <cmath>
#include <limits>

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
interpolation_model_dir(InterpolationModel v_model
						= InterpolationModel::RIFE_V46)
{
	return QDir(EngineCatalog::interpolation_models_root(
					ExeCommand::discover_bin_directory()))
		.filePath(interpolation_model_directory(v_model));
}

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
			.arg(interpolation_model_directory(InterpolationModel::RIFE_V46));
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

// 插帧模式端到端（互斥：跳过超分）只依赖 RIFE 引擎 + 编码器，不校验超分
// 引擎 / 模型；缺引擎时 QSKIP，避免把「引擎未安装」误判成链路失败。
QString
interpolation_pipeline_unavailable_reason()
{
	return engine_unavailable_reason();
}

// 超分模式（插帧关闭）端到端与改造前一致，依赖真实超分引擎与动漫视频模型；
// 缺任何一项都 QSKIP，避免把「引擎未安装」误判成超分链路失败。
QString
upscale_pipeline_unavailable_reason()
{
	const QString bin = ExeCommand::discover_bin_directory();
	const QFileInfo engine(ExeCommand::realesrgan_executable(bin));
	if (!engine.isFile() || !engine.isExecutable())
	{
		return QStringLiteral(
			"bin/realesrgan 超分引擎不可用，跳过视频端到端用例");
	}
	const QString models_dir = ExeCommand::models_directory(bin);
	for (const QString &suffix :
		 { QStringLiteral("param"), QStringLiteral("bin") })
	{
		const QString model_path
			= QDir(models_dir)
				  .filePath(QStringLiteral("realesr-animevideov3-x2.")
							+ suffix);
		if (!QFileInfo(model_path).isFile())
		{
			return QStringLiteral("缺少超分模型 %1，跳过视频端到端用例")
				.arg(model_path);
		}
	}
	return QString();
}

MediaSettings
video_settings(InterpolationMode v_interpolation)
{
	MediaSettings settings;
	settings.m_kind = MediaKind::VIDEO;
	settings.m_basic.m_model_type = ModelType::REAL_ESR_ANIMEVIDEOV3;
	settings.m_basic.m_scale_factor = ScaleFactor::SCALE2X;
	settings.m_advanced.m_output_format = OutputFormat::ORIGINAL;
	settings.m_video_encoding = VideoEncoding::H264;
	settings.m_video_quality = VideoQuality::BALANCED;
	settings.m_interpolation.m_mode = v_interpolation;
	return settings;
}

// 用真实素材解码前 12 帧，编码成「无音频」源视频（640x480、12 帧、
// 1199/50 fps ≈ 0.5s）：视频端到端用例共用，避免测试音轨把输出容器时长
// 拉长，便于用容器时长确认「帧数 / 帧率」自洽。失败原因写入 v_error。
bool
create_source_video(const QString &v_work_dir, const QString &v_tag,
					QString *v_output_path, QString *v_error)
{
	const QString source_frames
		= path_in_dir(v_work_dir, QStringLiteral("source-frames-") + v_tag);
	reset_dir(source_frames);
	FrameDecoder decoder;
	FrameDecoder::Options decode_options;
	decode_options.m_max_frames = 12;
	const QString input_file
		= project_root() + QStringLiteral("/input/video/1.mp4");
	if (!QFileInfo::exists(input_file))
	{
		*v_error = QStringLiteral("缺少测试素材 input/video/1.mp4");
		return false;
	}
	const FrameDecoder::Result decode_result = decoder.decode_to_png_sequence(
		input_file, source_frames, decode_options);
	if (!decode_result.m_ok)
	{
		*v_error = decode_result.m_error.m_message;
		return false;
	}
	(void)QDir().mkpath(v_work_dir);
	const QString source_video = path_in_dir(
		v_work_dir, QStringLiteral("source-") + v_tag + QStringLiteral(".mp4"));
	(void)QFile::remove(source_video);
	VideoEncoder encoder;
	VideoEncoder::Options encode_options;
	encode_options.m_encoding = VideoEncoding::H264;
	encode_options.m_crf = 20;
	encode_options.m_preset = QStringLiteral("veryfast");
	encode_options.m_frame_rate_num = 1199;
	encode_options.m_frame_rate_den = 50;
	const VideoEncoder::Result encode_result = encoder.encode_png_sequence(
		source_frames, source_video, encode_options);
	if (!encode_result.m_ok)
	{
		*v_error = encode_result.m_error.m_message;
		return false;
	}
	*v_output_path = source_video;
	return true;
}

struct JobOutcome
{
	bool m_start_accepted = false;
	bool m_finished = false;
	bool m_success = false;
	bool m_cancelled = false;
	QString m_message;
	QString m_output;
	int m_last_progress = 0;
};

// 驱动 ProcessService 跑完一次任务（与 test_pipeline.cpp 的 run_job 同思路，
// 测试里保留最小实现，避免测试之间互相依赖）。
JobOutcome
run_job(ProcessService &v_service, const ProcessRequest &v_request,
		int v_timeout_ms)
{
	JobOutcome outcome;
	const QMetaObject::Connection status_connection
		= QObject::connect(&v_service, &ProcessService::status_changed,
						   [&outcome](const ProcessStatus &v_status)
						   {
							   outcome.m_last_progress
								   = v_status.m_progress_percent;
							   if (!v_status.m_output_path.isEmpty())
							   {
								   outcome.m_output = v_status.m_output_path;
							   }
						   });
	const QMetaObject::Connection output_connection = QObject::connect(
		&v_service, &ProcessService::output_ready,
		[&outcome](const QString &v_path) { outcome.m_output = v_path; });
	const QMetaObject::Connection finished_connection
		= QObject::connect(&v_service, &ProcessService::finished,
						   [&outcome](bool v_success, const QString &v_message)
						   {
							   outcome.m_finished = true;
							   outcome.m_success = v_success;
							   outcome.m_message = v_message;
						   });
	const QMetaObject::Connection stopped_connection
		= QObject::connect(&v_service, &ProcessService::stopped,
						   [&outcome]() { outcome.m_cancelled = true; });

	outcome.m_start_accepted = v_service.start(v_request);
	QElapsedTimer timer;
	timer.start();
	while (!outcome.m_finished && !outcome.m_cancelled
		   && timer.elapsed() < v_timeout_ms)
	{
		QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
		QTest::qSleep(10);
	}

	QObject::disconnect(status_connection);
	QObject::disconnect(output_connection);
	QObject::disconnect(finished_connection);
	QObject::disconnect(stopped_connection);
	if (!outcome.m_finished && !outcome.m_cancelled)
	{
		v_service.stop();
	}
	return outcome;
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
	// 视频处理方式「超分 / 插帧互斥」契约与插帧模式管线分支纯逻辑。
	void
	video_processing_mode_contract();
	void
	pipeline_interpolate_branch_contract();

	// ---- 转场阈值（场景切换检测）domain 契约 ----
	void
	scene_threshold_clamp();
	void
	scene_threshold_enabled_contract();
	void
	scene_threshold_dump_token();

	// ---- 插帧模型（RIFE v4.6 / anime / HD / UHD） ----
	void
	interpolation_model_table();
	void
	interpolation_model_token_round_trip();
	void
	interpolation_model_precheck();
	void
	interpolation_model_multiplier_capability();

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
	void
	real_engine_pause_resume();
	void
	real_engine_bad_model_retries();
	// ---- 视频管线端到端（超分 / 插帧互斥执行） ----
	void
	real_video_end_to_end_interpolate_2x();
	void
	real_video_end_to_end_upscale_unchanged();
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
	QCOMPARE(interpolation_model_directory(InterpolationModel::RIFE_V46),
			 QStringLiteral("rife-v4.6"));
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
	QVERIFY(options.m_scene_cuts.isEmpty());
	// 分批默认 50 帧/批（A-8 加固扩展到插帧，见 test_interpolation_batching）。
	QCOMPARE(FrameInterpolator::k_default_batch_frames, 50);

	// 插帧设置默认值：关闭 + 转场阈值 0（关闭）+ 默认模型 v4.6；不引入第二套
	// 默认状态。
	const InterpolationSettings interpolation_settings;
	QCOMPARE(interpolation_settings.m_mode, InterpolationMode::OFF);
	QCOMPARE(interpolation_settings.m_scene_threshold, 0.0);
	QCOMPARE(interpolation_settings.m_model, InterpolationModel::RIFE_V46);
}

void
InterpolationTest::scene_threshold_clamp()
{
	// 转场阈值 clamp（domain 单一来源，UI / 管线 / 媒体层共用）：
	// 非有限值 → 0（关闭）；负值 → 0；> 1 → 1；[0,1] 保持原值。
	QCOMPARE(clamp_scene_threshold(-1.0), 0.0);
	QCOMPARE(clamp_scene_threshold(-0.001), 0.0);
	QCOMPARE(clamp_scene_threshold(0.0), 0.0);
	QCOMPARE(clamp_scene_threshold(0.05), 0.05);
	QCOMPARE(clamp_scene_threshold(0.35), 0.35);
	QCOMPARE(clamp_scene_threshold(1.0), 1.0);
	QCOMPARE(clamp_scene_threshold(1.5), 1.0);
	QCOMPARE(clamp_scene_threshold(std::numeric_limits<double>::max()), 1.0);
	QCOMPARE(clamp_scene_threshold(std::numeric_limits<double>::quiet_NaN()),
			 0.0);
	QCOMPARE(clamp_scene_threshold(std::numeric_limits<double>::infinity()),
			 0.0);
	QCOMPARE(clamp_scene_threshold(-std::numeric_limits<double>::infinity()),
			 0.0);
}

void
InterpolationTest::scene_threshold_enabled_contract()
{
	// 转场阈值只在插帧模式生效：插帧关闭 / 阈值为 0 时恒为关闭。
	InterpolationSettings interpolation;
	QVERIFY(!scene_threshold_enabled(interpolation));
	interpolation.m_mode = InterpolationMode::X2;
	QVERIFY(!scene_threshold_enabled(interpolation));
	interpolation.m_scene_threshold = 0.35;
	QVERIFY(scene_threshold_enabled(interpolation));
	// 越界正值被 clamp 到 1.0 后仍视为开启（clamp 语义）。
	interpolation.m_scene_threshold = 1.5;
	QVERIFY(scene_threshold_enabled(interpolation));
	// 非有限值 / 负值被 clamp 为 0 ⇒ 关闭。
	interpolation.m_scene_threshold = std::numeric_limits<double>::quiet_NaN();
	QVERIFY(!scene_threshold_enabled(interpolation));
	interpolation.m_scene_threshold = -0.2;
	QVERIFY(!scene_threshold_enabled(interpolation));
	// ×4 与 ×2 语义一致。
	interpolation.m_mode = InterpolationMode::X4;
	interpolation.m_scene_threshold = 0.4;
	QVERIFY(scene_threshold_enabled(interpolation));
	interpolation.m_mode = InterpolationMode::OFF;
	QVERIFY(!scene_threshold_enabled(interpolation));

	// 语义等价于「视频设置经 video_processing_mode() 判定为插帧模式」：
	// 图片模式下即使插帧枚举残留也按超分处理，转场阈值不生效。
	MediaSettings settings;
	settings.m_kind = MediaKind::VIDEO;
	settings.m_interpolation.m_mode = InterpolationMode::X2;
	settings.m_interpolation.m_scene_threshold = 0.35;
	QCOMPARE(video_processing_mode(settings), VideoProcessingMode::INTERPOLATE);
	QCOMPARE(scene_threshold_enabled(settings.m_interpolation), true);
	settings.m_kind = MediaKind::IMAGE;
	QCOMPARE(video_processing_mode(settings), VideoProcessingMode::UPSCALE);
	settings.m_kind = MediaKind::VIDEO;
	settings.m_interpolation.m_mode = InterpolationMode::OFF;
	QCOMPARE(video_processing_mode(settings), VideoProcessingMode::UPSCALE);
	QCOMPARE(scene_threshold_enabled(settings.m_interpolation), false);
}

void
InterpolationTest::scene_threshold_dump_token()
{
	// 设置 dump 统一两位小数（0.00 = 关闭）；clamp 后格式化，不出现 NaN/inf。
	QCOMPARE(scene_threshold_dump_value(0.0), QStringLiteral("0.00"));
	QCOMPARE(scene_threshold_dump_value(-0.5), QStringLiteral("0.00"));
	QCOMPARE(scene_threshold_dump_value(0.3), QStringLiteral("0.30"));
	QCOMPARE(scene_threshold_dump_value(0.35), QStringLiteral("0.35"));
	QCOMPARE(scene_threshold_dump_value(1.0), QStringLiteral("1.00"));
	QCOMPARE(scene_threshold_dump_value(2.0), QStringLiteral("1.00"));
	QCOMPARE(
		scene_threshold_dump_value(std::numeric_limits<double>::quiet_NaN()),
		QStringLiteral("0.00"));
	// dump token 前缀由 mainwindow 拼接：这里锁定「scene_threshold=」+ 值的
	// 组合格式，避免实现阶段改前缀却无测试感知。
	const QString dump_line
		= QStringLiteral("scene_threshold=") + scene_threshold_dump_value(0.35);
	QCOMPARE(dump_line, QStringLiteral("scene_threshold=0.35"));
}

void
InterpolationTest::video_processing_mode_contract()
{
	// 契约（src/domain/mediasettings.h）：超分与插帧互斥。
	//   插帧关闭 ⇒ UPSCALE（现有行为不变）；
	//   插帧 X2 / X4 ⇒ INTERPOLATE（完全跳过超分、原分辨率输出）；
	//   图片模式恒为 UPSCALE（图片不支持插帧）。
	MediaSettings settings;
	settings.m_kind = MediaKind::VIDEO;
	settings.m_interpolation.m_mode = InterpolationMode::OFF;
	QCOMPARE(video_processing_mode(settings), VideoProcessingMode::UPSCALE);
	settings.m_interpolation.m_mode = InterpolationMode::X2;
	QCOMPARE(video_processing_mode(settings), VideoProcessingMode::INTERPOLATE);
	settings.m_interpolation.m_mode = InterpolationMode::X4;
	QCOMPARE(video_processing_mode(settings), VideoProcessingMode::INTERPOLATE);

	// 图片模式忽略插帧设置：恒走超分链路。
	settings.m_kind = MediaKind::IMAGE;
	QCOMPARE(video_processing_mode(settings), VideoProcessingMode::UPSCALE);
	// 非法插帧枚举也不应把视频误判为插帧模式（OFF 兜底）。
	settings.m_kind = MediaKind::VIDEO;
	settings.m_interpolation.m_mode = InterpolationMode::OFF;
	QCOMPARE(video_processing_mode(settings), VideoProcessingMode::UPSCALE);

	// 日志用的非翻译 token。
	QCOMPARE(video_processing_mode_token(VideoProcessingMode::UPSCALE),
			 QStringLiteral("upscale"));
	QCOMPARE(video_processing_mode_token(VideoProcessingMode::INTERPOLATE),
			 QStringLiteral("interpolate"));
}

void
InterpolationTest::pipeline_interpolate_branch_contract()
{
	// 插帧模式管线分支的纯逻辑断言（不启动引擎）：
	//   拆帧 → 插帧（输入 = 原始拆帧目录）→ 编码（原分辨率）；
	//   帧数 = 输入帧数 × 倍数，帧率 = 原帧率 × 倍数（有理数约分），
	//   两者同时放大 ⇒ 时长不变，原音频可 stream copy。
	const MediaSettings settings = video_settings(InterpolationMode::X2);
	QCOMPARE(video_processing_mode(settings), VideoProcessingMode::INTERPOLATE);
	const int multiplier
		= interpolation_multiplier(settings.m_interpolation.m_mode);
	QCOMPARE(multiplier, 2);
	// 插帧模式不进入超分分支：video_processing_mode() 是唯一判定入口。
	QVERIFY(video_processing_mode(settings)
			== VideoProcessingMode::INTERPOLATE);
	QCOMPARE(video_processing_mode_token(video_processing_mode(settings)),
			 QStringLiteral("interpolate"));

	// 输出帧数：与 VideoProcessService 传给 FrameInterpolator 的期望帧数
	// 同一个换算入口（target_frame_count 与分批拼接总数一致）。
	const int input_frames = 181;
	QCOMPARE(FrameInterpolator::target_frame_count(input_frames, multiplier),
			 input_frames * multiplier);
	QCOMPARE(FrameInterpolator::batched_frame_count(input_frames, multiplier),
			 input_frames * multiplier);

	// 输出帧率：1199/50（23.976）×2 → 1199/25（47.952），约分后写容器时间基。
	int num = 0;
	int den = 1;
	QVERIFY(
		FrameInterpolator::scaled_frame_rate(1199, 50, multiplier, &num, &den));
	QCOMPARE(num, 1199);
	QCOMPARE(den, 25);

	// 时长不变：帧数翻倍且帧率翻倍 → 2N / (2×fps) = N / fps。
	const double source_duration
		= static_cast<double>(input_frames) / (1199.0 / 50.0);
	const double output_duration
		= static_cast<double>(input_frames * multiplier) / (1199.0 / 25.0);
	QVERIFY(qAbs(source_duration - output_duration) < 0.01);

	// 4 倍同样只放大帧数 / 帧率（分辨率由「跳过超分」保证不变）。
	const MediaSettings settings_x4 = video_settings(InterpolationMode::X4);
	QCOMPARE(video_processing_mode(settings_x4),
			 VideoProcessingMode::INTERPOLATE);
	QCOMPARE(FrameInterpolator::target_frame_count(input_frames, 4),
			 input_frames * 4);
	QCOMPARE(FrameInterpolator::batched_frame_count(input_frames, 4),
			 input_frames * 4);
}

void
InterpolationTest::interpolation_model_table()
{
	// 描述表：目录 / 必需权重文件 / 展示名（tr）；顺序即 UI 顺序（默认 v4.6 置顶）
	const QList<InterpolationModel> models = all_interpolation_models();
	const QList<InterpolationModel> expected_models
		= { InterpolationModel::RIFE_V46, InterpolationModel::RIFE_ANIME,
			InterpolationModel::RIFE_HD, InterpolationModel::RIFE_UHD };
	QCOMPARE(models, expected_models);
	QCOMPARE(interpolation_model_descriptor(models.first()).m_model,
			 InterpolationModel::RIFE_V46);

	const QList<QString> expected_directories
		= { QStringLiteral("rife-v4.6"), QStringLiteral("rife-anime"),
			QStringLiteral("rife-HD"), QStringLiteral("rife-UHD") };
	for (int index = 0; index < models.size(); ++index)
	{
		const InterpolationModel model = models.at(index);
		const InterpolationModelDescriptor descriptor
			= interpolation_model_descriptor(model);
		QCOMPARE(descriptor.m_model, model);
		QCOMPARE(descriptor.m_directory, expected_directories.at(index));
		QCOMPARE(interpolation_model_directory(model), descriptor.m_directory);
		QVERIFY(!descriptor.m_display_name.isEmpty());
		QVERIFY(!descriptor.m_required_files.isEmpty());
		// 必需文件必须为 ncnn 权重（.param / .bin）
		for (const QString &file_name : descriptor.m_required_files)
		{
			QVERIFY2(file_name.endsWith(QStringLiteral(".param"))
						 || file_name.endsWith(QStringLiteral(".bin")),
					 qPrintable(file_name));
		}
	}

	// v4.6 只需 flownet；anime / HD / UHD 需 flownet + contextnet + fusionnet
	// 三网络的 param/bin 共 6 个文件。
	const InterpolationModelDescriptor v46
		= interpolation_model_descriptor(InterpolationModel::RIFE_V46);
	QCOMPARE(v46.m_required_files,
			 (QStringList{ QStringLiteral("flownet.param"),
						   QStringLiteral("flownet.bin") }));
	for (const InterpolationModel model :
		 { InterpolationModel::RIFE_ANIME, InterpolationModel::RIFE_HD,
		   InterpolationModel::RIFE_UHD })
	{
		const InterpolationModelDescriptor descriptor
			= interpolation_model_descriptor(model);
		QCOMPARE(descriptor.m_required_files.size(), 6);
		for (const QString &stem :
			 { QStringLiteral("flownet"), QStringLiteral("contextnet"),
			   QStringLiteral("fusionnet") })
		{
			QVERIFY(descriptor.m_required_files.contains(
				stem + QStringLiteral(".param")));
			QVERIFY(descriptor.m_required_files.contains(
				stem + QStringLiteral(".bin")));
		}
	}

	// 能力：rife-v4 系支持 -n（×2 / ×4）；旧模型（anime/HD/UHD）引擎只支持
	// 默认 ×2（实测 -n 报 "only rife-v4 model support custom numframe"）。
	QVERIFY(interpolation_model_supports_custom_frame_count(
		InterpolationModel::RIFE_V46));
	QCOMPARE(interpolation_model_max_multiplier(InterpolationModel::RIFE_V46), 4);
	for (const InterpolationModel model :
		 { InterpolationModel::RIFE_ANIME, InterpolationModel::RIFE_HD,
		   InterpolationModel::RIFE_UHD })
	{
		QVERIFY(!interpolation_model_supports_custom_frame_count(model));
		QCOMPARE(interpolation_model_max_multiplier(model), 2);
	}

	// 未知 / 越界枚举回退默认模型（v4.6），不崩溃
	const InterpolationModelDescriptor fallback
		= interpolation_model_descriptor(static_cast<InterpolationModel>(99));
	QCOMPARE(fallback.m_model, InterpolationModel::RIFE_V46);
	QCOMPARE(fallback.m_directory, QStringLiteral("rife-v4.6"));
}

void
InterpolationTest::interpolation_model_token_round_trip()
{
	// 非翻译 token：用于设置 dump / 环境钩子 / 日志。
	QCOMPARE(interpolation_model_to_token(InterpolationModel::RIFE_V46),
			 QStringLiteral("rife-v4.6"));
	QCOMPARE(interpolation_model_to_token(InterpolationModel::RIFE_ANIME),
			 QStringLiteral("rife-anime"));
	QCOMPARE(interpolation_model_to_token(InterpolationModel::RIFE_HD),
			 QStringLiteral("rife-hd"));
	QCOMPARE(interpolation_model_to_token(InterpolationModel::RIFE_UHD),
			 QStringLiteral("rife-uhd"));
	for (const InterpolationModel model : all_interpolation_models())
	{
		QCOMPARE(
			interpolation_model_from_token(interpolation_model_to_token(model)),
			model);
	}
	// 大小写不敏感 + 去空白；未知 / 空 token 回退默认模型（避免脏配置）
	QCOMPARE(interpolation_model_from_token(QStringLiteral("RIFE-ANIME")),
			 InterpolationModel::RIFE_ANIME);
	QCOMPARE(interpolation_model_from_token(QStringLiteral("  rife-UHD  ")),
			 InterpolationModel::RIFE_UHD);
	QCOMPARE(interpolation_model_from_token(QStringLiteral("rife-hd")),
			 InterpolationModel::RIFE_HD);
	QCOMPARE(interpolation_model_from_token(QStringLiteral("bogus")),
			 InterpolationModel::RIFE_V46);
	QCOMPARE(interpolation_model_from_token(QString()),
			 InterpolationModel::RIFE_V46);
}

void
InterpolationTest::interpolation_model_precheck()
{
	// RIFE 预校验（视频管线拆帧前的唯一前置校验，与 AppController 校验共用
	// EngineCatalog 实现）：模型目录缺失 / 必需权重缺失时错误信息必须包含
	// 模型名与缺失文件，便于用户定位安装问题。
	const QString bin
		= path_in_dir(test_work_dir(), QStringLiteral("rife-precheck-bin"));
	reset_dir(bin);
	const ExeCommand::EngineInfo info
		= ExeCommand::engine_info(bin, EngineFamily::RIFE);
	QVERIFY(write_stub_file(info.m_executable));

	// 1) 默认模型（v4.6）模型目录缺失：错误含模型名 + 模型目录路径
	{
		const InterpolationModelDescriptor descriptor
			= interpolation_model_descriptor(InterpolationModel::RIFE_V46);
		const QString reason
			= EngineCatalog::interpolation_unavailable_reason(bin);
		QVERIFY2(reason.contains(descriptor.m_display_name),
				 qPrintable(reason));
		QVERIFY2(reason.contains(QStringLiteral("RIFE 模型目录缺失")),
				 qPrintable(reason));
		QVERIFY2(reason.contains(descriptor.m_directory), qPrintable(reason));
	}

	// 2) 目录存在但权重缺失：错误含模型名 + 具体缺失文件
	const InterpolationModelDescriptor v46_descriptor
		= interpolation_model_descriptor(InterpolationModel::RIFE_V46);
	const QString v46_dir
		= QDir(info.m_directory).filePath(v46_descriptor.m_directory);
	QVERIFY(QDir().mkpath(v46_dir));
	{
		const QString reason
			= EngineCatalog::interpolation_unavailable_reason(bin);
		QVERIFY2(reason.contains(v46_descriptor.m_display_name),
				 qPrintable(reason));
		QVERIFY2(reason.contains(QStringLiteral("flownet.param"))
					 || reason.contains(QStringLiteral("flownet.bin")),
				 qPrintable(reason));
	}
	// 3) 权重齐全：默认模型可用
	for (const QString &file_name : v46_descriptor.m_required_files)
	{
		QVERIFY(write_stub_file(QDir(v46_dir).filePath(file_name)));
	}
	QVERIFY(EngineCatalog::interpolation_available(bin));

	// 4) 切换所选模型（anime）：目录缺失时错误含 anime 模型名（而非 v4.6）
	const InterpolationModelDescriptor anime_descriptor
		= interpolation_model_descriptor(InterpolationModel::RIFE_ANIME);
	QVERIFY(!EngineCatalog::interpolation_available(
		bin, InterpolationModel::RIFE_ANIME));
	{
		const QString reason = EngineCatalog::interpolation_unavailable_reason(
			bin, InterpolationModel::RIFE_ANIME);
		QVERIFY2(reason.contains(anime_descriptor.m_display_name),
				 qPrintable(reason));
		QVERIFY2(reason.contains(QStringLiteral("RIFE 模型目录缺失")),
				 qPrintable(reason));
	}

	// 5) anime 目录存在但只写部分权重：错误含模型名 + 具体缺失文件
	const QString anime_dir
		= QDir(info.m_directory).filePath(anime_descriptor.m_directory);
	QVERIFY(QDir().mkpath(anime_dir));
	QVERIFY(write_stub_file(
		QDir(anime_dir).filePath(QStringLiteral("flownet.param"))));
	QVERIFY(write_stub_file(
		QDir(anime_dir).filePath(QStringLiteral("flownet.bin"))));
	{
		const QString reason = EngineCatalog::interpolation_unavailable_reason(
			bin, InterpolationModel::RIFE_ANIME);
		QVERIFY2(reason.contains(anime_descriptor.m_display_name),
				 qPrintable(reason));
		QVERIFY2(reason.contains(QStringLiteral("contextnet.param"))
					 || reason.contains(QStringLiteral("contextnet.bin"))
					 || reason.contains(QStringLiteral("fusionnet.param"))
					 || reason.contains(QStringLiteral("fusionnet.bin")),
				 qPrintable(reason));
	}
	// 6) 补全 anime 权重：该模型可用，默认模型仍可用
	for (const QString &file_name : anime_descriptor.m_required_files)
	{
		QVERIFY(write_stub_file(QDir(anime_dir).filePath(file_name)));
	}
	QVERIFY(EngineCatalog::interpolation_available(
		bin, InterpolationModel::RIFE_ANIME));
	QVERIFY(EngineCatalog::interpolation_available(bin));
}

void
InterpolationTest::interpolation_model_multiplier_capability()
{
	// 旧模型不支持 -n：倍数上限 2；v4.6 支持 4。越界枚举回退默认模型能力。
	QCOMPARE(interpolation_model_max_multiplier(InterpolationModel::RIFE_V46), 4);
	QCOMPARE(interpolation_model_max_multiplier(InterpolationModel::RIFE_ANIME), 2);
	QCOMPARE(interpolation_model_max_multiplier(InterpolationModel::RIFE_HD), 2);
	QCOMPARE(interpolation_model_max_multiplier(InterpolationModel::RIFE_UHD), 2);
	QCOMPARE(interpolation_model_max_multiplier(
				 static_cast<InterpolationModel>(99)),
			 4);
	QVERIFY(interpolation_model_supports_custom_frame_count(
		static_cast<InterpolationModel>(99)));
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
	QVERIFY2(decode_frames(frames_dir, 8, &decode_error),
			 qPrintable(decode_error));
	QCOMPARE(frame_files(frames_dir).size(), 8);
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
	options.m_expected_frames = 16;

	const FrameInterpolator::Result result
		= interpolator.run(interpolation_executable(), options);
	QVERIFY2(result.m_ok, qPrintable(result.m_error));
	QCOMPARE(result.m_frames_written, 16);

	// 产物命名与 FrameDecoder / VideoEncoder 兼容：frame00000001..16.png
	const QStringList frames = frame_files(output_dir);
	QCOMPARE(frames.size(), 16);
	QCOMPARE(frames.first(), QStringLiteral("frame00000001.png"));
	QCOMPARE(frames.last(), QStringLiteral("frame00000016.png"));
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

	// 进度：0/total 起步、16/16 收尾；总帧数始终为期望值
	QVERIFY(!progress_calls.isEmpty());
	QCOMPARE(progress_calls.first(), qMakePair(0, 16));
	QCOMPARE(progress_calls.last(), qMakePair(16, 16));
	for (const QPair<int, int> &call : progress_calls)
	{
		QCOMPARE(call.second, 16);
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

	QElapsedTimer elapsed;
	elapsed.start();
	const FrameInterpolator::Result result
		= interpolator.run(interpolation_executable(), options);
	QVERIFY(!result.m_ok);
	QVERIFY2(result.m_error.contains(QStringLiteral("取消")),
			 qPrintable(result.m_error));
	// 取消应在轮询周期内停掉子进程，而不是等引擎把 60 帧全部跑完；
	// 同时产物不完整（未重命名为 frame*.png，任命名不代表成功）。
	QVERIFY2(
		elapsed.elapsed() < 10000,
		qPrintable(
			QStringLiteral("取消后引擎停止过慢：%1ms").arg(elapsed.elapsed())));
	QVERIFY(result.m_frames_written < 60);
	// 返回后输出目录不再增长：确认引擎进程已真正结束（不是后台继续写）。
	const int png_count
		= QDir(output_dir)
			  .entryList(QStringList{ QStringLiteral("*.png") }, QDir::Files)
			  .size();
	QTest::qWait(500);
	QCOMPARE(QDir(output_dir)
				 .entryList(QStringList{ QStringLiteral("*.png") }, QDir::Files)
				 .size(),
			 png_count);
}

void
InterpolationTest::real_engine_pause_resume()
{
	const QString skip_reason = engine_unavailable_reason();
	if (!skip_reason.isEmpty())
	{
		QSKIP(qPrintable(skip_reason));
	}
#ifdef Q_OS_WIN
	// ExeRunner 的进程树挂起仅在 Windows 实现；其它平台 pause() 是 no-op。
	const QString frames_dir
		= path_in_dir(test_work_dir(), QStringLiteral("real-pause-frames"));
	const QString output_dir
		= path_in_dir(test_work_dir(), QStringLiteral("real-pause-output"));
	QString decode_error;
	QVERIFY2(decode_frames(frames_dir, 12, &decode_error),
			 qPrintable(decode_error));

	// 前 2 秒持续请求暂停：引擎启动 / 推理进程树被挂起，恢复后应正常完成。
	QElapsedTimer elapsed;
	elapsed.start();
	FrameInterpolator interpolator;
	interpolator.set_pause_checker([&elapsed]()
								   { return elapsed.elapsed() < 2000; });

	FrameInterpolator::Options options;
	options.m_input_dir = frames_dir;
	options.m_output_dir = output_dir;
	options.m_model_dir = interpolation_model_dir();
	options.m_thread_count = safe_default_thread_count();
	options.m_multiplier = 2;
	options.m_expected_frames = 24;

	const FrameInterpolator::Result result
		= interpolator.run(interpolation_executable(), options);
	QVERIFY2(result.m_ok, qPrintable(result.m_error));
	QCOMPARE(result.m_frames_written, 24);
	QCOMPARE(frame_files(output_dir).size(), 24);
	// 无暂停时 12→24 帧约 1.5s；暂停 2 秒后总耗时应明显超过 2.5s，
	// 以此确认 resume 后没有丢帧 / 提前退出。
	QVERIFY2(elapsed.elapsed() >= 2500,
			 qPrintable(QStringLiteral("暂停未生效或恢复异常：%1ms")
							.arg(elapsed.elapsed())));
#else
	QSKIP("ExeRunner 的进程挂起仅在 Windows 实现，跳过暂停用例");
#endif
}

void
InterpolationTest::real_engine_bad_model_retries()
{
	const QString skip_reason = engine_unavailable_reason();
	if (!skip_reason.isEmpty())
	{
		QSKIP(qPrintable(skip_reason));
	}

	const QString frames_dir
		= path_in_dir(test_work_dir(), QStringLiteral("real-badmodel-frames"));
	const QString output_dir
		= path_in_dir(test_work_dir(), QStringLiteral("real-badmodel-output"));
	QString decode_error;
	QVERIFY2(decode_frames(frames_dir, 2, &decode_error),
			 qPrintable(decode_error));

	// 空模型目录：引擎无法加载模型，快速失败（退出码非 0 / 失败标记）：
	// 执行器应清理半成品后用安全参数重试一次，最终返回带「重试」的可读错误。
	const QString bad_model_dir
		= path_in_dir(test_work_dir(), QStringLiteral("real-badmodel-model"));
	reset_dir(bad_model_dir);

	FrameInterpolator interpolator;
	FrameInterpolator::Options options;
	options.m_input_dir = frames_dir;
	options.m_output_dir = output_dir;
	options.m_model_dir = bad_model_dir;
	options.m_thread_count = safe_default_thread_count();
	options.m_multiplier = 2;
	options.m_expected_frames = 4;

	const FrameInterpolator::Result result
		= interpolator.run(interpolation_executable(), options);
	QVERIFY(!result.m_ok);
	QVERIFY2(result.m_error.contains(QStringLiteral("重试")),
			 qPrintable(result.m_error));
	// 失败后不得把半成品命名为 frame*.png（避免调用方误把坏帧送进编码）。
	QVERIFY(frame_files(output_dir).isEmpty());
}

void
InterpolationTest::real_video_end_to_end_interpolate_2x()
{
	const QString skip_reason = interpolation_pipeline_unavailable_reason();
	if (!skip_reason.isEmpty())
	{
		QSKIP(qPrintable(skip_reason));
	}
	if (!VideoEncoder::is_encoder_available(VideoEncoding::H264))
	{
		QSKIP("当前 FFmpeg 构建缺少 libx264，跳过视频端到端用例");
	}

	// 1) 源视频：真实素材解码 12 帧 → 无音频 640x480 @23.976fps（≈0.5s）。
	QString source_video;
	QString source_error;
	QVERIFY2(create_source_video(test_work_dir(), QStringLiteral("interp-2x"),
								 &source_video, &source_error),
			 qPrintable(source_error));
	const MediaProbeResult source_probe = MediaProbe::probe(source_video);
	QVERIFY2(source_probe.m_ok, qPrintable(source_probe.m_error.m_message));
	QVERIFY(source_probe.m_info.m_has_video);
	QVERIFY(!source_probe.m_info.m_has_audio);
	QCOMPARE(source_probe.m_info.m_video.m_width, 640);
	QCOMPARE(source_probe.m_info.m_video.m_height, 480);
	QCOMPARE(source_probe.m_info.m_video.m_frame_count,
			 static_cast<qint64>(12));

	// 2) 插帧模式（超分 / 插帧互斥）：拆帧 → 插帧 ×2 → 编码，跳过超分。
	//    设置里虽然选了 2 倍超分模型，但插帧模式必须忽略它（契约互斥）。
	const QString out_dir
		= path_in_dir(test_work_dir(), QStringLiteral("video-interp-2x-out"));
	const QString temp_root
		= path_in_dir(test_work_dir(), QStringLiteral("video-interp-2x-temp"));
	reset_dir(out_dir);
	reset_dir(temp_root);

	ProcessRequest request;
	request.m_kind = MediaKind::VIDEO;
	request.m_mode = ProcessMode::SINGLE_FILE;
	request.m_input_path = source_video;
	request.m_output_path = out_dir;
	request.m_settings = video_settings(InterpolationMode::X2);
	request.m_temp_directory = temp_root;
	QCOMPARE(video_processing_mode(request.m_settings),
			 VideoProcessingMode::INTERPOLATE);

	ProcessService service;
	const JobOutcome outcome = run_job(service, request, 300000);
	QVERIFY2(outcome.m_finished, "视频任务超时未结束");
	QVERIFY2(outcome.m_success, qPrintable(outcome.m_message));
	QCOMPARE(outcome.m_last_progress, 100);
	QVERIFY(!outcome.m_output.isEmpty());
	QVERIFY(QFileInfo::exists(outcome.m_output));
	QVERIFY(QFileInfo(outcome.m_output).size() > 0);

	// 3) 输出语义（插帧模式）：
	//    - 分辨率保持 640x480（完全跳过超分，输出原分辨率）
	//    - 帧数 24（12 ×2）
	//    - 输出帧率 = 源帧率 ×2（1199/50 → 1199/25 ≈ 47.952）
	//    - 容器时长不变（≈0.5s），证明帧率与帧数同时翻倍
	const MediaProbeResult result_probe = MediaProbe::probe(outcome.m_output);
	QVERIFY2(result_probe.m_ok, qPrintable(result_probe.m_error.m_message));
	QVERIFY(result_probe.m_info.m_has_video);
	QVERIFY(!result_probe.m_info.m_has_audio);
	QCOMPARE(result_probe.m_info.m_video.m_width, 640);
	QCOMPARE(result_probe.m_info.m_video.m_height, 480);
	QCOMPARE(result_probe.m_info.m_video.m_frame_count,
			 static_cast<qint64>(24));
	QVERIFY2(qAbs(result_probe.m_info.m_video.m_frame_rate - 47.952) < 0.1,
			 qPrintable(QStringLiteral("输出帧率异常：%1")
							.arg(result_probe.m_info.m_video.m_frame_rate)));
	// 有理数帧率已约分（1199/25），未约分时会写成 2398/50
	QCOMPARE(result_probe.m_info.m_video.m_frame_rate_num, 1199);
	QCOMPARE(result_probe.m_info.m_video.m_frame_rate_den, 25);
	QVERIFY2(qAbs(result_probe.m_info.m_duration_seconds - 0.5) < 0.1,
			 qPrintable(QStringLiteral("输出时长异常：%1s")
							.arg(result_probe.m_info.m_duration_seconds)));

	// 4) 临时目录不泄漏：视频管线的 QTemporaryDir 应在任务结束后删除。
	const QStringList leftovers = QDir(temp_root).entryList(
		QStringList{ QStringLiteral("resr_video_*") }, QDir::Dirs);
	QCOMPARE(leftovers.size(), 0);
}

void
InterpolationTest::real_video_end_to_end_upscale_unchanged()
{
	// 超分端到端会启动真实 realesrgan：必须显式 RESR_TEST_ENGINE=1 才运行，
	// 避免 ctest / CI 误启动引擎（并行开发纪律见
	// docs/design/agent-verification-rules.md）。
	if (!engine_tests_enabled())
	{
		QSKIP("未设置 RESR_TEST_ENGINE=1：真实超分引擎视频端到端用例默认跳过"
			  "（显式运行时再设置并确保 Vulkan GPU 环境稳定）");
	}
	const QString skip_reason = upscale_pipeline_unavailable_reason();
	if (!skip_reason.isEmpty())
	{
		QSKIP(qPrintable(skip_reason));
	}
	if (!VideoEncoder::is_encoder_available(VideoEncoding::H264))
	{
		QSKIP("当前 FFmpeg 构建缺少 libx264，跳过视频端到端用例");
	}

	// 1) 与插帧模式用例相同的无音频源视频（640x480 / 12 帧 / 23.976fps）。
	QString source_video;
	QString source_error;
	QVERIFY2(create_source_video(test_work_dir(), QStringLiteral("upscale"),
								 &source_video, &source_error),
			 qPrintable(source_error));

	// 2) 超分模式（插帧关闭）：拆帧 → 超分 ×2 → 编码，行为与改造前一致。
	const QString out_dir
		= path_in_dir(test_work_dir(), QStringLiteral("video-upscale-out"));
	const QString temp_root
		= path_in_dir(test_work_dir(), QStringLiteral("video-upscale-temp"));
	reset_dir(out_dir);
	reset_dir(temp_root);

	ProcessRequest request;
	request.m_kind = MediaKind::VIDEO;
	request.m_mode = ProcessMode::SINGLE_FILE;
	request.m_input_path = source_video;
	request.m_output_path = out_dir;
	request.m_settings = video_settings(InterpolationMode::OFF);
	request.m_temp_directory = temp_root;
	QCOMPARE(video_processing_mode(request.m_settings),
			 VideoProcessingMode::UPSCALE);

	ProcessService service;
	const JobOutcome outcome = run_job(service, request, 300000);
	QVERIFY2(outcome.m_finished, "视频任务超时未结束");
	QVERIFY2(outcome.m_success, qPrintable(outcome.m_message));
	QCOMPARE(outcome.m_last_progress, 100);
	QVERIFY(!outcome.m_output.isEmpty());
	QVERIFY(QFileInfo::exists(outcome.m_output));
	QVERIFY(QFileInfo(outcome.m_output).size() > 0);

	// 3) 输出语义（超分模式，与改造前一致）：
	//    - 超分 ×2 → 1280x960
	//    - 帧数仍为 12（不插帧）
	//    - 帧率仍为源帧率 1199/50（不放大），时长不变
	const MediaProbeResult result_probe = MediaProbe::probe(outcome.m_output);
	QVERIFY2(result_probe.m_ok, qPrintable(result_probe.m_error.m_message));
	QVERIFY(result_probe.m_info.m_has_video);
	QVERIFY(!result_probe.m_info.m_has_audio);
	QCOMPARE(result_probe.m_info.m_video.m_width, 1280);
	QCOMPARE(result_probe.m_info.m_video.m_height, 960);
	QCOMPARE(result_probe.m_info.m_video.m_frame_count,
			 static_cast<qint64>(12));
	QVERIFY2(qAbs(result_probe.m_info.m_video.m_frame_rate - 23.976) < 0.1,
			 qPrintable(QStringLiteral("输出帧率异常：%1")
							.arg(result_probe.m_info.m_video.m_frame_rate)));
	QCOMPARE(result_probe.m_info.m_video.m_frame_rate_num, 1199);
	QCOMPARE(result_probe.m_info.m_video.m_frame_rate_den, 50);
	QVERIFY2(qAbs(result_probe.m_info.m_duration_seconds - 0.5) < 0.1,
			 qPrintable(QStringLiteral("输出时长异常：%1s")
							.arg(result_probe.m_info.m_duration_seconds)));

	// 4) 临时目录不泄漏。
	const QStringList leftovers = QDir(temp_root).entryList(
		QStringList{ QStringLiteral("resr_video_*") }, QDir::Dirs);
	QCOMPARE(leftovers.size(), 0);
}

QTEST_GUILESS_MAIN(InterpolationTest)
#include "test_interpolation.moc"

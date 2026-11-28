// ============================================================================
// 多引擎 / 视频插帧端到端验收工具（手动执行，不注册进 ctest）
//
// 用途：用真实素材 + 真实 ncnn-vulkan 引擎验证本次新增能力：
//   图片链路：任选已安装引擎的模型，校验输出尺寸 = 输入尺寸 × 模型默认倍数；
//   视频链路：动画视频模型 2 倍超分 + 可选 RIFE 插帧（关闭 / ×2 / ×4），
//             校验输出分辨率、帧率倍数、帧数与时长。
//
// 用法：
//   resr_feature_verify [--out <输出根目录>] [--temp <临时目录>]
//                       [--image-model <模型短名>] [--skip-image]
//                       [--video <视频路径>] [--interpolate <off|x2|x4>]
//                       [--interp-model <rife-v4.6|rife-anime|rife-hd|rife-uhd>]
//                       [--scene-threshold <0.00-1.00>]
//                       [--video-timeout <毫秒>]
//
// 模型短名取自 model_short_name()：real / anime / anime_video /
// realcugan_se / realcugan_pro / waifu2x_cunet / realsr_x4。
// 是否真的能跑由 bin/ 下该引擎与其模型目录是否存在决定（不存在则报错退出）。
// 退出码：0 = 全部指定链路通过；1 = 有失败。
// ============================================================================

#include "fileservice.h"
#include "logger.h"
#include "mediaprobe.h"
#include "mediasettings.h"
#include "processrequest.h"
#include "processservice.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImage>
#include <QStringList>
#include <QTextStream>
#include <QThread>

#include <cstdio>

namespace
{

struct JobResult
{
	bool m_ok = false;
	QString m_message;
	QString m_output;
	qint64 m_elapsed_ms = 0;
};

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

void
reset_dir(const QString &v_path)
{
	QDir(v_path).removeRecursively();
	QDir().mkpath(v_path);
}

QString
format_size(qint64 v_bytes)
{
	if (v_bytes >= 1024 * 1024)
	{
		return QStringLiteral("%1 MB").arg(v_bytes / (1024.0 * 1024.0), 0, 'f',
										   2);
	}
	if (v_bytes >= 1024)
	{
		return QStringLiteral("%1 KB").arg(v_bytes / 1024.0, 0, 'f', 2);
	}
	return QStringLiteral("%1 B").arg(v_bytes);
}

// 模型短名 -> ModelType（未知返回 false）
bool
parse_model(const QString &v_name, ModelType &v_model)
{
	for (const ModelType model : all_model_types())
	{
		if (model_short_name(model) == v_name)
		{
			v_model = model;
			return true;
		}
	}
	return false;
}

// 整数倍数 -> ScaleFactor（不支持的倍数返回 false）
bool
parse_scale(int v_scale, ScaleFactor &v_factor)
{
	switch (v_scale)
	{
		case 2:
			v_factor = ScaleFactor::SCALE2X;
			return true;
		case 3:
			v_factor = ScaleFactor::SCALE3X;
			return true;
		case 4:
			v_factor = ScaleFactor::SCALE4X;
			return true;
		default:
			return false;
	}
}

JobResult
run_job(const ProcessRequest &v_request, int v_timeout_ms)
{
	JobResult result;
	ProcessService service;
	bool finished = false;

	const QMetaObject::Connection status_connection = QObject::connect(
		&service, &ProcessService::status_changed,
		[](const ProcessStatus &v_status)
		{
			std::printf("    %3d%%  %s\n", v_status.m_progress_percent,
						qPrintable(v_status.m_message));
			std::fflush(stdout);
		});
	const QMetaObject::Connection output_connection = QObject::connect(
		&service, &ProcessService::output_ready,
		[&result](const QString &v_path) { result.m_output = v_path; });
	const QMetaObject::Connection finished_connection = QObject::connect(
		&service, &ProcessService::finished,
		[&result, &finished](bool v_ok, const QString &v_message)
		{
			result.m_ok = v_ok;
			result.m_message = v_message;
			finished = true;
		});

	QElapsedTimer timer;
	timer.start();
	service.start(v_request);
	while (!finished && timer.elapsed() < v_timeout_ms)
	{
		QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
		QThread::msleep(10);
	}
	result.m_elapsed_ms = timer.elapsed();

	QObject::disconnect(status_connection);
	QObject::disconnect(output_connection);
	QObject::disconnect(finished_connection);

	if (!finished)
	{
		service.stop();
		result.m_ok = false;
		result.m_message = QStringLiteral("超时（%1 ms）").arg(v_timeout_ms);
	}
	return result;
}

// ---------------------------------------------------------------------------
// 图片链路：指定模型单文件超分，校验输出尺寸 = 输入尺寸 × 模型默认倍数
// ---------------------------------------------------------------------------
bool
verify_image(const QString &v_root, const QString &v_output_root,
			 const QString &v_temp_dir, ModelType v_model,
			 const QString &v_input_path)
{
	const ModelDescriptor &descriptor = model_descriptor(v_model);
	const int scale = descriptor.m_default_scale;

	MediaSettings settings;
	settings.m_kind = MediaKind::IMAGE;
	settings.m_basic.m_model_type = v_model;
	if (!parse_scale(scale, settings.m_basic.m_scale_factor))
	{
		std::printf("  ❌ 图片模型 %s 的默认倍数 %d 不受支持\n",
					qPrintable(model_short_name(v_model)), scale);
		return false;
	}
	settings.m_advanced.m_output_format = OutputFormat::ORIGINAL;

	ProcessRequest request;
	request.m_kind = MediaKind::IMAGE;
	request.m_mode = ProcessMode::SINGLE_FILE;
	request.m_input_path = v_input_path;
	request.m_output_path = v_output_root;
	request.m_settings = settings;
	request.m_temp_directory = v_temp_dir;
	QDir().mkpath(request.m_output_path);

	const QString name
		= QStringLiteral("图片[%1]").arg(model_short_name(v_model));
	std::printf("\n=== %s：%s %d 倍 ===\n", qPrintable(name),
				qPrintable(engine_family_to_string(descriptor.m_engine)),
				scale);
	const JobResult result = run_job(request, 300000);
	if (!result.m_ok)
	{
		std::printf("  ❌ 处理失败：%s\n", qPrintable(result.m_message));
		return false;
	}

	// 输出文件由 OutputPathResolver 命名，这里直接扫描目录里的图片
	QString output_file = result.m_output;
	if (output_file.isEmpty() || !QFileInfo(output_file).isFile())
	{
		const QStringList entries
			= QDir(v_output_root)
				  .entryList({ QStringLiteral("*.png"), QStringLiteral("*.jpg"),
							   QStringLiteral("*.webp") },
							 QDir::Files, QDir::Name);
		if (entries.isEmpty())
		{
			std::printf("  ❌ 输出目录里没有图片文件\n");
			return false;
		}
		output_file = QDir(v_output_root).filePath(entries.first());
	}

	const QImage source(v_input_path);
	const QImage target(output_file);
	const bool ok = !target.isNull() && target.width() == source.width() * scale
					&& target.height() == source.height() * scale;
	std::printf("  %s 输出 %s：%dx%d -> %dx%d，%s，耗时 %.1fs\n",
				ok ? "✅" : "❌", qPrintable(QFileInfo(output_file).fileName()),
				source.width(), source.height(), target.width(),
				target.height(),
				qPrintable(format_size(QFileInfo(output_file).size())),
				result.m_elapsed_ms / 1000.0);
	Q_UNUSED(v_root);
	return ok;
}

// ---------------------------------------------------------------------------
// 视频链路：超分与插帧互斥。
//   - 插帧关闭（UPSCALE）：所选模型默认倍数超分，校验分辨率 ×scale；
//   - 插帧开启（INTERPOLATE）：**不做超分**，分辨率保持原样、帧率 ×N、帧数 ×N。
// 两种模式都校验帧率 / 帧数 / 时长。
// ---------------------------------------------------------------------------
bool
verify_video(const QString &v_output_root, const QString &v_temp_dir,
			 const QString &v_video_path, ModelType v_model,
			 InterpolationMode v_interpolation, InterpolationModel v_interp_model,
			 double v_scene_threshold, int v_timeout_ms)
{
	const int multiplier = interpolation_multiplier(v_interpolation);

	MediaSettings settings;
	settings.m_kind = MediaKind::VIDEO;
	settings.m_basic.m_model_type = v_model;
	settings.m_interpolation.m_mode = v_interpolation;
	settings.m_interpolation.m_model = v_interp_model;
	settings.m_interpolation.m_scene_threshold = clamp_scene_threshold(v_scene_threshold);

	// 互斥语义以 domain 契约为准：插帧开启 ⇒ INTERPOLATE（跳过超分）。
	const bool interpolation_only
		= video_processing_mode(settings) == VideoProcessingMode::INTERPOLATE;
	const ModelDescriptor &video_descriptor = model_descriptor(v_model);
	const int scale = video_descriptor.m_default_scale;
	if (!interpolation_only
		&& !parse_scale(scale, settings.m_basic.m_scale_factor))
	{
		std::printf("  ❌ 视频模型 %s 的默认倍数 %d 不受支持\n",
					qPrintable(model_short_name(v_model)), scale);
		return false;
	}
	// 插帧模式输出分辨率不变（期望倍数 1）；超分模式为模型默认倍数。
	const int expected_scale = interpolation_only ? 1 : scale;

	settings.m_advanced.m_output_format = OutputFormat::ORIGINAL;
	settings.m_video_encoding = VideoEncoding::H264;
	settings.m_video_quality = VideoQuality::BALANCED;

	ProcessRequest request;
	request.m_kind = MediaKind::VIDEO;
	request.m_mode = ProcessMode::SINGLE_FILE;
	request.m_input_path = v_video_path;
	request.m_output_path = v_output_root;
	request.m_settings = settings;
	request.m_temp_directory = v_temp_dir;
	QDir().mkpath(request.m_output_path);

	if (interpolation_only)
	{
		std::printf("\n=== 视频：插帧模式（不做超分）%s，帧率 ×%d，模型=%s，转场阈值=%.2f ===\n",
					qPrintable(interpolation_mode_to_string(v_interpolation)),
					multiplier,
					qPrintable(interpolation_model_to_token(v_interp_model)),
					settings.m_interpolation.m_scene_threshold);
	}
	else
	{
		std::printf("\n=== 视频：%s 超分 ×%d ===\n",
					qPrintable(model_short_name(v_model)), scale);
	}
	const MediaProbeResult source = MediaProbe::probe(v_video_path);
	if (!source.m_ok || !source.m_info.m_has_video)
	{
		std::printf("  ❌ 源视频探测失败：%s\n",
					qPrintable(source.m_error.m_message));
		return false;
	}

	const JobResult result = run_job(request, v_timeout_ms);
	if (!result.m_ok)
	{
		std::printf("  ❌ 处理失败：%s\n", qPrintable(result.m_message));
		return false;
	}

	// 输出文件：优先用 output_ready 给出的路径，否则扫描目录里的视频
	QString output_file = result.m_output;
	if (output_file.isEmpty() || !QFileInfo(output_file).isFile())
	{
		const QStringList entries
			= QDir(v_output_root)
				  .entryList({ QStringLiteral("*.mp4"), QStringLiteral("*.mkv"),
							   QStringLiteral("*.webm"),
							   QStringLiteral("*.mov") },
							 QDir::Files, QDir::Name);
		if (entries.isEmpty())
		{
			std::printf("  ❌ 输出目录里没有视频文件\n");
			return false;
		}
		output_file = QDir(v_output_root).filePath(entries.first());
	}

	const MediaProbeResult target = MediaProbe::probe(output_file);
	if (!target.m_ok || !target.m_info.m_has_video)
	{
		std::printf("  ❌ 输出探测失败：%s\n",
					qPrintable(target.m_error.m_message));
		return false;
	}

	const VideoStreamInfo &src = source.m_info.m_video;
	const VideoStreamInfo &dst = target.m_info.m_video;
	const qint64 expected_frames = src.m_frame_count * multiplier;
	const double expected_fps = src.m_frame_rate * multiplier;
	const bool frames_ok = qAbs(dst.m_frame_count - expected_frames)
						   <= qMax<qint64>(2, expected_frames / 100);
	const bool fps_ok
		= src.m_frame_rate > 0.0
		  && qAbs(dst.m_frame_rate - expected_fps) <= expected_fps * 0.02;
	const bool dims_ok = dst.m_width == src.m_width * expected_scale
						 && dst.m_height == src.m_height * expected_scale;
	const bool duration_ok = qAbs(target.m_info.m_duration_seconds
								  - source.m_info.m_duration_seconds)
							 <= source.m_info.m_duration_seconds * 0.05 + 0.2;
	const bool ok = frames_ok && fps_ok && dims_ok && duration_ok;

	std::printf("  源：%dx%d  %.3f fps  %lld 帧  %.2fs\n", src.m_width,
				src.m_height, src.m_frame_rate,
				static_cast<long long>(src.m_frame_count),
				source.m_info.m_duration_seconds);
	std::printf(
		"  出：%dx%d  %.3f fps  %lld 帧  %.2fs（期望 %dx%d / %.3f fps / %lld 帧）\n",
		dst.m_width, dst.m_height, dst.m_frame_rate,
		static_cast<long long>(dst.m_frame_count),
		target.m_info.m_duration_seconds, src.m_width * expected_scale,
		src.m_height * expected_scale, expected_fps,
		static_cast<long long>(expected_frames));
	std::printf("  %s 分辨率=%s 帧率=%s 帧数=%s 时长=%s，%s，耗时 %.1fs\n",
				ok ? "✅" : "❌", dims_ok ? "OK" : "BAD", fps_ok ? "OK" : "BAD",
				frames_ok ? "OK" : "BAD", duration_ok ? "OK" : "BAD",
				qPrintable(format_size(QFileInfo(output_file).size())),
				result.m_elapsed_ms / 1000.0);
	return ok;
}

} // namespace

int
main(int argc, char *argv[])
{
	QCoreApplication app(argc, argv);
	Logger::instance()->set_log_level(LogLevel::WARNING);

	const QString root = project_root();
	QString output_root = root + QStringLiteral("/build/feature_verify");
	QString temp_dir;
	QString image_model_name = QStringLiteral("real");
	QString video_path = root + QStringLiteral("/input/video/1.mp4");
	QString video_model_name = QStringLiteral("anime_video");
	InterpolationMode interpolation = InterpolationMode::OFF;
	InterpolationModel interpolation_model = InterpolationModel::RIFE_V46;
	double scene_threshold = 0.0;
	int video_timeout_ms = 1800000;
	bool skip_image = false;
	bool skip_video = false;

	// 默认临时目录放在输出根目录内：引擎子进程在本机沙箱下只能写工作区
	// 目录树，Windows 上若落在 %TEMP% 会导致引擎产物写失败。
	const QStringList arguments = app.arguments();
	for (int i = 1; i < arguments.size(); ++i)
	{
		const QString &arg = arguments.at(i);
		const bool has_value = i + 1 < arguments.size();
		if (arg == QStringLiteral("--out") && has_value)
		{
			output_root = arguments.at(++i);
		}
		else if (arg == QStringLiteral("--temp") && has_value)
		{
			temp_dir = arguments.at(++i);
		}
		else if (arg == QStringLiteral("--image-model") && has_value)
		{
			image_model_name = arguments.at(++i);
		}
		else if (arg == QStringLiteral("--skip-video"))
		{
			skip_video = true;
		}
		else if (arg == QStringLiteral("--skip-image"))
		{
			skip_image = true;
		}
		else if (arg == QStringLiteral("--video") && has_value)
		{
			video_path = arguments.at(++i);
		}
		else if (arg == QStringLiteral("--video-model") && has_value)
		{
			video_model_name = arguments.at(++i);
		}
		else if (arg == QStringLiteral("--interpolate") && has_value)
		{
			interpolation = string_to_interpolation_mode(arguments.at(++i));
		}
		else if (arg == QStringLiteral("--interp-model") && has_value)
		{
			interpolation_model
				= interpolation_model_from_token(arguments.at(++i));
		}
		else if (arg == QStringLiteral("--scene-threshold") && has_value)
		{
			scene_threshold = arguments.at(++i).toDouble();
		}
		else if (arg == QStringLiteral("--video-timeout") && has_value)
		{
			video_timeout_ms = arguments.at(++i).toInt();
		}
	}

	if (temp_dir.isEmpty())
	{
		temp_dir = output_root + QStringLiteral("/temp");
	}
	QDir().mkpath(temp_dir);

	QTextStream out(stdout);
	out << "工程根目录: " << root << "\n";
	out << "输出根目录: " << output_root << "\n";
	out << "临时目录:   " << temp_dir << "\n";
	out << "视频源:     " << video_path << "\n";
	out << "插帧模式:   " << interpolation_mode_to_string(interpolation)
		<< "\n";
	out << "插帧模型:   " << interpolation_model_to_token(interpolation_model)
		<< "\n";
	out << "转场阈值:   " << QString::number(clamp_scene_threshold(scene_threshold), 'f', 2)
		<< "\n";
	out.flush();
	reset_dir(output_root);
	QDir().mkpath(temp_dir);

	bool all_ok = true;

	if (!skip_image)
	{
		ModelType image_model = ModelType::REAL_ESRGAN_X4PLUS;
		if (!parse_model(image_model_name, image_model))
		{
			std::printf("❌ 未知模型短名: %s\n", qPrintable(image_model_name));
			return 1;
		}
		all_ok &= verify_image(root, output_root + QStringLiteral("/image"),
							   temp_dir, image_model,
							   root + QStringLiteral("/input/1.png"));
	}

	if (!skip_video)
	{
		ModelType video_model = ModelType::REAL_ESR_ANIMEVIDEOV3;
		if (!parse_model(video_model_name, video_model))
		{
			std::printf("❌ 未知视频模型短名: %s\n",
						qPrintable(video_model_name));
			return 1;
		}
		all_ok &= verify_video(output_root + QStringLiteral("/video"), temp_dir,
							   video_path, video_model, interpolation,
							   interpolation_model, scene_threshold,
							   video_timeout_ms);
	}

	std::printf("\n%s\n", all_ok ? "全部通过" : "存在失败项");
	return all_ok ? 0 : 1;
}



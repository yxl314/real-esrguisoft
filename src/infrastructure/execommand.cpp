#include "execommand.h"

#include "appsettings.h"
#include "logger.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>

namespace
{

constexpr int K_BIN_SEARCH_MAX_DEPTH = 10;

// 引擎在 bin 目录下的相对布局
const QString K_REALESRGAN_DIR = QStringLiteral("realesrgan");
// 可执行文件名按平台区分（Windows 带 .exe；Linux 无后缀），见
// mediasettings.h::engine_executable_name()
const QString K_REALESRGAN_EXE
	= engine_executable_name(EngineFamily::REAL_ESRGAN);
const QString K_MODELS_DIR = QStringLiteral("models");

// 与 Python core.NormalizePath 一致：去掉成对引号
QString
normalize_path(const QString &v_path)
{
	QString path = v_path;
	if (path.size() >= 2)
	{
		const QChar first = path.at(0);
		const QChar last = path.at(path.size() - 1);
		if ((first == QLatin1Char('"') && last == QLatin1Char('"'))
			|| (first == QLatin1Char('\'') && last == QLatin1Char('\'')))
		{
			path = path.mid(1, path.size() - 2);
		}
	}
	return QDir::cleanPath(path);
}

bool
has_engine(const QString &v_bin_dir)
{
	const QString exe_path = ExeCommand::realesrgan_executable(v_bin_dir);
	return QFileInfo(exe_path).isFile();
}

// 线程配置格式：load:proc:save，三段整数（对应 Real-ESRGAN 的 -j）。
// X-02：旧实现只查正则，接受 0:0:0（引擎可能除零/无工作线程）和超大值
// （线程爆炸，放大 TDR 风险）。这里与 safe 默认值保持一致，限制每段
// [1, K_MAX_THREAD_SEGMENT]；非法值由调用方回退到 safe_default_thread_count()。
constexpr int K_MIN_THREAD_SEGMENT = 1;
constexpr int K_MAX_THREAD_SEGMENT = 16;

bool
is_valid_thread_count(const QString &v_value)
{
	static const QRegularExpression pattern(
		QStringLiteral("^(\\d+):(\\d+):(\\d+)$"));
	const QRegularExpressionMatch match = pattern.match(v_value);
	if (!match.hasMatch())
	{
		return false;
	}
	for (int index = 1; index <= 3; ++index)
	{
		bool ok = false;
		const int segment = match.captured(index).toInt(&ok);
		if (!ok || segment < K_MIN_THREAD_SEGMENT
			|| segment > K_MAX_THREAD_SEGMENT)
		{
			return false;
		}
	}
	return true;
}

// 把用户指定的路径解析为绝对路径；相对路径按程序目录解析。
QString
absolute_user_path(const QString &v_path)
{
	const QString path = normalize_path(v_path);
	if (QDir::isRelativePath(path))
	{
		return QDir::cleanPath(QDir(QCoreApplication::applicationDirPath())
								   .absoluteFilePath(path));
	}
	return path;
}

// 用户指定路径 -> bin 目录；无法识别或找不到引擎时返回空串。
// 支持三种选择：bin 目录、bin/realesrgan 目录、引擎可执行文件本身。
QString
resolve_configured_bin(const QString &v_configured)
{
	if (v_configured.isEmpty())
	{
		return QString();
	}

	const QString path = absolute_user_path(v_configured);
	const QFileInfo info(path);
	QString bin_dir_path;
	if (info.isFile())
	{
		// 直接选中引擎可执行文件：<bin>/realesrgan/<exe>，bin 为上两级
		if (info.fileName().compare(K_REALESRGAN_EXE, Qt::CaseInsensitive) != 0)
		{
			return QString();
		}
		QDir bin_dir(info.absolutePath());
		if (!bin_dir.cdUp())
		{
			return QString();
		}
		bin_dir_path = bin_dir.absolutePath();
	}
	else if (info.isDir())
	{
		// 选中的就是 bin 目录（内含 realesrgan/）
		if (has_engine(path))
		{
			return path;
		}
		// 选中的是 bin/realesrgan 目录（引擎可执行文件在它下面）
		QDir bin_dir(path);
		if (!QFileInfo(bin_dir.filePath(K_REALESRGAN_EXE)).isFile()
			|| !bin_dir.cdUp())
		{
			return QString();
		}
		bin_dir_path = bin_dir.absolutePath();
	}
	else
	{
		return QString();
	}

	// 统一按标准布局校验：<bin>/realesrgan/realesrgan-ncnn-vulkan.exe 必须存在
	bin_dir_path = QDir::cleanPath(bin_dir_path);
	return has_engine(bin_dir_path) ? bin_dir_path : QString();
}

// 自动发现：从程序所在目录（及当前工作目录）向上搜索 bin 目录。
// 判定标准：<候选>/realesrgan/realesrgan-ncnn-vulkan.exe 存在。
QString
auto_discover_bin_directory()
{
	QDir dir(QCoreApplication::applicationDirPath());
	for (int depth = 0; dir.exists() && depth < K_BIN_SEARCH_MAX_DEPTH; ++depth)
	{
		const QString candidate
			= QDir::cleanPath(dir.absoluteFilePath(QStringLiteral("bin")));
		if (has_engine(candidate))
		{
			LOG_INFO(QStringLiteral("Found engine bin directory: %1")
						 .arg(candidate));
			return candidate;
		}
		const QString parent_path = dir.absolutePath();
		if (!dir.cdUp() || dir.absolutePath() == parent_path)
		{
			break;
		}
	}

	// 回退：当前工作目录下的 bin（从源码目录直接运行 / 测试时常见）
	const QString cwd_candidate
		= QDir::cleanPath(QDir::currentPath() + QStringLiteral("/bin"));
	if (has_engine(cwd_candidate))
	{
		LOG_INFO(QStringLiteral("Found engine bin directory from cwd: %1")
					 .arg(cwd_candidate));
		return cwd_candidate;
	}

	LOG_WARNING(
		QStringLiteral("Engine bin directory not found, using fallback: "
					   "%1")
			.arg(cwd_candidate));
	return cwd_candidate;
}

} // namespace

namespace ExeCommand
{

QString
bin_directory_for_path(const QString &v_path)
{
	return resolve_configured_bin(v_path.trimmed());
}

EngineLocation
engine_location()
{
	EngineLocation location;
	location.m_configured_path = AppSettings::engine_path();

	if (!location.m_configured_path.isEmpty())
	{
		location.m_bin_directory
			= resolve_configured_bin(location.m_configured_path);
		if (!location.m_bin_directory.isEmpty())
		{
			location.m_source = EnginePathSource::MANUAL;
			LOG_INFO(QStringLiteral("Using configured engine bin directory: %1")
						 .arg(location.m_bin_directory));
		}
		else
		{
			// 配置无效（路径被移动 / 删除 / 选错）：不静默改写用户设置，
			// 回退自动发现并在设置页如实提示。
			location.m_source = EnginePathSource::MANUAL_INVALID;
			LOG_WARNING(QStringLiteral(
							"Configured engine path is invalid, falling back "
							"to auto discovery: %1")
							.arg(location.m_configured_path));
		}
	}

	if (location.m_bin_directory.isEmpty())
	{
		location.m_bin_directory = auto_discover_bin_directory();
	}

	location.m_executable_path
		= realesrgan_executable(location.m_bin_directory);
	return location;
}

QString
discover_bin_directory()
{
	return engine_location().m_bin_directory;
}

QString
realesrgan_executable(const QString &v_bin_dir)
{
	return QDir::cleanPath(v_bin_dir + QStringLiteral("/") + K_REALESRGAN_DIR
						   + QStringLiteral("/") + K_REALESRGAN_EXE);
}

QString
models_directory(const QString &v_bin_dir)
{
	return QDir::cleanPath(v_bin_dir + QStringLiteral("/") + K_REALESRGAN_DIR
						   + QStringLiteral("/") + K_MODELS_DIR);
}

QStringList
upscale_arguments(const QString &v_input_path, const QString &v_output_path,
				  const QString &v_model_file_name, int v_scale,
				  const QString &v_output_format, GPUDevice v_gpu_device,
				  bool v_tta, const QString &v_tile_size,
				  const QString &v_thread_count, const QString &v_models_dir,
				  bool v_safe_retry)
{
	QStringList args;

	args << QStringLiteral("-i") << normalize_path(v_input_path);
	args << QStringLiteral("-o") << normalize_path(v_output_path);
	args << QStringLiteral("-n") << v_model_file_name;

	// 放大倍数：4 倍是引擎默认值，无需显式传（与 Python 一致）
	if (v_scale > 0 && v_scale != 4)
	{
		args << QStringLiteral("-s") << QString::number(v_scale);
	}

	// 输出格式：auto 时由输出路径扩展名决定，不传 -f
	if (!v_output_format.isEmpty()
		&& v_output_format.compare(QStringLiteral("auto"), Qt::CaseInsensitive)
			   != 0)
	{
		args << QStringLiteral("-f") << v_output_format.toLower();
	}

	switch (v_gpu_device)
	{
		case GPUDevice::GPU0:
			args << QStringLiteral("-g") << QStringLiteral("0");
			break;
		case GPUDevice::GPU1:
			args << QStringLiteral("-g") << QStringLiteral("1");
			break;
		case GPUDevice::GPU2:
			args << QStringLiteral("-g") << QStringLiteral("2");
			break;
		case GPUDevice::AUTO:
			break;
	}

	if (v_tta)
	{
		args << QStringLiteral("-x");
	}

	// 图块大小：task-34 TDR 加固——总是显式传 -t，不交给引擎自动选择。
	// 自动 / 0 / 非法值 → 安全默认 256；显式正整数值 clamp 到 [32, 1024]；
	// 崩溃降级重试固定使用更保守的 128（仅重试时，见 v_safe_retry）。
	int tile = safe_default_tile_size();
	if (v_safe_retry)
	{
		tile = safe_retry_tile_size();
	}
	else
	{
		const QString tile_text = v_tile_size.trimmed();
		bool tile_ok = false;
		const int parsed = tile_text.toInt(&tile_ok);
		if (tile_ok && parsed > 0 && tile_text != tile_size_auto_token())
		{
			tile = parsed;
			if (tile < safe_min_tile_size())
			{
				LOG_WARNING(QStringLiteral("Tile size %1 below minimum, "
										   "clamped to %2")
								.arg(tile)
								.arg(safe_min_tile_size()));
				tile = safe_min_tile_size();
			}
			else if (tile > safe_max_tile_size())
			{
				LOG_WARNING(QStringLiteral("Tile size %1 above maximum, "
										   "clamped to %2")
								.arg(tile)
								.arg(safe_max_tile_size()));
				tile = safe_max_tile_size();
			}
		}
	}
	args << QStringLiteral("-t") << QString::number(tile);

	// 线程配置：task-34 TDR 加固——总是显式传 -j；空 / 非法值回退安全默认
	// 1:1:2（而不是省略后使用引擎默认的 1:2:2）；崩溃降级重试固定 1:1:1。
	QString thread_count = v_thread_count.trimmed();
	if (v_safe_retry)
	{
		thread_count = safe_retry_thread_count();
	}
	else if (!is_valid_thread_count(thread_count))
	{
		if (!thread_count.isEmpty())
		{
			LOG_WARNING(QStringLiteral("Invalid thread count (expected "
									   "load:proc:save), fallback to %1")
							.arg(safe_default_thread_count()));
		}
		thread_count = safe_default_thread_count();
	}
	args << QStringLiteral("-j") << thread_count;

	// 显式锁定模型目录（旧 Python 依赖引擎相对 exe 目录解析 models/）
	if (!v_models_dir.isEmpty())
	{
		args << QStringLiteral("-m") << normalize_path(v_models_dir);
	}

	return args;
}

// ---------------------------------------------------------------------------
// 多引擎扩展
// ---------------------------------------------------------------------------
EngineInfo
engine_info(const QString &v_bin_dir, EngineFamily v_family)
{
	EngineInfo info;
	info.m_family = v_family;
	info.m_directory = QDir::cleanPath(v_bin_dir + QStringLiteral("/")
									   + engine_family_name(v_family));
	info.m_executable = QDir::cleanPath(info.m_directory + QStringLiteral("/")
										+ engine_executable_name(v_family));
	info.m_installed = QFileInfo(info.m_executable).isFile();
	return info;
}

QList<EngineInfo>
all_engine_infos(const QString &v_bin_dir)
{
	QList<EngineInfo> result;
	for (const EngineFamily family : all_engine_families())
	{
		result.append(engine_info(v_bin_dir, family));
	}
	return result;
}

QString
models_directory(const QString &v_bin_dir, ModelType v_model)
{
	const ModelDescriptor &descriptor = model_descriptor(v_model);
	return QDir::cleanPath(v_bin_dir + QStringLiteral("/")
						   + engine_family_name(descriptor.m_engine)
						   + QStringLiteral("/")
						   + descriptor.m_model_directory);
}

namespace
{

// 与旧 upscale_arguments 相同的图块解析规则（TDR 加固），供新引擎复用：
// 「自动 / 0 / 非法」→ 安全默认；显式值 clamp 到 [min, max]；重试固定 128。
int
resolved_tile_size(const QString &v_tile_size, bool v_safe_retry)
{
	if (v_safe_retry)
	{
		return safe_retry_tile_size();
	}
	int tile = safe_default_tile_size();
	const QString tile_text = v_tile_size.trimmed();
	bool tile_ok = false;
	const int parsed = tile_text.toInt(&tile_ok);
	if (tile_ok && parsed > 0 && tile_text != tile_size_auto_token())
	{
		tile = qBound(safe_min_tile_size(), parsed, safe_max_tile_size());
		if (tile != parsed)
		{
			LOG_WARNING(
				QStringLiteral("Tile size %1 out of range, clamped to %2")
					.arg(parsed)
					.arg(tile));
		}
	}
	return tile;
}

// 与旧 upscale_arguments 相同的线程解析规则（TDR 加固）。
QString
resolved_thread_count(const QString &v_thread_count, bool v_safe_retry)
{
	if (v_safe_retry)
	{
		return safe_retry_thread_count();
	}
	const QString thread_count = v_thread_count.trimmed();
	if (!is_valid_thread_count(thread_count))
	{
		if (!thread_count.isEmpty())
		{
			LOG_WARNING(QStringLiteral("Invalid thread count (expected "
									   "load:proc:save), fallback to %1")
							.arg(safe_default_thread_count()));
		}
		return safe_default_thread_count();
	}
	return thread_count;
}

// GPU 设备参数（AUTO 不传 -g）
void
append_gpu_device(QStringList &v_args, GPUDevice v_gpu_device)
{
	switch (v_gpu_device)
	{
		case GPUDevice::GPU0:
			v_args << QStringLiteral("-g") << QStringLiteral("0");
			break;
		case GPUDevice::GPU1:
			v_args << QStringLiteral("-g") << QStringLiteral("1");
			break;
		case GPUDevice::GPU2:
			v_args << QStringLiteral("-g") << QStringLiteral("2");
			break;
		case GPUDevice::AUTO:
			break;
	}
}

// 引擎 -n 降噪等级的有效范围 [-1, 3]（realcugan / waifu2x 一致）。模型表用
// -1 表示「该引擎不支持 -n」，对需要 -n 的引擎族属配置错误：回退 0（无降噪）
// 并告警，避免把 -1 当「保守降噪」误传给引擎。
constexpr int K_MIN_NOISE_LEVEL = -1;
constexpr int K_MAX_NOISE_LEVEL = 3;

int
resolved_noise_level(const ModelDescriptor &v_descriptor)
{
	int noise = v_descriptor.m_default_noise_level;
	if (noise < K_MIN_NOISE_LEVEL || noise > K_MAX_NOISE_LEVEL)
	{
		LOG_WARNING(QStringLiteral("Model noise level %1 out of range [-1, 3], "
								   "fallback to 0")
						.arg(noise));
		noise = 0;
	}
	return noise;
}

// Real-CUGAN 权重文件名里的降噪段：
// -1 → conservative，0 → no-denoise，1..3 → denoise{n}x。
QString
cugan_noise_segment(int v_noise_level)
{
	if (v_noise_level < 0)
	{
		return QStringLiteral("conservative");
	}
	if (v_noise_level == 0)
	{
		return QStringLiteral("no-denoise");
	}
	return QStringLiteral("denoise%1x").arg(v_noise_level);
}

// 新引擎族的输出格式：只接受 jpg / png / webp（jpeg 归一到 jpg）。
// 空 / auto 返回空串表示不传 -f（由输出路径扩展名自动决定）；未知格式同样
// 回退 auto 并告警，避免把 bmp 等引擎不支持的格式透传导致运行期失败。
QString
resolved_engine_output_format(const QString &v_output_format)
{
	QString format = v_output_format.trimmed().toLower();
	if (format.isEmpty() || format == QStringLiteral("auto"))
	{
		return QString();
	}
	if (format == QStringLiteral("jpeg"))
	{
		format = QStringLiteral("jpg");
	}
	if (format != QStringLiteral("jpg") && format != QStringLiteral("png")
		&& format != QStringLiteral("webp"))
	{
		LOG_WARNING(QStringLiteral("Unsupported engine output format: %1 "
								   "(expected jpg/png/webp), fallback to auto")
						.arg(v_output_format));
		return QString();
	}
	return format;
}

} // namespace

QString
engine_executable(const QString &v_bin_dir, ModelType v_model)
{
	return engine_info(v_bin_dir, model_descriptor(v_model).m_engine)
		.m_executable;
}

int
model_effective_scale(ModelType v_model, int v_scale)
{
	const ModelDescriptor &descriptor = model_descriptor(v_model);
	const int requested = v_scale > 0 ? v_scale : descriptor.m_default_scale;
	return model_clamp_scale(v_model, requested);
}

QString
model_weight_stem(ModelType v_model, int v_scale)
{
	const ModelDescriptor &descriptor = model_descriptor(v_model);
	const int scale = model_effective_scale(v_model, v_scale);

	switch (descriptor.m_engine)
	{
		case EngineFamily::REAL_ESRGAN:
			// 多倍数模型（realesr-animevideov3）引擎按 "<模型>-x<倍数>" 取权重，
			// 单倍数模型（x4plus 系列）只有无后缀权重文件。
			if (descriptor.m_supported_scales.size() > 1)
			{
				return descriptor.m_engine_model
					   + QStringLiteral("-x%1").arg(scale);
			}
			return descriptor.m_engine_model;
		case EngineFamily::REAL_CUGAN:
			return QStringLiteral("up%1x-%2")
				.arg(scale)
				.arg(cugan_noise_segment(resolved_noise_level(descriptor)));
		case EngineFamily::WAIFU2X:
		{
			const int noise = resolved_noise_level(descriptor);
			if (scale <= 1)
			{
				return QStringLiteral("noise%1_model").arg(noise);
			}
			return QStringLiteral("noise%1_scale%2.0x_model")
				.arg(noise)
				.arg(scale);
		}
		case EngineFamily::REAL_SR:
			return QStringLiteral("x%1").arg(scale);
		case EngineFamily::RIFE:
			// RIFE 插帧模型固定为 flownet（位于 rife-v4.x 目录下）
			return QStringLiteral("flownet");
	}
	return descriptor.m_engine_model;
}

QStringList
upscale_arguments(EngineFamily v_engine, const QString &v_input_path,
				  const QString &v_output_path, ModelType v_model, int v_scale,
				  const QString &v_output_format, GPUDevice v_gpu_device,
				  bool v_tta, const QString &v_tile_size,
				  const QString &v_thread_count, const QString &v_models_dir,
				  bool v_safe_retry)
{
	// Real-ESRGAN 完全沿用旧实现，保证既有图片 / 视频链路行为逐字符不变。
	// 引擎族与模型归属不一致时以模型归属为准（参数必须匹配实际要加载的模型，
	// 否则 -n / -c 等引擎专属参数会落到错误引擎上），再决定是否走旧实现。
	const ModelDescriptor &descriptor = model_descriptor(v_model);
	EngineFamily engine = v_engine;
	if (descriptor.m_engine != v_engine)
	{
		LOG_WARNING(QStringLiteral("Model %1 belongs to engine %2, ignoring "
								   "requested engine %3")
						.arg(static_cast<int>(v_model))
						.arg(static_cast<int>(descriptor.m_engine))
						.arg(static_cast<int>(v_engine)));
		engine = descriptor.m_engine;
	}
	if (engine == EngineFamily::REAL_ESRGAN)
	{
		return upscale_arguments(
			v_input_path, v_output_path, model_file_name(v_model), v_scale,
			v_output_format, v_gpu_device, v_tta, v_tile_size, v_thread_count,
			v_models_dir, v_safe_retry);
	}
	if (engine == EngineFamily::RIFE)
	{
		// RIFE 是插帧引擎，没有超分参数；调用方应使用 interpolate_arguments()
		LOG_WARNING(QStringLiteral("upscale_arguments() called with RIFE "
								   "interpolation engine, empty arguments"));
		return QStringList();
	}

	QStringList args;
	args << QStringLiteral("-i") << normalize_path(v_input_path);
	args << QStringLiteral("-o") << normalize_path(v_output_path);

	// 各引擎 -n 语义不同：realcugan / waifu2x 为降噪等级，realsr / esrgan 无 -n
	if (engine == EngineFamily::REAL_CUGAN || engine == EngineFamily::WAIFU2X)
	{
		args << QStringLiteral("-n")
			 << QString::number(resolved_noise_level(descriptor));
	}

	// 倍数：按模型表收敛（非法 / 不受支持的值回退到最近受支持倍数并告警）；
	// realsr 只有 4 倍模型，固定 -s 4。
	const int scale = model_effective_scale(v_model, v_scale);
	if (v_scale > 0 && scale != v_scale)
	{
		LOG_WARNING(QStringLiteral("Model %1 does not support scale %2, "
								   "clamped to %3")
						.arg(static_cast<int>(v_model))
						.arg(v_scale)
						.arg(scale));
	}
	if (engine == EngineFamily::REAL_SR)
	{
		args << QStringLiteral("-s") << QStringLiteral("4");
	}
	else
	{
		args << QStringLiteral("-s") << QString::number(scale);
	}

	// realcugan 的 sync-gap 模式：3 为默认且最稳（与引擎默认一致，显式锁定）
	if (engine == EngineFamily::REAL_CUGAN)
	{
		args << QStringLiteral("-c") << QStringLiteral("3");
	}

	const QString format = resolved_engine_output_format(v_output_format);
	if (!format.isEmpty())
	{
		args << QStringLiteral("-f") << format;
	}

	append_gpu_device(args, v_gpu_device);

	// TTA 只对声明支持的模型下发（模型表 m_supports_tta）；不支持时告警并忽略，
	// 避免引擎收到未知参数后直接退出。
	if (v_tta)
	{
		if (descriptor.m_supports_tta)
		{
			args << QStringLiteral("-x");
		}
		else
		{
			LOG_WARNING(
				QStringLiteral("Model %1 does not support TTA, ignore -x")
					.arg(static_cast<int>(v_model)));
		}
	}

	args << QStringLiteral("-t")
		 << QString::number(resolved_tile_size(v_tile_size, v_safe_retry));
	args << QStringLiteral("-j")
		 << resolved_thread_count(v_thread_count, v_safe_retry);

	if (!v_models_dir.isEmpty())
	{
		args << QStringLiteral("-m") << normalize_path(v_models_dir);
	}
	return args;
}

QStringList
interpolate_arguments(const QString &v_input_path, const QString &v_output_path,
					  int v_target_frame_count, GPUDevice v_gpu_device,
					  bool v_tta, const QString &v_thread_count,
					  const QString &v_model_dir, bool v_safe_retry)
{
	QStringList args;
	args << QStringLiteral("-i") << normalize_path(v_input_path);
	args << QStringLiteral("-o") << normalize_path(v_output_path);
	// rife 的 -n 是目标输出帧数（绝对帧数 = 输入帧数 × 帧率倍数），不是倍数；
	// <=1 的非法值不传 -n，回退引擎默认（输入帧数 ×2）并告警。
	if (v_target_frame_count > 1)
	{
		args << QStringLiteral("-n") << QString::number(v_target_frame_count);
	}
	else
	{
		LOG_WARNING(QStringLiteral("Invalid target frame count %1 for "
								   "interpolation, omit -n (engine default "
								   "is input frames x2)")
						.arg(v_target_frame_count));
	}
	args << QStringLiteral("-f") << QStringLiteral("png");
	append_gpu_device(args, v_gpu_device);
	if (v_tta)
	{
		args << QStringLiteral("-x");
	}
	// rife 没有图块参数，只接受 -j load:proc:save
	args << QStringLiteral("-j")
		 << resolved_thread_count(v_thread_count, v_safe_retry);
	if (!v_model_dir.isEmpty())
	{
		args << QStringLiteral("-m") << normalize_path(v_model_dir);
	}
	return args;
}

QString
file_dialog_filter(MediaKind v_kind)
{
	if (v_kind == MediaKind::VIDEO)
	{
		return QCoreApplication::translate(
			"ExeCommand", "视频文件 (*.mp4 *.mkv *.avi *.mov *.webm *.wmv "
						  "*.flv *.ts *.gif);;所有文件 (*.*)");
	}
	return QCoreApplication::translate(
		"ExeCommand",
		"图片文件 (*.jpg *.jpeg *.png *.webp *.bmp *.gif);;所有文件 (*.*)");
}

} // namespace ExeCommand

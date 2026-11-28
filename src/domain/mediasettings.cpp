#include "mediasettings.h"

#include <QCoreApplication>

#include <cmath>

// ---------------------------------------------------------------------------
// 枚举 -> 字符串
// ---------------------------------------------------------------------------
QString
media_kind_to_string(MediaKind v_kind)
{
	return v_kind == MediaKind::VIDEO
			   ? QCoreApplication::translate("MediaSettings", "视频")
			   : QCoreApplication::translate("MediaSettings", "图片");
}

QString
media_kind_token(MediaKind v_kind)
{
	// 日志 / 技术标识用（不翻译）：保证英文界面下日志不出现中英混杂。
	return v_kind == MediaKind::VIDEO ? QStringLiteral("video")
									  : QStringLiteral("image");
}

QString
image_type_to_string(ImageType v_type)
{
	switch (v_type)
	{
		case ImageType::REAL_IMAGE:
			return QCoreApplication::translate("MediaSettings", "真实图片");
		case ImageType::ANIME_IMAGE:
			return QCoreApplication::translate("MediaSettings", "动漫图片");
	}
	return QCoreApplication::translate("MediaSettings", "真实图片");
}

QString
model_type_to_string(ModelType v_type)
{
	switch (v_type)
	{
		case ModelType::REAL_ESRGAN_X4PLUS:
			return QStringLiteral("realesrgan-x4plus");
		case ModelType::REAL_ESRGAN_X4PLUS_ANIME:
			return QStringLiteral("realesrgan-x4plus-anime");
		case ModelType::REAL_ESR_ANIMEVIDEOV3:
			return QStringLiteral("realesr-animevideov3");
		case ModelType::REALCUGAN_SE:
			return QStringLiteral("models-se");
		case ModelType::REALCUGAN_PRO:
			return QStringLiteral("models-pro");
		case ModelType::WAIFU2X_CUNET:
			return QStringLiteral("models-cunet");
		case ModelType::REALSR_X4:
			return QStringLiteral("models-DF2K");
	}
	return QStringLiteral("realesrgan-x4plus");
}

QString
scale_factor_to_string(ScaleFactor v_factor)
{
	switch (v_factor)
	{
		case ScaleFactor::SCALE2X:
			return QCoreApplication::translate("MediaSettings", "2倍");
		case ScaleFactor::SCALE3X:
			return QCoreApplication::translate("MediaSettings", "3倍");
		case ScaleFactor::SCALE4X:
			return QCoreApplication::translate("MediaSettings", "4倍");
	}
	return QCoreApplication::translate("MediaSettings", "4倍");
}

QString
process_mode_to_string(ProcessMode v_mode)
{
	switch (v_mode)
	{
		case ProcessMode::SINGLE_FILE:
			return QCoreApplication::translate("MediaSettings", "单文件处理");
		case ProcessMode::BATCH_PROCESS:
			return QCoreApplication::translate("MediaSettings", "批量处理");
	}
	return QCoreApplication::translate("MediaSettings", "单文件处理");
}

QString
video_encoding_to_string(VideoEncoding v_encoding)
{
	switch (v_encoding)
	{
		case VideoEncoding::H264:
			return QStringLiteral("H.264");
		case VideoEncoding::H265:
			return QStringLiteral("H.265");
		case VideoEncoding::VP9:
			return QStringLiteral("VP9");
		case VideoEncoding::AV1:
			return QStringLiteral("AV1");
	}
	return QStringLiteral("H.264");
}

QString
video_quality_to_string(VideoQuality v_quality)
{
	switch (v_quality)
	{
		case VideoQuality::FAST:
			return QCoreApplication::translate("MediaSettings", "快速");
		case VideoQuality::BALANCED:
			return QCoreApplication::translate("MediaSettings", "均衡");
		case VideoQuality::QUALITY:
			return QCoreApplication::translate("MediaSettings", "质量");
	}
	return QCoreApplication::translate("MediaSettings", "均衡");
}

QString
output_format_to_string(OutputFormat v_format)
{
	switch (v_format)
	{
		case OutputFormat::ORIGINAL:
			return QCoreApplication::translate("MediaSettings", "原格式");
		case OutputFormat::JPG:
			return QStringLiteral("jpg");
		case OutputFormat::PNG:
			return QStringLiteral("png");
		case OutputFormat::WEB_P:
			return QStringLiteral("webp");
		case OutputFormat::MP4:
			return QStringLiteral("mp4");
		case OutputFormat::MKV:
			return QStringLiteral("mkv");
		case OutputFormat::AVI:
			return QStringLiteral("avi");
		case OutputFormat::MOV:
			return QStringLiteral("mov");
		case OutputFormat::WEB_M:
			return QStringLiteral("webm");
		case OutputFormat::GIF:
			return QStringLiteral("gif");
	}
	return QStringLiteral("原格式");
}

QString
gpu_device_to_string(GPUDevice v_device)
{
	switch (v_device)
	{
		case GPUDevice::AUTO:
			return QCoreApplication::translate("MediaSettings", "自动");
		case GPUDevice::GPU0:
			return QStringLiteral("0");
		case GPUDevice::GPU1:
			return QStringLiteral("1");
		case GPUDevice::GPU2:
			return QStringLiteral("2");
	}
	return QStringLiteral("自动");
}

// ---------------------------------------------------------------------------
// 字符串 -> 枚举
// ---------------------------------------------------------------------------
ImageType
string_to_image_type(const QString &v_str)
{
	if (v_str == QStringLiteral("真实图片"))
		return ImageType::REAL_IMAGE;
	if (v_str == QStringLiteral("动漫图片"))
		return ImageType::ANIME_IMAGE;
	return ImageType::REAL_IMAGE;
}

ModelType
string_to_model_type(const QString &v_str)
{
	if (v_str == QStringLiteral("realesrgan-x4plus"))
		return ModelType::REAL_ESRGAN_X4PLUS;
	if (v_str == QStringLiteral("realesrgan-x4plus-anime"))
		return ModelType::REAL_ESRGAN_X4PLUS_ANIME;
	if (v_str == QStringLiteral("realesr-animevideov3"))
		return ModelType::REAL_ESR_ANIMEVIDEOV3;
	return ModelType::REAL_ESRGAN_X4PLUS;
}

ScaleFactor
string_to_scale_factor(const QString &v_str)
{
	if (v_str == QStringLiteral("2倍"))
		return ScaleFactor::SCALE2X;
	if (v_str == QStringLiteral("3倍"))
		return ScaleFactor::SCALE3X;
	if (v_str == QStringLiteral("4倍"))
		return ScaleFactor::SCALE4X;
	return ScaleFactor::SCALE4X;
}

ProcessMode
string_to_process_mode(const QString &v_str)
{
	if (v_str == QStringLiteral("单文件处理"))
		return ProcessMode::SINGLE_FILE;
	if (v_str == QStringLiteral("批量处理"))
		return ProcessMode::BATCH_PROCESS;
	return ProcessMode::SINGLE_FILE;
}

VideoEncoding
string_to_video_encoding(const QString &v_str)
{
	if (v_str == QStringLiteral("H.264"))
		return VideoEncoding::H264;
	if (v_str == QStringLiteral("H.265"))
		return VideoEncoding::H265;
	if (v_str == QStringLiteral("VP9"))
		return VideoEncoding::VP9;
	if (v_str == QStringLiteral("AV1"))
		return VideoEncoding::AV1;
	return VideoEncoding::H264;
}

VideoQuality
string_to_video_quality(const QString &v_str)
{
	if (v_str == QStringLiteral("快速"))
		return VideoQuality::FAST;
	if (v_str == QStringLiteral("均衡"))
		return VideoQuality::BALANCED;
	if (v_str == QStringLiteral("质量"))
		return VideoQuality::QUALITY;
	return VideoQuality::BALANCED;
}

OutputFormat
string_to_output_format(const QString &v_str)
{
	if (v_str == QStringLiteral("原格式"))
		return OutputFormat::ORIGINAL;
	if (v_str == QStringLiteral("jpg"))
		return OutputFormat::JPG;
	if (v_str == QStringLiteral("png"))
		return OutputFormat::PNG;
	if (v_str == QStringLiteral("webp"))
		return OutputFormat::WEB_P;
	if (v_str == QStringLiteral("mp4"))
		return OutputFormat::MP4;
	if (v_str == QStringLiteral("mkv"))
		return OutputFormat::MKV;
	if (v_str == QStringLiteral("avi"))
		return OutputFormat::AVI;
	if (v_str == QStringLiteral("mov"))
		return OutputFormat::MOV;
	if (v_str == QStringLiteral("webm"))
		return OutputFormat::WEB_M;
	if (v_str == QStringLiteral("gif"))
		return OutputFormat::GIF;
	return OutputFormat::ORIGINAL;
}

GPUDevice
string_to_gpu_device(const QString &v_str)
{
	if (v_str == QStringLiteral("自动"))
		return GPUDevice::AUTO;
	if (v_str == QStringLiteral("0"))
		return GPUDevice::GPU0;
	if (v_str == QStringLiteral("1"))
		return GPUDevice::GPU1;
	if (v_str == QStringLiteral("2"))
		return GPUDevice::GPU2;
	return GPUDevice::AUTO;
}

// ---------------------------------------------------------------------------
// 领域辅助函数
// ---------------------------------------------------------------------------
QString
model_short_name(ModelType v_type)
{
	switch (v_type)
	{
		case ModelType::REAL_ESRGAN_X4PLUS:
			return QStringLiteral("real");
		case ModelType::REAL_ESRGAN_X4PLUS_ANIME:
			return QStringLiteral("anime");
		case ModelType::REAL_ESR_ANIMEVIDEOV3:
			return QStringLiteral("anime_video");
		case ModelType::REALCUGAN_SE:
			return QStringLiteral("realcugan_se");
		case ModelType::REALCUGAN_PRO:
			return QStringLiteral("realcugan_pro");
		case ModelType::WAIFU2X_CUNET:
			return QStringLiteral("waifu2x_cunet");
		case ModelType::REALSR_X4:
			return QStringLiteral("realsr_x4");
	}
	return QStringLiteral("real");
}

QString
model_file_name(ModelType v_type)
{
	switch (v_type)
	{
		case ModelType::REAL_ESRGAN_X4PLUS:
			return QStringLiteral("realesrgan-x4plus");
		case ModelType::REAL_ESRGAN_X4PLUS_ANIME:
			return QStringLiteral("realesrgan-x4plus-anime");
		case ModelType::REAL_ESR_ANIMEVIDEOV3:
			return QStringLiteral("realesr-animevideov3");
		case ModelType::REALCUGAN_SE:
			return QStringLiteral("models-se");
		case ModelType::REALCUGAN_PRO:
			return QStringLiteral("models-pro");
		case ModelType::WAIFU2X_CUNET:
			return QStringLiteral("models-cunet");
		case ModelType::REALSR_X4:
			return QStringLiteral("models-DF2K");
	}
	return QStringLiteral("realesrgan-x4plus");
}

int
model_default_scale(ModelType v_type)
{
	// 动漫视频模型（realesr-animevideov3）默认 2 倍，其余默认 4 倍
	return v_type == ModelType::REAL_ESR_ANIMEVIDEOV3 ? 2 : 4;
}

// ---------------------------------------------------------------------------
// 引擎族 / 模型描述表 / 插帧
// ---------------------------------------------------------------------------
namespace
{

// 静态模型描述表：UI 枚举、命令行参数、倍数合法性都从这里来。
// 注意：前三个 Real-ESRGAN 模型保持原有行为不变（-n / models 目录 / 倍数），
// 以免破坏既有配置与测试。
const QList<ModelDescriptor> &
model_descriptor_table()
{
	static const QList<ModelDescriptor> table = {
		// --- Real-ESRGAN ---
		{ ModelType::REAL_ESRGAN_X4PLUS,
		  EngineFamily::REAL_ESRGAN,
		  QStringLiteral("realesrgan-x4plus"),
		  QStringLiteral("models"),
		  { 4 },
		  4,
		  -1,
		  true,
		  false },
		{ ModelType::REAL_ESRGAN_X4PLUS_ANIME,
		  EngineFamily::REAL_ESRGAN,
		  QStringLiteral("realesrgan-x4plus-anime"),
		  QStringLiteral("models"),
		  { 4 },
		  4,
		  -1,
		  true,
		  true },
		{ ModelType::REAL_ESR_ANIMEVIDEOV3,
		  EngineFamily::REAL_ESRGAN,
		  QStringLiteral("realesr-animevideov3"),
		  QStringLiteral("models"),
		  { 2, 3, 4 },
		  2,
		  -1,
		  true,
		  true },
		// --- Real-CUGAN（-n 为降噪等级，-s 支持 2/3/4）---
		{ ModelType::REALCUGAN_SE,
		  EngineFamily::REAL_CUGAN,
		  QStringLiteral("models-se"),
		  QStringLiteral("models-se"),
		  { 2, 3, 4 },
		  2,
		  0,
		  true,
		  true },
		{ ModelType::REALCUGAN_PRO,
		  EngineFamily::REAL_CUGAN,
		  QStringLiteral("models-pro"),
		  QStringLiteral("models-pro"),
		  { 2, 3 },
		  2,
		  0,
		  true,
		  true },
		// --- waifu2x（-n 为降噪等级，-s 支持 1/2/4/8/16/32；本项目只暴露 2 倍）---
		{ ModelType::WAIFU2X_CUNET,
		  EngineFamily::WAIFU2X,
		  QStringLiteral("models-cunet"),
		  QStringLiteral("models-cunet"),
		  { 2 },
		  2,
		  0,
		  true,
		  true },
		// --- RealSR（固定 4 倍，无 -n）---
		{ ModelType::REALSR_X4,
		  EngineFamily::REAL_SR,
		  QStringLiteral("models-DF2K"),
		  QStringLiteral("models-DF2K"),
		  { 4 },
		  4,
		  -1,
		  true,
		  false },
	};
	return table;
}

} // namespace

QList<EngineFamily>
all_engine_families()
{
	return { EngineFamily::REAL_ESRGAN, EngineFamily::REAL_CUGAN,
			 EngineFamily::WAIFU2X, EngineFamily::REAL_SR };
}

QString
engine_family_name(EngineFamily v_family)
{
	switch (v_family)
	{
		case EngineFamily::REAL_ESRGAN:
			return QStringLiteral("realesrgan");
		case EngineFamily::REAL_CUGAN:
			return QStringLiteral("realcugan");
		case EngineFamily::WAIFU2X:
			return QStringLiteral("waifu2x");
		case EngineFamily::REAL_SR:
			return QStringLiteral("realsr");
		case EngineFamily::RIFE:
			return QStringLiteral("rife");
	}
	return QStringLiteral("realesrgan");
}

QString
engine_executable_name(EngineFamily v_family)
{
	// Windows 发布包的可执行文件带 .exe；Linux（用于构建/CI 验证）无后缀
	QString name
		= engine_family_name(v_family) + QStringLiteral("-ncnn-vulkan");
#if defined(Q_OS_WIN)
	name += QStringLiteral(".exe");
#endif
	return name;
}

QString
engine_family_to_string(EngineFamily v_family)
{
	switch (v_family)
	{
		case EngineFamily::REAL_ESRGAN:
			return QCoreApplication::translate("MediaSettings", "Real-ESRGAN");
		case EngineFamily::REAL_CUGAN:
			return QCoreApplication::translate("MediaSettings", "Real-CUGAN");
		case EngineFamily::WAIFU2X:
			return QCoreApplication::translate("MediaSettings", "waifu2x");
		case EngineFamily::REAL_SR:
			return QCoreApplication::translate("MediaSettings", "RealSR");
		case EngineFamily::RIFE:
			return QCoreApplication::translate("MediaSettings", "RIFE 插帧");
	}
	return QCoreApplication::translate("MediaSettings", "Real-ESRGAN");
}

EngineFamily
string_to_engine_family(const QString &v_str)
{
	const QString text = v_str.trimmed().toLower();
	if (text == QStringLiteral("realcugan")
		|| text == QStringLiteral("real_cugan"))
	{
		return EngineFamily::REAL_CUGAN;
	}
	if (text == QStringLiteral("waifu2x"))
	{
		return EngineFamily::WAIFU2X;
	}
	if (text == QStringLiteral("realsr") || text == QStringLiteral("real_sr"))
	{
		return EngineFamily::REAL_SR;
	}
	if (text == QStringLiteral("rife"))
	{
		return EngineFamily::RIFE;
	}
	return EngineFamily::REAL_ESRGAN;
}

const ModelDescriptor &
model_descriptor(ModelType v_type)
{
	for (const ModelDescriptor &descriptor : model_descriptor_table())
	{
		if (descriptor.m_type == v_type)
		{
			return descriptor;
		}
	}
	return model_descriptor_table().first();
}

QList<ModelType>
model_types_for_engine(EngineFamily v_engine)
{
	QList<ModelType> result;
	for (const ModelDescriptor &descriptor : model_descriptor_table())
	{
		if (descriptor.m_engine == v_engine)
		{
			result.append(descriptor.m_type);
		}
	}
	return result;
}

QList<ModelType>
all_model_types()
{
	QList<ModelType> result;
	for (const ModelDescriptor &descriptor : model_descriptor_table())
	{
		result.append(descriptor.m_type);
	}
	return result;
}

bool
model_supports_scale(ModelType v_type, int v_scale)
{
	return model_descriptor(v_type).m_supported_scales.contains(v_scale);
}

int
model_clamp_scale(ModelType v_type, int v_scale)
{
	const ModelDescriptor &descriptor = model_descriptor(v_type);
	if (descriptor.m_supported_scales.contains(v_scale))
	{
		return v_scale;
	}
	int best = descriptor.m_default_scale;
	int best_distance = qAbs(best - v_scale);
	for (const int candidate : descriptor.m_supported_scales)
	{
		const int distance = qAbs(candidate - v_scale);
		if (distance < best_distance)
		{
			best = candidate;
			best_distance = distance;
		}
	}
	return best;
}

QString
interpolation_mode_to_string(InterpolationMode v_mode)
{
	switch (v_mode)
	{
		case InterpolationMode::OFF:
			return QCoreApplication::translate("MediaSettings", "关闭");
		case InterpolationMode::X2:
			return QCoreApplication::translate("MediaSettings", "帧率 ×2");
		case InterpolationMode::X4:
			return QCoreApplication::translate("MediaSettings", "帧率 ×4");
	}
	return QCoreApplication::translate("MediaSettings", "关闭");
}

InterpolationMode
string_to_interpolation_mode(const QString &v_str)
{
	const QString text = v_str.trimmed().toLower();
	if (text == QStringLiteral("x2") || text == QStringLiteral("2"))
	{
		return InterpolationMode::X2;
	}
	if (text == QStringLiteral("x4") || text == QStringLiteral("4"))
	{
		return InterpolationMode::X4;
	}
	return InterpolationMode::OFF;
}

int
interpolation_multiplier(InterpolationMode v_mode)
{
	switch (v_mode)
	{
		case InterpolationMode::OFF:
			return 1;
		case InterpolationMode::X2:
			return 2;
		case InterpolationMode::X4:
			return 4;
	}
	return 1;
}

// ---------------------------------------------------------------------------
// 插帧模型描述表（RIFE：v4.6 / anime / HD / UHD）
// ---------------------------------------------------------------------------
namespace
{

// 模型必需权重文件（相对模型目录）：rife-v4.6 只有 flownet；anime / HD / UHD
// 为三网络结构（flownet + contextnet + fusionnet），每个网络各 .param + .bin。
QStringList
interpolation_model_required_files(InterpolationModel v_model)
{
	switch (v_model)
	{
		case InterpolationModel::RIFE_V46:
			return { QStringLiteral("flownet.param"),
					 QStringLiteral("flownet.bin") };
		case InterpolationModel::RIFE_ANIME:
		case InterpolationModel::RIFE_HD:
		case InterpolationModel::RIFE_UHD:
			return { QStringLiteral("flownet.param"),
					 QStringLiteral("flownet.bin"),
					 QStringLiteral("contextnet.param"),
					 QStringLiteral("contextnet.bin"),
					 QStringLiteral("fusionnet.param"),
					 QStringLiteral("fusionnet.bin") };
	}
	return { QStringLiteral("flownet.param"), QStringLiteral("flownet.bin") };
}

} // namespace

QList<InterpolationModel>
all_interpolation_models()
{
	// 顺序即 UI 顺序：默认模型 v4.6 置顶
	return { InterpolationModel::RIFE_V46, InterpolationModel::RIFE_ANIME,
			 InterpolationModel::RIFE_HD, InterpolationModel::RIFE_UHD };
}

InterpolationModelDescriptor
interpolation_model_descriptor(InterpolationModel v_model)
{
	// 默认值即 RIFE_V46 描述：越界 / 未知枚举回退默认模型（与
	// model_descriptor() 的未知枚举回退风格一致）。
	InterpolationModelDescriptor descriptor;
	descriptor.m_model = InterpolationModel::RIFE_V46;
	descriptor.m_directory = QStringLiteral("rife-v4.6");
	descriptor.m_required_files
		= interpolation_model_required_files(InterpolationModel::RIFE_V46);
	descriptor.m_display_name
		= QCoreApplication::translate("MediaSettings", "RIFE v4.6（通用）");
	switch (v_model)
	{
		case InterpolationModel::RIFE_V46:
			break;
		case InterpolationModel::RIFE_ANIME:
			descriptor.m_model = InterpolationModel::RIFE_ANIME;
			descriptor.m_directory = QStringLiteral("rife-anime");
			descriptor.m_required_files = interpolation_model_required_files(
				InterpolationModel::RIFE_ANIME);
			// 旧模型不支持 -n：引擎只能默认 ×2 输出（实测报错
			// "only rife-v4 model support custom numframe and timestep"）。
			descriptor.m_supports_custom_frame_count = false;
			descriptor.m_display_name = QCoreApplication::translate(
				"MediaSettings", "RIFE Anime（动漫）");
			break;
		case InterpolationModel::RIFE_HD:
			descriptor.m_model = InterpolationModel::RIFE_HD;
			descriptor.m_directory = QStringLiteral("rife-HD");
			descriptor.m_required_files = interpolation_model_required_files(
				InterpolationModel::RIFE_HD);
			descriptor.m_supports_custom_frame_count = false;
			descriptor.m_display_name = QCoreApplication::translate(
				"MediaSettings", "RIFE HD（高清）");
			break;
		case InterpolationModel::RIFE_UHD:
			descriptor.m_model = InterpolationModel::RIFE_UHD;
			descriptor.m_directory = QStringLiteral("rife-UHD");
			descriptor.m_required_files = interpolation_model_required_files(
				InterpolationModel::RIFE_UHD);
			descriptor.m_supports_custom_frame_count = false;
			descriptor.m_display_name = QCoreApplication::translate(
				"MediaSettings", "RIFE UHD（超高清）");
			break;
	}
	return descriptor;
}

QString
interpolation_model_to_token(InterpolationModel v_model)
{
	switch (v_model)
	{
		case InterpolationModel::RIFE_V46:
			return QStringLiteral("rife-v4.6");
		case InterpolationModel::RIFE_ANIME:
			return QStringLiteral("rife-anime");
		case InterpolationModel::RIFE_HD:
			return QStringLiteral("rife-hd");
		case InterpolationModel::RIFE_UHD:
			return QStringLiteral("rife-uhd");
	}
	return QStringLiteral("rife-v4.6");
}

InterpolationModel
interpolation_model_from_token(const QString &v_str)
{
	// 大小写不敏感 + 去空白；未知 token 回退默认模型（避免脏配置把插帧
	// 意外切到不存在的模型目录）。
	const QString text = v_str.trimmed().toLower();
	if (text == QStringLiteral("rife-anime"))
	{
		return InterpolationModel::RIFE_ANIME;
	}
	if (text == QStringLiteral("rife-hd"))
	{
		return InterpolationModel::RIFE_HD;
	}
	if (text == QStringLiteral("rife-uhd"))
	{
		return InterpolationModel::RIFE_UHD;
	}
	return InterpolationModel::RIFE_V46;
}

QString
interpolation_model_directory(InterpolationModel v_model)
{
	return interpolation_model_descriptor(v_model).m_directory;
}

bool
interpolation_model_supports_custom_frame_count(InterpolationModel v_model)
{
	// RIFE 引擎的 `-n`（目标输出帧数）只有 rife-v4 系模型支持；旧模型
	// （rife-anime / rife-HD / rife-UHD）传 -n 会直接报错退出。
	return interpolation_model_descriptor(v_model)
		.m_supports_custom_frame_count;
}

int
interpolation_model_max_multiplier(InterpolationModel v_model)
{
	// 不支持 -n 的旧模型无法按任意倍数输出：引擎默认只做 ×2。
	return interpolation_model_supports_custom_frame_count(v_model) ? 4 : 2;
}

double
clamp_scene_threshold(double v_threshold)
{
	// 非有限值（NaN / ±inf）与负值都视为「关闭」；上界 clamp 到 1.0
	// （1.0 仍可能命中「全黑↔全白」这类完全切换的帧对）。
	if (!std::isfinite(v_threshold) || v_threshold <= 0.0)
	{
		return 0.0;
	}
	if (v_threshold >= 1.0)
	{
		return 1.0;
	}
	return v_threshold;
}

bool
scene_threshold_enabled(const InterpolationSettings &v_settings)
{
	// 转场阈值只在插帧模式生效：插帧关闭（倍数 = 1）时恒为 false。
	// InterpolationSettings 不携带媒体种类，调用方已确认视频模式
	//（等价于 video_processing_mode(视频设置) == INTERPOLATE）。
	return interpolation_multiplier(v_settings.m_mode) > 1
		   && clamp_scene_threshold(v_settings.m_scene_threshold) > 0.0;
}

QString
scene_threshold_dump_value(double v_threshold)
{
	// 设置 dump 统一两位小数（0.00 表示关闭）；clamp 后格式化避免 dump 出
	// NaN / inf 等不可读内容。
	return QString::number(clamp_scene_threshold(v_threshold), 'f', 2);
}

VideoProcessingMode
video_processing_mode(const MediaSettings &v_settings)
{
	// 超分与插帧互斥：视频插帧开启即进入「插帧模式」，此时不做超分；
	// 图片模式不支持插帧，恒为超分。
	if (v_settings.m_kind == MediaKind::VIDEO
		&& interpolation_multiplier(v_settings.m_interpolation.m_mode) > 1)
	{
		return VideoProcessingMode::INTERPOLATE;
	}
	return VideoProcessingMode::UPSCALE;
}

QString
video_processing_mode_token(VideoProcessingMode v_mode)
{
	switch (v_mode)
	{
		case VideoProcessingMode::UPSCALE:
			return QStringLiteral("upscale");
		case VideoProcessingMode::INTERPOLATE:
			return QStringLiteral("interpolate");
	}
	return QStringLiteral("upscale");
}

QString
output_format_extension(OutputFormat v_format)
{
	switch (v_format)
	{
		case OutputFormat::JPG:
			return QStringLiteral("jpg");
		case OutputFormat::PNG:
			return QStringLiteral("png");
		case OutputFormat::WEB_P:
			return QStringLiteral("webp");
		case OutputFormat::MP4:
			return QStringLiteral("mp4");
		case OutputFormat::MKV:
			return QStringLiteral("mkv");
		case OutputFormat::AVI:
			return QStringLiteral("avi");
		case OutputFormat::MOV:
			return QStringLiteral("mov");
		case OutputFormat::WEB_M:
			return QStringLiteral("webm");
		case OutputFormat::GIF:
			return QStringLiteral("gif");
		case OutputFormat::ORIGINAL:
			return QString();
	}
	return QString();
}

VideoEncodeParams
video_encode_params(VideoEncoding v_encoding, VideoQuality v_quality)
{
	const bool software_codec = (v_encoding == VideoEncoding::H264
								 || v_encoding == VideoEncoding::H265);

	switch (v_quality)
	{
		case VideoQuality::FAST:
			// 快速：优先速度，质量稍低
			return software_codec
					   ? VideoEncodeParams{ 28, QStringLiteral("ultrafast") }
					   : VideoEncodeParams{ 35, QStringLiteral("fast") };
		case VideoQuality::QUALITY:
			// 质量：优先质量，速度较慢
			return software_codec
					   ? VideoEncodeParams{ 18, QStringLiteral("slow") }
					   : VideoEncodeParams{ 25, QStringLiteral("slow") };
		case VideoQuality::BALANCED:
			break;
	}
	// 均衡（默认）：速度与质量平衡
	return software_codec ? VideoEncodeParams{ 23, QStringLiteral("medium") }
						  : VideoEncodeParams{ 30, QStringLiteral("medium") };
}

bool
is_engine_image_format(const QString &v_extension)
{
	QString extension = v_extension;
	if (extension.startsWith(QLatin1Char('.')))
	{
		extension.remove(0, 1);
	}
	extension = extension.toLower();

	return extension == QStringLiteral("jpg")
		   || extension == QStringLiteral("jpeg")
		   || extension == QStringLiteral("png")
		   || extension == QStringLiteral("webp");
}

QList<OutputFormat>
image_output_format_options()
{
	// 枚举顺序即 UI 下拉顺序（视图用 itemData 承载，不靠文本反解）
	return { OutputFormat::ORIGINAL, OutputFormat::JPG, OutputFormat::PNG,
			 OutputFormat::WEB_P };
}

QList<OutputFormat>
video_output_format_options()
{
	// 阶段二方案 B：GIF 输出已移除（仅保留为输入格式）；枚举顺序即 UI 顺序。
	return { OutputFormat::ORIGINAL, OutputFormat::MP4, OutputFormat::MKV,
			 OutputFormat::AVI,		 OutputFormat::MOV, OutputFormat::WEB_M };
}

QString
tile_size_auto_token()
{
	// 图块大小「自动」的规范值（非翻译显示文本）：UI collect 写入该 token，
	// 领域数据保持中文规范值不变，显示层的翻译由视图负责。
	return QStringLiteral("自动");
}

int
safe_default_tile_size()
{
	// 自动图块的安全默认值：显式 256 而不是让引擎自动选择。引擎在 12GB 级
	// 显存上自动图块可能很大，单次 dispatch 时间不可控，是 TDR 的风险放大
	// 因素（详见 docs/ci.md 与 task-34 加固说明）。
	return 256;
}

int
safe_min_tile_size()
{
	return 32;
}

int
safe_max_tile_size()
{
	return 1024;
}

QString
safe_default_thread_count()
{
	// 单推理线程：避免两个推理线程共享 Vulkan 设备带来的并发压力。
	return QStringLiteral("1:1:2");
}

int
safe_retry_tile_size()
{
	// 引擎崩溃后的降级重试参数：更小图块 + 单线程，仅重试时使用。
	return 128;
}

QString
safe_retry_thread_count()
{
	return QStringLiteral("1:1:1");
}

QStringList
image_output_format_names()
{
	return { output_format_to_string(OutputFormat::ORIGINAL),
			 output_format_to_string(OutputFormat::JPG),
			 output_format_to_string(OutputFormat::PNG),
			 output_format_to_string(OutputFormat::WEB_P) };
}

QStringList
video_output_format_names()
{
	// 视频输出候选（阶段二按产品决策移除 gif）：原生 libav 编码链路没有
	// GIF 编码器，此前 UI 提供 gif 但任务必然失败；GIF 作为输入仍可解码，
	// 默认输出由视频服务映射到 mp4。OutputFormat::GIF 枚举保留用于兼容
	// 旧配置/字符串解析，不再出现在输出格式下拉里。
	return { output_format_to_string(OutputFormat::ORIGINAL),
			 output_format_to_string(OutputFormat::MP4),
			 output_format_to_string(OutputFormat::MKV),
			 output_format_to_string(OutputFormat::AVI),
			 output_format_to_string(OutputFormat::MOV),
			 output_format_to_string(OutputFormat::WEB_M) };
}
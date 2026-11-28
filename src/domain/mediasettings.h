#ifndef MEDIASETTINGS_H
#define MEDIASETTINGS_H

// ============================================================================
// 领域层 - 媒体处理设置模型
//
// 本文件定义了应用的核心领域类型（纯数据 + 枚举），不依赖任何 Qt 界面类，
// 也不依赖任何业务服务。上层（模型 / 视图 / 控制器）均可引用本层，但本层
// 不得反向依赖任何上层。
// ============================================================================

#include <QList>
#include <QString>
#include <QStringList>

// 媒体种类：决定整个处理管线走图片分支还是视频分支
enum class MediaKind
{
	IMAGE, // 图片
	VIDEO  // 视频
};

// 图片类型枚举
enum class ImageType
{
	REAL_IMAGE, // 真实图片
	ANIME_IMAGE // 动漫图片
};

// 超分 / 插帧引擎族：每个族是独立的 ncnn-vulkan 可执行文件 + 自己的模型目录布局。
// bin 目录布局：bin/<engine-name>/<exe> 与 bin/<engine-name>/<model-dir>/
enum class EngineFamily
{
	REAL_ESRGAN, // realesrgan-ncnn-vulkan
	REAL_CUGAN,	 // realcugan-ncnn-vulkan
	WAIFU2X,	 // waifu2x-ncnn-vulkan
	REAL_SR,	 // realsr-ncnn-vulkan
	RIFE		 // rife-ncnn-vulkan（视频插帧）
};

// 模型类型枚举。
// 每个枚举项对应「某个引擎族的某个模型目录」，具体参数由 model_descriptor()
// 的静态表描述（引擎参数 -n、模型目录、可用倍数、是否支持 TTA 等）。
enum class ModelType
{
	// Real-ESRGAN
	REAL_ESRGAN_X4PLUS,		  // realesrgan-x4plus
	REAL_ESRGAN_X4PLUS_ANIME, // realesrgan-x4plus-anime
	REAL_ESR_ANIMEVIDEOV3,	  // realesr-animevideov3
	// Real-CUGAN
	REALCUGAN_SE,  // models-se
	REALCUGAN_PRO, // models-pro
	// waifu2x
	WAIFU2X_CUNET, // models-cunet
	// RealSR
	REALSR_X4 // models-DF2K / models-DF2K_JPEG
};

// 模型静态描述：UI 枚举、命令行参数、倍数合法性都从这张表读取，
// 避免在视图 / 基础设施层各写一份 switch。
struct ModelDescriptor
{
	ModelType m_type = ModelType::REAL_ESRGAN_X4PLUS;
	EngineFamily m_engine = EngineFamily::REAL_ESRGAN;
	// 传给引擎 -n 的值（realesrgan-x4plus / models-se / models-cunet / ...）
	QString m_engine_model;
	// 模型目录（相对该引擎目录，如 "models" / "models-se" / "rife-v4.6"）
	QString m_model_directory;
	// 该模型支持的放大倍数（UI 只展示这些）
	QList<int> m_supported_scales;
	int m_default_scale = 4;
	// 降噪等级（realcugan / waifu2x 的 -n）；-1 表示不支持该参数
	int m_default_noise_level = -1;
	bool m_supports_tta = true;
	// 是否为动画向模型（供 UI 分组 / 提示）
	bool m_anime_oriented = false;
};

// 视频插帧：输出帧率倍数（关闭 / 2 倍 / 4 倍）
enum class InterpolationMode
{
	OFF, // 不插帧
	X2,	 // 帧率 ×2
	X4	 // 帧率 ×4
};

// 视频插帧模型（RIFE ncnn-vulkan 的模型目录）：不同模型对不同素材类型
// （通用 / 动漫 / 高清 / 超高清）效果不同；必需权重文件由
// interpolation_model_descriptor() 的静态表描述。
enum class InterpolationModel
{
	RIFE_V46,	// rife-v4.6（通用，默认）
	RIFE_ANIME, // rife-anime（动漫）
	RIFE_HD,	// rife-HD（高清）
	RIFE_UHD	// rife-UHD（超高清）
};

// 视频处理方式：超分与插帧**互斥**（一次任务只做其中一种，避免叠加产生不可预测
// 行为；与 video2x 的功能划分一致）。
//   - UPSCALE：插帧关闭 → 走超分链路（拆帧 → 超分 → 编码）；
//   - INTERPOLATE：插帧开启 → **跳过超分**，原分辨率插帧（拆帧 → 插帧 → 编码，
//     输出帧率 = 原帧率 × 倍数，分辨率不变）。
enum class VideoProcessingMode
{
	UPSCALE,
	INTERPOLATE
};

// 插帧设置（仅视频模式使用；图片模式忽略）
struct InterpolationSettings
{
	InterpolationMode m_mode = InterpolationMode::OFF;
	// 转场阈值（场景切换检测）：0 = 关闭；有效范围 [0.0, 1.0]；仅在插帧模式
	// 生效。跨场景不做插值（保持前一原始帧），避免鬼影 / 混合帧。
	double m_scene_threshold = 0.0;
	// 插帧模型：默认 rife-v4.6（通用）；仅插帧模式生效。
	InterpolationModel m_model = InterpolationModel::RIFE_V46;
};

// 放大倍数枚举
enum class ScaleFactor
{
	SCALE2X, // 2倍
	SCALE3X, // 3倍
	SCALE4X	 // 4倍
};

// 处理模式枚举
enum class ProcessMode
{
	SINGLE_FILE,  // 单文件处理
	BATCH_PROCESS // 批量处理
};

// 视频编码格式枚举
enum class VideoEncoding
{
	H264, // H.264
	H265, // H.265
	VP9,  // VP9
	AV1	  // AV1
};

// 视频编码质量枚举
enum class VideoQuality
{
	FAST,	  // 快速
	BALANCED, // 均衡
	QUALITY	  // 质量
};

// 输出格式枚举
enum class OutputFormat
{
	ORIGINAL, // 原格式
	JPG,	  // jpg
	PNG,	  // png
	WEB_P,	  // webp
	MP4,	  // mp4
	MKV,	  // mkv
	AVI,	  // avi
	MOV,	  // mov
	WEB_M,	  // webm
	GIF		  // gif
};

// GPU设备枚举
enum class GPUDevice
{
	AUTO, // 自动
	GPU0, // GPU 0
	GPU1, // GPU 1
	GPU2  // GPU 2
};

// 基础设置（图片类型 / 模型 / 放大倍数）
struct BasicSettings
{
	ImageType m_image_type = ImageType::REAL_IMAGE;
	ModelType m_model_type = ModelType::REAL_ESRGAN_X4PLUS;
	ScaleFactor m_scale_factor = ScaleFactor::SCALE4X;
};

// 高级参数（输出格式 / GPU / 图块 / TTA / 线程数）
struct AdvancedSettings
{
	OutputFormat m_output_format = OutputFormat::ORIGINAL;
	GPUDevice m_gpu_device = GPUDevice::AUTO;
	// 图块大小「自动」= 显式安全默认 256（见 safe_default_tile_size()）：
	// 不省略 -t 交给引擎自动选择，避免 12GB 级显存下自动图块过大导致单次
	// GPU dispatch 时间不可控（TDR 风险，task-34 加固）。
	QString m_tile_size = QStringLiteral("自动");
	bool m_tta_mode = false;
	// 默认线程 1:1:2（单推理线程，降低并发 Vulkan 压力；见
	// safe_default_thread_count()），不再使用引擎默认的 1:2:2。
	QString m_thread_count = QStringLiteral("1:1:2");
};

// 统一的媒体处理设置：
// 原先的 ImageSettings / VideoSettings 通过继承拆分，导致模型层依赖视图层
// 的 settings.h 且 ExeRunner 需要向下转型。这里收敛为单一结构体，
// 图片模式下视频相关字段保持默认值且不会被使用。
struct MediaSettings
{
	MediaKind m_kind = MediaKind::IMAGE;				   // 媒体种类
	BasicSettings m_basic;								   // 基础设置
	AdvancedSettings m_advanced;						   // 高级参数
	ProcessMode m_process_mode = ProcessMode::SINGLE_FILE; // 处理模式
	VideoEncoding m_video_encoding = VideoEncoding::H264;  // 视频编码格式
	VideoQuality m_video_quality = VideoQuality::BALANCED; // 视频编码质量
	InterpolationSettings m_interpolation;				   // 视频插帧
};

// ---------------------------------------------------------------------------
// 枚举 <-> 展示字符串 互相转换（供视图层使用）
// ---------------------------------------------------------------------------
QString
media_kind_to_string(MediaKind v_kind);
QString
image_type_to_string(ImageType v_type);
QString
model_type_to_string(ModelType v_type);
QString
scale_factor_to_string(ScaleFactor v_factor);
QString
process_mode_to_string(ProcessMode v_mode);
QString
video_encoding_to_string(VideoEncoding v_encoding);
QString
video_quality_to_string(VideoQuality v_quality);
QString
output_format_to_string(OutputFormat v_format);
QString
gpu_device_to_string(GPUDevice v_device);

ImageType
string_to_image_type(const QString &v_str);
ModelType
string_to_model_type(const QString &v_str);
ScaleFactor
string_to_scale_factor(const QString &v_str);
ProcessMode
string_to_process_mode(const QString &v_str);
VideoEncoding
string_to_video_encoding(const QString &v_str);
VideoQuality
string_to_video_quality(const QString &v_str);
OutputFormat
string_to_output_format(const QString &v_str);
GPUDevice
string_to_gpu_device(const QString &v_str);

// ---------------------------------------------------------------------------
// 领域辅助函数
// ---------------------------------------------------------------------------
// 模型对应的命令行短名（real / anime / anime_video）
QString
model_short_name(ModelType v_type);

// 模型对应的 realesrgan 引擎模型文件名（realesrgan-x4plus 等）
QString
model_file_name(ModelType v_type);

// 模型默认放大倍数：anime / real = 4，anime_video = 2
//（对应 Python core.MODEL_DEFAULT_SCALE）
int
model_default_scale(ModelType v_type);

// ---------------------------------------------------------------------------
// 引擎族 / 模型描述表 / 视频插帧（多引擎扩展，video2x 风格能力）
// ---------------------------------------------------------------------------
// 全部引擎族（顺序即 UI 分组顺序）
QList<EngineFamily>
all_engine_families();

// 引擎族对应的 bin 子目录名 / 可执行文件名（"realesrgan" /
// "realesrgan-ncnn-vulkan.exe"）
QString
engine_family_name(EngineFamily v_family);
QString
engine_executable_name(EngineFamily v_family);

// 引擎族显示名（翻译文本，供设置页 / 模型下拉分组使用）
QString
engine_family_to_string(EngineFamily v_family);

EngineFamily
string_to_engine_family(const QString &v_str);

// 模型静态描述（越界 / 未知枚举回退到 REAL_ESRGAN_X4PLUS 的描述）
const ModelDescriptor &
model_descriptor(ModelType v_type);

// 某个引擎族支持的全部模型（UI 按引擎分组枚举）
QList<ModelType>
model_types_for_engine(EngineFamily v_engine);

// 全部模型（顺序即 UI 展示顺序）
QList<ModelType>
all_model_types();

// 模型是否支持指定倍数；clamp 版本返回最接近的受支持倍数
bool
model_supports_scale(ModelType v_type, int v_scale);
int
model_clamp_scale(ModelType v_type, int v_scale);

// 插帧模式 <-> 展示文本 / 帧率倍数
QString
interpolation_mode_to_string(InterpolationMode v_mode);
InterpolationMode
string_to_interpolation_mode(const QString &v_str);
int
interpolation_multiplier(InterpolationMode v_mode);

// ---------------------------------------------------------------------------
// 插帧模型描述表（RIFE：v4.6 / anime / HD / UHD）
// ---------------------------------------------------------------------------
// 模型静态描述：模型目录（相对 bin/rife/）、必需权重文件（相对模型目录）与
// 已翻译展示名。UI 只从这张表渲染，避免在视图 / 基础设施层各写一份 switch。
struct InterpolationModelDescriptor
{
	InterpolationModel m_model = InterpolationModel::RIFE_V46;
	QString m_directory;		  // "rife-v4.6" / "rife-anime" / ...
	QStringList m_required_files; // {"flownet.param", "flownet.bin", ...}
	QString m_display_name;		  // 已翻译展示名（tr）
	// 是否支持 RIFE 的 `-n` 自定义输出帧数：仅 rife-v4 系模型支持；旧模型
	// （anime / HD / UHD）只能按引擎默认 ×2 输出，故最大倍数为 ×2。
	bool m_supports_custom_frame_count = true;
};

// 全部插帧模型（顺序即 UI 顺序，默认 v4.6 置顶）
QList<InterpolationModel>
all_interpolation_models();
// 插帧模型静态描述（越界 / 未知枚举回退 RIFE_V46）
InterpolationModelDescriptor
interpolation_model_descriptor(InterpolationModel v_model);
// 插帧模型 <-> 非翻译 token（rife-v4.6 / rife-anime / rife-hd / rife-uhd）
QString
interpolation_model_to_token(InterpolationModel v_model);
InterpolationModel
interpolation_model_from_token(const QString &v_str);
// 插帧模型目录名（相对 bin/rife/，如 rife-v4.6 / rife-anime）
QString
interpolation_model_directory(InterpolationModel v_model);
// 插帧模型是否支持自定义输出帧数（`-n`，仅 rife-v4 系模型支持）。
// 旧模型（anime / HD / UHD）只能按引擎默认行为输出 ×2，不支持 ×4。
bool
interpolation_model_supports_custom_frame_count(InterpolationModel v_model);
// 插帧模型支持的最大帧率倍数：支持 `-n` → 4；否则 → 2。
int
interpolation_model_max_multiplier(InterpolationModel v_model);

// 转场阈值（场景切换检测，仅插帧模式生效）：
//   - clamp_scene_threshold()：非有限值 / 越界回退 / clamp 到 [0, 1]；
//   - scene_threshold_enabled()：插帧开启且阈值 > 0（入参是插帧设置，调用方
//     需已确认视频模式；语义等价于 video_processing_mode(视频设置) == INTERPOLATE）；
//   - scene_threshold_dump_value()：设置 dump 的两位小数文本（0.00 = 关闭），
//     UI dump 与单测共用同一格式，避免两处格式化不一致。
double
clamp_scene_threshold(double v_threshold);
bool
scene_threshold_enabled(const InterpolationSettings &v_settings);
QString
scene_threshold_dump_value(double v_threshold);

// 视频处理方式：超分与插帧互斥（一次任务只做其中一种）。
// 判定规则：插帧模式 != OFF ⇒ INTERPOLATE（跳过超分），否则 UPSCALE。
// 图片模式恒为 UPSCALE（图片不支持插帧）。
VideoProcessingMode
video_processing_mode(const MediaSettings &v_settings);
// 视频处理方式的非翻译 token（"upscale" / "interpolate"），供日志使用。
QString
video_processing_mode_token(VideoProcessingMode v_mode);

// 输出格式对应的文件扩展名（"原格式" 返回空串表示沿用输入格式）
QString
output_format_extension(OutputFormat v_format);

// 视频编码质量档 + 编码格式 → (CRF, preset)
//（对应 Python video.GetEncodingParams：h264/h265 与 vp9/av1 两套矩阵）
struct VideoEncodeParams
{
	int m_crf = 23;
	QString m_preset = QStringLiteral("medium");
};

VideoEncodeParams
video_encode_params(VideoEncoding v_encoding, VideoQuality v_quality);

// 媒体种类的非翻译 token（"image" / "video"），供日志等不翻译场景使用；
// 展示文案请用 media_kind_to_string()。
QString
media_kind_token(MediaKind v_kind);

// 扩展名（可带点，大小写不敏感）是否属于 realesrgan 引擎可原生解码 / 编码的
// 图片格式（jpg/jpeg/png/webp）；bmp/gif 等需要先经 QImage 转成 PNG 再送引擎。
bool
is_engine_image_format(const QString &v_extension);

// 图片 / 视频模式的输出格式枚举顺序（即 UI 下拉顺序；视图用 itemData 承载）。
QList<OutputFormat>
image_output_format_options();
QList<OutputFormat>
video_output_format_options();

// 图块大小「自动」的领域规范值（非翻译 token，供 UI collect 写入）。
QString
tile_size_auto_token();

// 引擎安全调用参数（task-34 TDR 加固的单一来源；domain 与 ExeCommand 共用）：
//   - 图块「自动 / 0 / 非法」时显式传 -t 256，而不是省略让引擎自动决策；
//   - 显式图块值限制在 [32, 1024]，越界按边界值处理并告警；
//   - 默认线程为 1:1:2（单推理线程），且 -j 总是显式传入；
//   - 崩溃降级重试使用更保守的 -t 128 -j 1:1:1（仅重试时使用，不写回用户设置）。
int
safe_default_tile_size();
int
safe_min_tile_size();
int
safe_max_tile_size();
QString
safe_default_thread_count();
int
safe_retry_tile_size();
QString
safe_retry_thread_count();

// 图片模式允许的输出格式选项（展示用；即 *_options() 的翻译显示文本）
QStringList
image_output_format_names();
// 视频模式允许的输出格式选项（展示用）。
// 注意：不含 gif —— 原生 libav 链路没有 GIF 编码器，GIF 仅作为输入格式支持；
// OutputFormat::GIF 枚举本身保留用于旧配置/字符串兼容与输入识别。
QStringList
video_output_format_names();

#endif // MEDIASETTINGS_H
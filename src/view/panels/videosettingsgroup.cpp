#include "videosettingsgroup.h"

#include "action_button.h"
#include "hint_label.h"
#include "labeledwidget.h"
#include "tooltips.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QVBoxLayout>

namespace
{
// 卡内边距（紧凑密度）
const int K_CARD_PADDING = 12;
// 控件高度（ui-spec 1.6：常规 32）
const int K_CONTROL_HEIGHT = 32;
// 英文条目（H.264 / Balanced 等）均短于中文场景，宽度保持原值
const int K_ENCODING_WIDTH = 112;
const int K_QUALITY_WIDTH = 96;
// 处理方式 / 插帧条目在英文下最长 "Frame rate ×2"（约 90px），加 padding 与
// 箭头预留 24px 后 128 可完整显示；两行同宽便于左右对齐。
const int K_PROCESSING_MODE_WIDTH = 128;
const int K_INTERPOLATION_WIDTH = 128;
// 转场阈值：两位小数 + 上下箭头，96px 足够显示「0.00」；与编码质量同宽。
const int K_SCENE_THRESHOLD_WIDTH = 96;
// 插帧模型展示名（RIFE v4.6（通用）/ RIFE Anime（动漫））较长：与基本设置卡
// 的模型下拉（190px）协调，取 168px 保证中文全显示、英文不省略。
const int K_INTERPOLATION_MODEL_WIDTH = 168;

template <typename T>
T
combo_enum_value(const QComboBox *v_combo, T v_default)
{
	const QVariant data = v_combo->currentData();
	return data.isValid() ? static_cast<T>(data.toInt()) : v_default;
}

template <typename T>
void
select_combo_enum(QComboBox *v_combo, T v_value)
{
	const int index = v_combo->findData(static_cast<int>(v_value));
	if (index >= 0)
	{
		v_combo->setCurrentIndex(index);
	}
}

// 禁用下拉条目：「插帧」在 RIFE 引擎缺失时仍展示（说明能力存在但缺引擎），
// 只禁止选择；与基本设置卡禁用引擎分组标题同一实现。
void
disable_combo_item(QComboBox *v_combo, int v_index)
{
	QStandardItemModel *model
		= qobject_cast<QStandardItemModel *>(v_combo->model());
	if (model == nullptr)
	{
		return;
	}
	if (QStandardItem *item = model->item(v_index))
	{
		item->setFlags(item->flags()
					   & ~(Qt::ItemIsEnabled | Qt::ItemIsSelectable));
	}
}

// 视频处理方式显示名（超分 / 插帧）。处理方式是视频功能划分，不是领域
// token，展示文案由视图层 tr() 提供。
QString
processing_mode_display_name(VideoProcessingMode v_mode)
{
	return v_mode == VideoProcessingMode::INTERPOLATE
			   ? VideoSettingsGroup::tr("插帧")
			   : VideoSettingsGroup::tr("超分");
}
} // namespace

VideoSettingsGroup::VideoSettingsGroup(QWidget *v_parent)
	: CardWidget(VideoSettingsGroup::tr("视频设置"), v_parent),
	  m_refresh_btn(new ActionButton(ActionButton::Variant::ICON_COMPACT,
									 QString(), QStringLiteral("refresh-cw"),
									 this)),
	  m_processing_mode_row(nullptr), m_encoding_row(nullptr),
	  m_quality_row(nullptr), m_interpolation_row(nullptr),
	  m_interpolation_model_row(nullptr), m_scene_threshold_row(nullptr),
	  m_processing_mode_combo(new QComboBox(this)),
	  m_encoding_combo(new QComboBox(this)),
	  m_quality_combo(new QComboBox(this)),
	  m_interpolation_combo(new QComboBox(this)),
	  m_interpolation_model_combo(new QComboBox(this)),
	  m_scene_threshold_spin(new QDoubleSpinBox(this)),
	  m_image_mode_hint(new HintLabel(
		  VideoSettingsGroup::tr("切换到视频处理后可设置编码与质量"), this)),
	  m_interpolation_hint(new HintLabel(QString(), this)),
	  m_interpolation_install_hint(new HintLabel(QString(), this)),
	  m_interpolation_install_btn(new ActionButton(
		  ActionButton::Variant::SECONDARY,
		  VideoSettingsGroup::tr("前往设置页"), QStringLiteral("settings"),
		  this)),
	  m_controls_visible(false)
{
	setProperty("panelName", QStringLiteral("videoSettings"));
	set_padding(K_CARD_PADDING);
	body_layout()->setSpacing(8);

	m_refresh_btn->setToolTip(VideoSettingsGroup::tr("恢复本卡默认"));
	add_header_action(m_refresh_btn);
	// 只恢复本组的处理方式 / 编码格式 / 编码质量 / 插帧倍数，不再触发全局
	// 会话重置（F5 才是全局重置）
	connect(m_refresh_btn, &QPushButton::clicked, this,
			&VideoSettingsGroup::reset_to_defaults);

	// —— 处理方式：超分 / 插帧（互斥的功能划分，默认超分）——
	rebuild_processing_mode_items(VideoProcessingMode::UPSCALE);
	m_processing_mode_combo->setObjectName(
		QStringLiteral("processingModeCombo"));
	m_processing_mode_combo->setFixedWidth(K_PROCESSING_MODE_WIDTH);
	m_processing_mode_combo->setFixedHeight(K_CONTROL_HEIGHT);
	m_processing_mode_row = new LabeledWidget(
		VideoSettingsGroup::tr("处理方式"), m_processing_mode_combo, this);
	body_layout()->addWidget(m_processing_mode_row);

	// RIFE 插帧引擎缺失提示（一句结论 + 短原因 + 前往设置页按钮；仅在
	// 插帧处理入口展示，不展示长绝对路径墙）
	m_interpolation_install_hint->setWordWrap(true);
	m_interpolation_install_hint->hide();
	body_layout()->addWidget(m_interpolation_install_hint);
	m_interpolation_install_btn->setText(
		VideoSettingsGroup::tr("前往设置页"));
	m_interpolation_install_btn->hide();
	body_layout()->addWidget(m_interpolation_install_btn);
	connect(m_interpolation_install_btn, &QPushButton::clicked, this,
			&VideoSettingsGroup::navigate_settings_requested);

	// —— 编码格式 ——
	rebuild_encoding_items(VideoEncoding::H264);
	m_encoding_combo->setFixedWidth(K_ENCODING_WIDTH);
	m_encoding_combo->setFixedHeight(K_CONTROL_HEIGHT);
	m_encoding_row = new LabeledWidget(VideoSettingsGroup::tr("编码格式"),
									   m_encoding_combo, this);
	body_layout()->addWidget(m_encoding_row);

	// —— 编码质量 ——
	rebuild_quality_items(VideoQuality::BALANCED);
	m_quality_combo->setFixedWidth(K_QUALITY_WIDTH);
	m_quality_combo->setFixedHeight(K_CONTROL_HEIGHT);
	m_quality_row = new LabeledWidget(VideoSettingsGroup::tr("编码质量"),
									  m_quality_combo, this);
	body_layout()->addWidget(m_quality_row);

	// —— 插帧设置：帧率倍数（×2 / ×4，默认 ×2；仅插帧模式展示）——
	rebuild_interpolation_items(InterpolationMode::X2);
	m_interpolation_combo->setObjectName(QStringLiteral("interpolationCombo"));
	m_interpolation_combo->setFixedWidth(K_INTERPOLATION_WIDTH);
	m_interpolation_combo->setFixedHeight(K_CONTROL_HEIGHT);
	m_interpolation_row = new LabeledWidget(VideoSettingsGroup::tr("帧率倍数"),
											m_interpolation_combo, this);
	body_layout()->addWidget(m_interpolation_row);

	// —— 插帧模型：v4.6 / anime / HD / UHD（默认 v4.6；仅插帧模式展示）——
	rebuild_interpolation_model_items(InterpolationModel::RIFE_V46);
	m_interpolation_model_combo->setObjectName(
		QStringLiteral("interpolationModelCombo"));
	m_interpolation_model_combo->setFixedWidth(K_INTERPOLATION_MODEL_WIDTH);
	m_interpolation_model_combo->setFixedHeight(K_CONTROL_HEIGHT);
	m_interpolation_model_row = new LabeledWidget(
		VideoSettingsGroup::tr("插帧模型"), m_interpolation_model_combo, this);
	body_layout()->addWidget(m_interpolation_model_row);

	// —— 转场阈值：场景切换检测（0.00 = 关闭，仅插帧模式展示）——
	m_scene_threshold_spin->setObjectName(QStringLiteral("sceneThresholdSpin"));
	m_scene_threshold_spin->setRange(0.0, 1.0);
	m_scene_threshold_spin->setSingleStep(0.05);
	m_scene_threshold_spin->setDecimals(2);
	m_scene_threshold_spin->setValue(0.0);
	m_scene_threshold_spin->setFixedWidth(K_SCENE_THRESHOLD_WIDTH);
	m_scene_threshold_spin->setFixedHeight(K_CONTROL_HEIGHT);
	m_scene_threshold_row = new LabeledWidget(
		VideoSettingsGroup::tr("转场阈值"), m_scene_threshold_spin, this);
	body_layout()->addWidget(m_scene_threshold_row);

	// 插帧输出语义（输出帧率 = 原帧率 × 倍数，分辨率不变、不做超分）
	m_interpolation_hint->setWordWrap(true);
	body_layout()->addWidget(m_interpolation_hint);

	m_image_mode_hint->hide();
	m_image_mode_hint->setWordWrap(true);
	body_layout()->addWidget(m_image_mode_hint);

	connect(m_processing_mode_combo,
			QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			&VideoSettingsGroup::on_processing_mode_changed);
	connect(m_interpolation_combo,
			QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			&VideoSettingsGroup::refresh_interpolation_hint);
	connect(m_interpolation_model_combo,
			QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			&VideoSettingsGroup::on_interpolation_model_changed);

	update_tooltips();
	update_label_widths();
	// 初始按图片模式渲染：隐藏视频相关行
	set_controls_visible(false);
}

VideoProcessingMode
VideoSettingsGroup::processing_mode() const
{
	// 处理方式由工作台入口（侧栏「超分处理 / 插帧处理」）决定，卡内不再提供
	// 下拉；组合框仅保留为内部状态载体（隐藏），不参与判定。
	return m_entry_mode;
}

void
VideoSettingsGroup::set_workbench_entry(VideoProcessingMode v_entry)
{
	// 入口只可能是超分 / 插帧两种；调用方保证语义正确。
	if (m_entry_mode != v_entry)
	{
		m_entry_mode = v_entry;
		// 隐藏的组合框与入口保持同步：旧验收脚本仍可能按 objectName 查找
		// 该控件，且切页后内部状态不应残留上一次入口的选择。
		const QSignalBlocker blocker(m_processing_mode_combo);
		select_combo_enum(m_processing_mode_combo, v_entry);
	}
	refresh_processing_mode_visibility();
}

VideoEncoding
VideoSettingsGroup::encoding() const
{
	return combo_enum_value(m_encoding_combo, VideoEncoding::H264);
}

VideoQuality
VideoSettingsGroup::quality() const
{
	return combo_enum_value(m_quality_combo, VideoQuality::BALANCED);
}

InterpolationMode
VideoSettingsGroup::interpolation() const
{
	// 处理方式由入口决定：超分处理页恒为关闭；插帧处理页返回所选倍数。
	// 引擎缺失时仍返回所选倍数（入口语义优先）：开始处理前由控制器按
	// video_processing_mode() == INTERPOLATE 校验 RIFE 可用性并给出明确错误，
	// 不会被静默降级成超分。
	if (processing_mode() != VideoProcessingMode::INTERPOLATE)
	{
		return InterpolationMode::OFF;
	}
	const InterpolationMode mode
		= combo_enum_value(m_interpolation_combo, InterpolationMode::X2);
	return (mode == InterpolationMode::X2 || mode == InterpolationMode::X4)
			   ? mode
			   : InterpolationMode::X2;
}

double
VideoSettingsGroup::scene_threshold() const
{
	// 控件值本身就是领域合法值（范围 [0,1]、两位小数）；这里再 clamp 一次
	// 作为防御（程序化写入非法值时不把脏数据传给领域层）。
	return clamp_scene_threshold(m_scene_threshold_spin->value());
}

InterpolationModel
VideoSettingsGroup::interpolation_model() const
{
	const InterpolationModel selected = combo_enum_value(
		m_interpolation_model_combo, InterpolationModel::RIFE_V46);
	// 选中模型不可用（控制器下发）→ 回退默认 v4.6；v4.6 也不可用时保持
	// v4.6（此时引擎不可用逻辑已整体禁用插帧，不会真正下发任务）。
	if (!interpolation_model_unavailable_reason(selected).isEmpty())
	{
		return InterpolationModel::RIFE_V46;
	}
	return selected;
}

void
VideoSettingsGroup::set_controls_visible(bool v_visible)
{
	m_controls_visible = v_visible;
	// 「处理方式」由工作台入口决定：该行恒隐藏（控件与 tr 文案保留，供旧
	// 验收脚本 / 翻译源校验），不再向用户提供超分 / 插帧下拉。
	m_processing_mode_row->setVisible(false);
	m_encoding_row->setVisible(v_visible);
	m_quality_row->setVisible(v_visible);
	m_refresh_btn->setVisible(v_visible);
	m_image_mode_hint->setVisible(!v_visible);

	m_processing_mode_combo->setEnabled(v_visible);
	m_encoding_combo->setEnabled(v_visible);
	m_quality_combo->setEnabled(v_visible);
	refresh_processing_mode_visibility();
}

void
VideoSettingsGroup::set_interpolation_availability(bool v_available,
												   const QString &v_reason)
{
	m_interpolation_available = v_available;
	m_interpolation_reason = v_reason;
	// 处理方式由入口决定，引擎缺失不再回退处理方式下拉值；只更新条目
	// （隐藏下拉的内部状态）与插帧行可用性 / 安装提示。
	rebuild_processing_mode_items(processing_mode());
	refresh_processing_mode_visibility();
	update_tooltips();
}

void
VideoSettingsGroup::set_interpolation_models(
	const QList<EngineCatalogInfo::InterpolationModelInfo> &v_models)
{
	const InterpolationModel previous = interpolation_model();
	m_interpolation_models = v_models;
	// 重建条目（禁用不可用模型 + tooltip 原因），并保留 / 回退当前选择。
	rebuild_interpolation_model_items(previous);
	refresh_processing_mode_visibility();
}

void
VideoSettingsGroup::reset_to_defaults()
{
	select_combo_enum(m_encoding_combo, VideoEncoding::H264);
	select_combo_enum(m_quality_combo, VideoQuality::BALANCED);
	// 「恢复视频默认设置」只复位本卡参数，不切换工作台入口（入口由侧栏
	// 决定）：帧率倍数回到默认 ×2、插帧模型回到默认 v4.6、转场阈值归零。
	{
		const QSignalBlocker blocker(m_processing_mode_combo);
		select_combo_enum(m_processing_mode_combo, processing_mode());
	}
	select_combo_enum(m_interpolation_combo, InterpolationMode::X2);
	rebuild_interpolation_model_items(InterpolationModel::RIFE_V46);
	m_scene_threshold_spin->setValue(0.0);
	refresh_processing_mode_visibility();
}

void
VideoSettingsGroup::on_processing_mode_changed()
{
	refresh_processing_mode_visibility();
	emit processing_mode_changed(processing_mode());
}
bool
VideoSettingsGroup::interpolation_x4_supported() const
{
	// 仅 rife-v4 系模型支持 -n 自定义输出帧数；旧模型只能 ×2（预校验兜底）。
	return interpolation_model_supports_custom_frame_count(interpolation_model());
}

void
VideoSettingsGroup::on_interpolation_model_changed()
{
	// 模型切换可能改变 ×4 可用性：重建倍数条目（内部 QSignalBlocker），
	// 必要时把当前 ×4 回退到 ×2，并刷新提示。
	rebuild_interpolation_items(
		combo_enum_value(m_interpolation_combo, InterpolationMode::X2));
	refresh_interpolation_hint();
	update_tooltips();
}

void
VideoSettingsGroup::refresh_processing_mode_visibility()
{
	const bool interpolate
		= m_controls_visible
		  && processing_mode() == VideoProcessingMode::INTERPOLATE;
	// RIFE 不可用时插帧页优先展示安装 / 路径指引：不再展示一组全禁用控件，
	// 三条插帧行与输出语义提示整体隐藏（编码行仍可用，任务开始前控制器也
	// 会前置校验并给出明确错误）。
	const bool interpolation_controls = interpolate && m_interpolation_available;
	m_interpolation_row->setVisible(interpolation_controls);
	m_interpolation_combo->setEnabled(interpolation_controls);
	// 插帧模型仅在插帧模式展示；模型级不可用只禁用对应条目（见 rebuild）。
	m_interpolation_model_row->setVisible(interpolation_controls);
	m_interpolation_model_combo->setEnabled(interpolation_controls);
	// 转场阈值（场景切换检测）仅在插帧模式展示；图片 / 超分模式隐藏。
	m_scene_threshold_row->setVisible(interpolation_controls);
	m_scene_threshold_spin->setEnabled(interpolation_controls);

	// RIFE 不可用：一句结论 + 短原因 + 「前往设置页」按钮（仅插帧入口；
	// 超分页不涉及插帧，不展示避免噪音）。完整原因（含路径）只放 tooltip。
	const bool show_install_hint = interpolate && !m_interpolation_available;
	m_interpolation_install_hint->setVisible(show_install_hint);
	m_interpolation_install_btn->setVisible(show_install_hint);
	if (show_install_hint)
	{
		const QString short_reason = interpolation_short_reason();
		QString text
			= short_reason.isEmpty()
				  ? VideoSettingsGroup::tr(
						"未检测到 RIFE 插帧引擎，插帧模式不可用。")
				  : VideoSettingsGroup::tr("插帧模式不可用：%1")
						.arg(short_reason);
		text += QStringLiteral("\n")
				+ VideoSettingsGroup::tr(
					"请安装 RIFE 引擎（bin/rife）或前往设置页检查引擎路径。");
		m_interpolation_install_hint->setText(text);
		m_interpolation_install_hint->setToolTip(m_interpolation_reason);
		m_interpolation_install_hint->set_error(true);
	}

	refresh_interpolation_hint();
}

QString
VideoSettingsGroup::interpolation_short_reason() const
{
	if (m_interpolation_reason.isEmpty())
	{
		return QString();
	}
	// EngineCatalog 的原因形如「RIFE 模型目录缺失（RIFE v4.6（通用））：C:\…」。
	// 界面只保留结论，路径等细节留在 tooltip，避免整段红色路径墙。
	QString text = m_interpolation_reason.section(QLatin1Char('\n'), 0, 0)
					   .trimmed();
	int cut = text.indexOf(QStringLiteral("："));
	if (cut < 0)
	{
		cut = text.indexOf(QStringLiteral(": "));
	}
	if (cut > 0)
	{
		text = text.left(cut);
	}
	if (text.size() > 60)
	{
		text = text.left(57) + QStringLiteral("…");
	}
	return text;
}

void
VideoSettingsGroup::refresh_interpolation_hint()
{
	if (m_interpolation_hint == nullptr)
	{
		return;
	}
	// 图片 / 超分模式：插帧行整体隐藏，提示也不显示（由图片模式提示说明）；
	// RIFE 不可用时由安装指引替代输出语义提示。
	const bool interpolate
		= m_controls_visible
		  && processing_mode() == VideoProcessingMode::INTERPOLATE;
	const bool visible = interpolate && m_interpolation_available;
	m_interpolation_hint->setVisible(visible);
	if (!visible)
	{
		m_interpolation_hint->clear();
		return;
	}
	const int multiplier = interpolation_multiplier(interpolation());
	// 卡片提示收敛为「参数语义 + 转场语义」两行；推荐区间写在 hint 内，
	// 完整说明（含旧模型限制 / 两步处理指引）保留为 tooltip。
	m_interpolation_hint->setText(
		VideoSettingsGroup::tr("输出帧率 = 原帧率 ×%1，分辨率不变。")
			.arg(multiplier)
		+ QStringLiteral("\n")
		+ VideoSettingsGroup::tr(
			"0 = 关闭，推荐 0.20～0.35；场景切换处保持前一帧，不生成插值帧。"));
	if (!interpolation_x4_supported())
	{
		m_interpolation_hint->setText(m_interpolation_hint->text()
									  + QStringLiteral("\n")
									  + VideoSettingsGroup::tr(
										  "当前模型仅支持 ×2。"));
	}
	// tooltip 保留完整说明（旧长文案同时作为翻译源保留，不删除 tr 字符串）。
	QString detail
		= VideoSettingsGroup::tr(
			  "输出帧率 = 原帧率 ×%1，分辨率不变；插帧模式不做超分。\n"
			  "转场阈值 > 0 时，场景切换处不生成插值帧（用前一原始帧替代），"
			  "帧数 / 帧率 / 时长不变。")
			  .arg(multiplier);
	if (!interpolation_x4_supported())
	{
		detail += QStringLiteral("\n")
				  + VideoSettingsGroup::tr(
					  "当前插帧模型不支持自定义输出帧数，仅支持帧率 ×2。");
	}
	detail += QStringLiteral("\n")
			  + VideoSettingsGroup::tr(
				  "插帧模式不做超分；如需更高分辨率，请先使用超分处理，"
				  "再处理插帧。");
	m_interpolation_hint->setToolTip(detail);
	m_interpolation_hint->set_error(false);
}

void
VideoSettingsGroup::rebuild_processing_mode_items(VideoProcessingMode v_select)
{
	const QSignalBlocker blocker(m_processing_mode_combo);
	m_processing_mode_combo->clear();
	// 枚举顺序即 UI 顺序：超分（默认）/ 插帧
	m_processing_mode_combo->addItem(
		processing_mode_display_name(VideoProcessingMode::UPSCALE),
		static_cast<int>(VideoProcessingMode::UPSCALE));
	m_processing_mode_combo->addItem(
		processing_mode_display_name(VideoProcessingMode::INTERPOLATE),
		static_cast<int>(VideoProcessingMode::INTERPOLATE));
	if (!m_interpolation_available)
	{
		// RIFE 缺失：保留「插帧」条目（说明能力存在）但不可选；条目不展示，
		// 仅作为内部状态载体 / 旧验收脚本兼容。
		disable_combo_item(m_processing_mode_combo, 1);
	}
	// 隐藏下拉与入口决定的值保持一致；入口不会被下拉的可用性改变。
	select_combo_enum(m_processing_mode_combo, v_select);
	if (m_processing_mode_combo->currentIndex() < 0)
	{
		m_processing_mode_combo->setCurrentIndex(0);
	}
}

void
VideoSettingsGroup::rebuild_encoding_items(VideoEncoding v_select)
{
	const QSignalBlocker blocker(m_encoding_combo);
	m_encoding_combo->clear();
	const VideoEncoding encodings[]
		= { VideoEncoding::H264, VideoEncoding::H265, VideoEncoding::VP9,
			VideoEncoding::AV1 };
	for (const VideoEncoding encoding : encodings)
	{
		// 编码名是技术标识（H.264 / H.265 / VP9 / AV1），不翻译
		m_encoding_combo->addItem(video_encoding_to_string(encoding),
								  static_cast<int>(encoding));
	}
	select_combo_enum(m_encoding_combo, v_select);
	if (m_encoding_combo->currentIndex() < 0)
	{
		m_encoding_combo->setCurrentIndex(0);
	}
}

void
VideoSettingsGroup::rebuild_quality_items(VideoQuality v_select)
{
	const QSignalBlocker blocker(m_quality_combo);
	m_quality_combo->clear();
	const VideoQuality qualities[]
		= { VideoQuality::FAST, VideoQuality::BALANCED, VideoQuality::QUALITY };
	for (const VideoQuality quality : qualities)
	{
		m_quality_combo->addItem(video_quality_to_string(quality),
								 static_cast<int>(quality));
	}
	select_combo_enum(m_quality_combo, v_select);
	if (m_quality_combo->currentIndex() < 0)
	{
		m_quality_combo->setCurrentIndex(0);
	}
}

void
VideoSettingsGroup::rebuild_interpolation_items(InterpolationMode v_select)
{
	const QSignalBlocker blocker(m_interpolation_combo);
	m_interpolation_combo->clear();
	// 插帧设置只提供帧率倍数（×2 / ×4；插帧的「关闭」由处理方式表达）。
	// 旧 RIFE 模型（anime / HD / UHD）不支持 -n，引擎只能默认 ×2：禁用 ×4
	// 条目并写 tooltip 原因，避免运行到引擎才失败。
	const bool x4_supported = interpolation_x4_supported();
	const InterpolationMode modes[]
		= { InterpolationMode::X2, InterpolationMode::X4 };
	for (const InterpolationMode mode : modes)
	{
		m_interpolation_combo->addItem(interpolation_mode_to_string(mode),
									   static_cast<int>(mode));
		if (mode == InterpolationMode::X4 && !x4_supported)
		{
			const int index = m_interpolation_combo->count() - 1;
			disable_combo_item(m_interpolation_combo, index);
			m_interpolation_combo->setItemData(
				index,
				VideoSettingsGroup::tr(
					"当前插帧模型不支持自定义输出帧数，仅支持帧率 ×2；"
					"请改用 ×2 或选择 RIFE v4.6"),
				Qt::ToolTipRole);
		}
	}
	const bool requested_valid
		= (v_select == InterpolationMode::X2
		   || (v_select == InterpolationMode::X4 && x4_supported));
	select_combo_enum(m_interpolation_combo,
					  requested_valid ? v_select : InterpolationMode::X2);
	if (m_interpolation_combo->currentIndex() < 0)
	{
		m_interpolation_combo->setCurrentIndex(0);
	}
}

void
VideoSettingsGroup::rebuild_interpolation_model_items(
	InterpolationModel v_select)
{
	const QSignalBlocker blocker(m_interpolation_model_combo);
	m_interpolation_model_combo->clear();
	// 枚举顺序即 UI 顺序（默认模型 v4.6 置顶）：条目 userData 承载枚举，
	// 展示名来自 domain 描述表（tr），不可用条目禁用并写缺失原因 tooltip。
	for (const InterpolationModel model : all_interpolation_models())
	{
		const InterpolationModelDescriptor descriptor
			= interpolation_model_descriptor(model);
		m_interpolation_model_combo->addItem(descriptor.m_display_name,
											 static_cast<int>(model));
		const QString reason = interpolation_model_unavailable_reason(model);
		if (!reason.isEmpty())
		{
			const int index = m_interpolation_model_combo->count() - 1;
			disable_combo_item(m_interpolation_model_combo, index);
			m_interpolation_model_combo->setItemData(index, reason,
													 Qt::ToolTipRole);
		}
	}

	// 选择与回退：请求值可用 → 保留；否则回退默认 v4.6；v4.6 也不可用时
	// 选第一个可用条目；全部不可用则保持 v4.6（引擎不可用逻辑会整体禁用）。
	InterpolationModel target = v_select;
	if (!interpolation_model_unavailable_reason(target).isEmpty())
	{
		target = InterpolationModel::RIFE_V46;
	}
	if (!interpolation_model_unavailable_reason(target).isEmpty())
	{
		for (const InterpolationModel model : all_interpolation_models())
		{
			if (interpolation_model_unavailable_reason(model).isEmpty())
			{
				target = model;
				break;
			}
		}
	}
	select_combo_enum(m_interpolation_model_combo, target);
	if (m_interpolation_model_combo->currentIndex() < 0)
	{
		m_interpolation_model_combo->setCurrentIndex(0);
	}

	// 可用性回退可能改变当前所选模型：×4 可用性需重新同步（禁用 / 回退）。
	rebuild_interpolation_items(
		combo_enum_value(m_interpolation_combo, InterpolationMode::X2));
}

QString
VideoSettingsGroup::interpolation_model_unavailable_reason(
	InterpolationModel v_model) const
{
	for (const EngineCatalogInfo::InterpolationModelInfo &info :
		 m_interpolation_models)
	{
		if (info.m_model == v_model)
		{
			if (info.m_available)
			{
				return QString();
			}
			return info.m_reason.isEmpty()
					   ? VideoSettingsGroup::tr("该插帧模型不可用")
					   : info.m_reason;
		}
	}
	// 控制器尚未下发探测结果：按可用处理（启动瞬间不误禁用条目）。
	return QString();
}

void
VideoSettingsGroup::update_tooltips()
{
	m_processing_mode_combo->setToolTip(VideoSettingsGroup::tr(
		"处理方式：超分（提升分辨率）或插帧（提升帧率），两者互斥，"
		"一次任务只做其中一种。\n"
		"插帧需要 RIFE 插帧引擎（bin/rife/rife-ncnn-vulkan.exe）。"));
	m_encoding_combo->setToolTip(VideoSettingsGroup::tr(
		"视频编码格式：H.264 / H.265 / VP9 / AV1，影响输出体积与播放兼容性"));
	// 质量档位实际映射到 CRF + 编码 preset（见 domain VideoEncodeParams），
	// 用 CRF 说明与「快速/均衡/质量」选项一致；旧的 preset 列表
	// （ultrafast..veryslow）与 UI 选项不对应。
	m_quality_combo->setToolTip(ToolTips::crf_value());
	m_interpolation_combo->setToolTip(VideoSettingsGroup::tr(
		"插帧设置：帧率 ×2 / 帧率 ×4。\n"
		"输出帧率 = 原帧率 × 倍数，分辨率不变，不做超分。"));
	m_interpolation_model_combo->setToolTip(VideoSettingsGroup::tr(
		"插帧模型：通用（v4.6）/ 动漫（anime）/ 高清（HD）/ 超高清（UHD）。\n"
		"不可用条目已禁用，悬停可查看缺失的模型文件。"));
	m_scene_threshold_spin->setToolTip(VideoSettingsGroup::tr(
		"转场阈值（场景切换检测）：0.00 = 关闭（默认）。\n"
		"推荐 0.20～0.35（≈ video2x scene-thresh 20%～35%）；值越大命中越少。\n"
		"相邻帧差异超过阈值的切换处不生成插值帧（用前一原始帧替代），"
		"避免鬼影 / 混合帧；帧数 / 帧率 / 时长不变。"));
}

void
VideoSettingsGroup::update_label_widths()
{
	int width = LabeledWidget::default_label_width();
	const LabeledWidget *rows[] = { m_processing_mode_row,
									m_encoding_row,
									m_quality_row,
									m_interpolation_row,
									m_interpolation_model_row,
									m_scene_threshold_row };
	for (const LabeledWidget *row : rows)
	{
		if (row != nullptr && row->label() != nullptr)
		{
			width = qMax(width, row->measure_label_width(row->label()->text()));
		}
	}
	for (LabeledWidget *row :
		 { m_processing_mode_row, m_encoding_row, m_quality_row,
		   m_interpolation_row, m_interpolation_model_row,
		   m_scene_threshold_row })
	{
		if (row != nullptr)
		{
			row->set_label_width(width);
		}
	}
}

void
VideoSettingsGroup::retranslate_ui()
{
	set_title(VideoSettingsGroup::tr("视频设置"));
	m_processing_mode_row->set_label(VideoSettingsGroup::tr("处理方式"));
	m_encoding_row->set_label(VideoSettingsGroup::tr("编码格式"));
	m_quality_row->set_label(VideoSettingsGroup::tr("编码质量"));
	m_interpolation_row->set_label(VideoSettingsGroup::tr("帧率倍数"));
	m_interpolation_model_row->set_label(VideoSettingsGroup::tr("插帧模型"));
	m_scene_threshold_row->set_label(VideoSettingsGroup::tr("转场阈值"));
	m_image_mode_hint->setText(
		VideoSettingsGroup::tr("切换到视频处理后可设置编码与质量"));
	m_refresh_btn->setToolTip(VideoSettingsGroup::tr("恢复本卡默认"));
	m_interpolation_install_btn->setText(
		VideoSettingsGroup::tr("前往设置页"));

	// 先记住当前选择，再重建条目文本，最后按 data 恢复
	const VideoProcessingMode processing_mode_value = processing_mode();
	const VideoEncoding encoding
		= combo_enum_value(m_encoding_combo, VideoEncoding::H264);
	const VideoQuality quality
		= combo_enum_value(m_quality_combo, VideoQuality::BALANCED);
	const InterpolationMode interpolation_mode
		= combo_enum_value(m_interpolation_combo, InterpolationMode::X2);
	const InterpolationModel interpolation_model_value = interpolation_model();
	rebuild_processing_mode_items(processing_mode_value);
	rebuild_encoding_items(encoding);
	rebuild_quality_items(quality);
	rebuild_interpolation_items(interpolation_mode);
	// 重建模型条目：展示名来自 domain 描述表（tr），语言切换后需刷新文本；
	// 不可用状态 / tooltip 原因来自控制器下发的列表，rebuild 内保留。
	rebuild_interpolation_model_items(interpolation_model_value);

	// 处理方式由入口决定，重建下拉条目不会改变它（无需再通知主窗口）。

	// 保持外部设定的可见性 / 可用性（retranslate 只改文案）
	set_controls_visible(m_controls_visible);
	update_tooltips();
	update_label_widths();
}

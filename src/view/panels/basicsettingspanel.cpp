#include "basicsettingspanel.h"

#include "hint_label.h"
#include "labeledwidget.h"
#include "tooltips.h"

#include <QComboBox>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QVBoxLayout>

namespace
{
// 卡内边距（紧凑密度）
const int K_CARD_PADDING = 12;
// 控件高度（ui-spec 1.6：常规 32）
const int K_CONTROL_HEIGHT = 32;
// 下拉框宽度：右栏约 300 宽，标签列 + 间距后仍有富余。
// 模型名最长的是 "realesrgan-x4plus-anime"（13px 下约 150px），加上左侧
// padding 8、边框 2 与 Qt 为箭头预留的 24px，190 可完整显示；最小窗口
// （1000 宽）下右栏控件可用宽度约 194，190 不会撑坏布局。
// 英文条目（Real photo / Anime image / 4×）均短于中文场景，宽度无需调整。
const int K_IMAGE_TYPE_WIDTH = 128;
const int K_MODEL_WIDTH = 190;
const int K_SCALE_WIDTH = 72;

// 组合框枚举值读取 / 选中（userData 承载枚举，不依赖显示文本）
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

// 禁用下拉条目（引擎分组标题只做视觉分组，不可被选中）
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

// 模型显示名用描述表的引擎模型名（技术标识，不翻译）。
// 不用 model_type_to_string()：该函数对新增枚举仍是旧回退值，
// 而 ModelDescriptor::m_engine_model 与引擎 -n 参数天然一致。
QString
model_display_name(ModelType v_model_type)
{
	return model_descriptor(v_model_type).m_engine_model;
}

QString
model_tooltip(ModelType v_model_type)
{
	switch (v_model_type)
	{
		case ModelType::REAL_ESRGAN_X4PLUS:
			return ToolTips::model_real_esrga_nx4plus();
		case ModelType::REAL_ESRGAN_X4PLUS_ANIME:
			return ToolTips::model_real_esrga_nx4plus_anime();
		case ModelType::REAL_ESR_ANIMEVIDEOV3:
			return ToolTips::model_real_esr_anime_video_v3();
		case ModelType::REALCUGAN_SE:
			return BasicSettingsPanel::tr(
				"Real-CUGAN（SE 版）：动漫向超分，支持 2/3/4 倍与降噪参数。");
		case ModelType::REALCUGAN_PRO:
			return BasicSettingsPanel::tr(
				"Real-CUGAN（Pro 版）：高质量动漫向超分，支持 2/3 倍与降噪参数。");
		case ModelType::WAIFU2X_CUNET:
			return BasicSettingsPanel::tr(
				"waifu2x（cunet）：动漫图像降噪与 2 倍超分。");
		case ModelType::REALSR_X4:
			return BasicSettingsPanel::tr(
				"RealSR（DF2K）：真实图片 4 倍超分，无降噪参数。");
	}
	return ToolTips::model_real_esrga_nx4plus();
}

// 放大倍数（2/3/4）<-> ScaleFactor：描述表当前只暴露这三档
ScaleFactor
scale_factor_for(int v_scale)
{
	switch (v_scale)
	{
		case 2:
			return ScaleFactor::SCALE2X;
		case 3:
			return ScaleFactor::SCALE3X;
		default:
			return ScaleFactor::SCALE4X;
	}
}

int
scale_value(ScaleFactor v_factor)
{
	switch (v_factor)
	{
		case ScaleFactor::SCALE2X:
			return 2;
		case ScaleFactor::SCALE3X:
			return 3;
		case ScaleFactor::SCALE4X:
			return 4;
	}
	return 4;
}
} // namespace

BasicSettingsPanel::BasicSettingsPanel(QWidget *v_parent)
	: CardWidget(BasicSettingsPanel::tr("基本设置"), v_parent),
	  m_image_type_row(nullptr), m_model_row(nullptr), m_scale_row(nullptr),
	  m_video_hint(nullptr), m_engine_hint(nullptr),
	  m_interpolation_hint(nullptr), m_image_type_combo(new QComboBox(this)),
	  m_model_combo(new QComboBox(this)), m_scale_combo(new QComboBox(this))
{
	setProperty("panelName", QStringLiteral("basicSettings"));
	set_padding(K_CARD_PADDING);
	body_layout()->setSpacing(8);

	// —— 图片类型 ——
	rebuild_image_type_items();
	m_image_type_combo->setObjectName(QStringLiteral("basicImageTypeCombo"));
	m_image_type_combo->setFixedWidth(K_IMAGE_TYPE_WIDTH);
	m_image_type_combo->setFixedHeight(K_CONTROL_HEIGHT);
	m_image_type_row = new LabeledWidget(BasicSettingsPanel::tr("图片类型"),
										 m_image_type_combo, this);
	body_layout()->addWidget(m_image_type_row);

	// —— 模型（按引擎分组）——
	m_model_combo->setObjectName(QStringLiteral("basicModelCombo"));
	m_model_combo->setFixedWidth(K_MODEL_WIDTH);
	m_model_combo->setFixedHeight(K_CONTROL_HEIGHT);
	m_model_row = new LabeledWidget(BasicSettingsPanel::tr("模型"),
									m_model_combo, this);
	body_layout()->addWidget(m_model_row);

	// —— 引擎缺失提示（仅部分引擎未安装时显示）——
	m_engine_hint = new HintLabel(QString(), this);
	m_engine_hint->setWordWrap(true);
	m_engine_hint->hide();
	body_layout()->addWidget(m_engine_hint);

	// —— 放大倍数（按模型支持倍数过滤）——
	m_scale_combo->setObjectName(QStringLiteral("basicScaleCombo"));
	m_scale_combo->setFixedWidth(K_SCALE_WIDTH);
	m_scale_combo->setFixedHeight(K_CONTROL_HEIGHT);
	m_scale_row = new LabeledWidget(BasicSettingsPanel::tr("放大倍数"),
									m_scale_combo, this);
	body_layout()->addWidget(m_scale_row);

	// —— 插帧模式提示（仅视频 + 插帧模式显示；此时模型 / 放大倍数不参与）——
	m_interpolation_hint = new HintLabel(
		BasicSettingsPanel::tr("插帧模式不做超分，分辨率不变；"
							   "模型与放大倍数仅在超分模式使用。"),
		this);
	m_interpolation_hint->setWordWrap(true);
	m_interpolation_hint->hide();
	body_layout()->addWidget(m_interpolation_hint);

	// —— 视频模式推荐提示（仅视频模式显示）——
	m_video_hint = new HintLabel(
		BasicSettingsPanel::tr(
			"视频推荐模型：realesr-animevideov3（2x/3x 更快）。"),
		this);
	m_video_hint->setWordWrap(true);
	m_video_hint->hide();
	body_layout()->addWidget(m_video_hint);

	connect(m_image_type_combo,
			QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			&BasicSettingsPanel::on_image_type_changed);
	connect(m_model_combo, QOverload<int>::of(&QComboBox::currentIndexChanged),
			this, &BasicSettingsPanel::on_model_changed);

	update_label_widths();
	refresh_video_hint();
	refresh_processing_mode_visibility();

	// 初始填充：与旧版 setupUI 相同的初始化顺序
	on_image_type_changed();
}

BasicSettings
BasicSettingsPanel::collect() const
{
	BasicSettings settings;
	settings.m_image_type
		= combo_enum_value(m_image_type_combo, ImageType::REAL_IMAGE);
	const ModelType fallback_model = preferred_model(settings.m_image_type);
	settings.m_model_type = combo_enum_value(m_model_combo, fallback_model);
	settings.m_scale_factor = combo_enum_value(
		m_scale_combo,
		scale_factor_for(
			model_descriptor(settings.m_model_type).m_default_scale));
	return settings;
}

void
BasicSettingsPanel::set_media_kind(MediaKind v_kind)
{
	if (m_media_kind == v_kind)
	{
		return;
	}
	m_media_kind = v_kind;
	const bool video_mode = (v_kind == MediaKind::VIDEO);
	m_image_type_row->setVisible(!video_mode);

	// 当前选择尽量保留；模型不在新模式列表中时由 rebuild 回退到推荐项
	const ImageType image_type
		= combo_enum_value(m_image_type_combo, ImageType::REAL_IMAGE);
	const ModelType model_type
		= combo_enum_value(m_model_combo, preferred_model(image_type));
	const ScaleFactor scale_factor = combo_enum_value(
		m_scale_combo,
		scale_factor_for(model_descriptor(model_type).m_default_scale));
	rebuild_model_items(image_type, model_type);
	// 模型可能因模式切换被回退，缩放候选按回退后的模型重建
	const ModelType effective_model
		= combo_enum_value(m_model_combo, preferred_model(image_type));
	rebuild_scale_items(effective_model, scale_factor);
	update_tooltips();
	update_label_widths();
	refresh_video_hint();
	refresh_processing_mode_visibility();
}

void
BasicSettingsPanel::set_processing_mode(VideoProcessingMode v_mode)
{
	if (m_processing_mode == v_mode)
	{
		return;
	}
	m_processing_mode = v_mode;
	refresh_processing_mode_visibility();
}

void
BasicSettingsPanel::set_engine_catalog(const EngineCatalogInfo &v_catalog)
{
	m_available_models = v_catalog.m_available_models;
	m_model_scales = v_catalog.m_model_scales;
	m_unavailable_engine_reasons = v_catalog.m_unavailable_engine_reasons;
	m_catalog_known = true;

	// 保留当前选择；所选模型不可用时回退到推荐项，并同步缩放候选
	const ImageType image_type
		= combo_enum_value(m_image_type_combo, ImageType::REAL_IMAGE);
	const ModelType model_type
		= combo_enum_value(m_model_combo, preferred_model(image_type));
	const ModelType effective_model = preferred_model(image_type);
	const ScaleFactor scale_factor = combo_enum_value(
		m_scale_combo,
		scale_factor_for(model_descriptor(model_type).m_default_scale));

	rebuild_model_items(image_type, model_type);
	const ModelType current_model
		= combo_enum_value(m_model_combo, effective_model);
	rebuild_scale_items(current_model, scale_factor);
	update_tooltips();
	update_label_widths();
	refresh_video_hint();
	refresh_processing_mode_visibility();
}

void
BasicSettingsPanel::apply(const BasicSettings &v_settings)
{
	// 一次性重建三列并恢复目标选择；期间屏蔽联动信号，避免中间态重建
	const QSignalBlocker image_type_blocker(m_image_type_combo);
	const QSignalBlocker model_blocker(m_model_combo);
	const QSignalBlocker scale_blocker(m_scale_combo);

	select_combo_enum(m_image_type_combo, v_settings.m_image_type);
	rebuild_model_items(v_settings.m_image_type, v_settings.m_model_type);
	// 保存的模型可能已不可用（引擎被卸载）：缩放按回退后的实际模型收敛
	const ModelType effective_model = combo_enum_value(
		m_model_combo, preferred_model(v_settings.m_image_type));
	rebuild_scale_items(effective_model, v_settings.m_scale_factor);
	update_tooltips();
	refresh_video_hint();
	refresh_processing_mode_visibility();
}

void
BasicSettingsPanel::reset_to_defaults()
{
	{
		const QSignalBlocker blocker(m_image_type_combo);
		select_combo_enum(m_image_type_combo, ImageType::REAL_IMAGE);
	}
	on_image_type_changed();
}

void
BasicSettingsPanel::on_image_type_changed()
{
	const ImageType image_type
		= combo_enum_value(m_image_type_combo, ImageType::REAL_IMAGE);
	const ModelType model_type = preferred_model(image_type);
	rebuild_model_items(image_type, model_type);
	rebuild_scale_items(
		model_type,
		scale_factor_for(model_descriptor(model_type).m_default_scale));
	update_tooltips();
	refresh_video_hint();
}

void
BasicSettingsPanel::on_model_changed()
{
	// 引擎分组标题不可选：键盘 / 程序化落到标题项时跳到相邻的模型项
	if (!m_model_combo->currentData().isValid())
	{
		int index = m_model_combo->currentIndex();
		int target = -1;
		for (int i = index + 1; i < m_model_combo->count(); ++i)
		{
			if (m_model_combo->itemData(i).isValid())
			{
				target = i;
				break;
			}
		}
		for (int i = index - 1; i >= 0 && target < 0; --i)
		{
			if (m_model_combo->itemData(i).isValid())
			{
				target = i;
				break;
			}
		}
		if (target >= 0)
		{
			const QSignalBlocker blocker(m_model_combo);
			m_model_combo->setCurrentIndex(target);
		}
	}

	const ModelType model_type
		= combo_enum_value(m_model_combo, ModelType::REAL_ESRGAN_X4PLUS);
	// 切换模型时保持当前倍数；新模型不支持时回退到其默认倍数
	const ScaleFactor current_factor = combo_enum_value(
		m_scale_combo,
		scale_factor_for(model_descriptor(model_type).m_default_scale));
	const int current_scale = scale_value(current_factor);
	const int target_scale = model_supports_scale(model_type, current_scale)
								 ? current_scale
								 : model_descriptor(model_type).m_default_scale;
	rebuild_scale_items(model_type, scale_factor_for(target_scale));
	update_tooltips();
	refresh_video_hint();
}

void
BasicSettingsPanel::refresh_video_hint()
{
	if (m_video_hint == nullptr)
	{
		return;
	}
	const QList<ModelType> models
		= m_catalog_known ? m_available_models : all_model_types();
	// 推荐项（realesr-animevideov3）在缺失引擎时不应继续推荐
	const bool recommend_available
		= models.contains(ModelType::REAL_ESR_ANIMEVIDEOV3);
	const ModelType model_type = combo_enum_value(
		m_model_combo, preferred_model(ImageType::REAL_IMAGE));
	const bool image_model
		= (m_media_kind == MediaKind::VIDEO && recommend_available
		   && model_type != ModelType::REAL_ESR_ANIMEVIDEOV3);
	if (image_model)
	{
		m_video_hint->setText(BasicSettingsPanel::tr(
			"当前是图片模型，视频会逐帧处理，速度明显更慢；"
			"推荐 realesr-animevideov3。"));
	}
	else if (recommend_available)
	{
		m_video_hint->setText(BasicSettingsPanel::tr(
			"视频推荐模型：realesr-animevideov3（2x/3x 更快）。"));
	}
	else
	{
		// 视频推荐模型所在引擎未安装：只提示逐帧处理的性能代价
		m_video_hint->setText(BasicSettingsPanel::tr(
			"视频会逐帧超分，速度明显更慢，建议先测试短片段。"));
	}
	m_video_hint->set_error(image_model);
}

void
BasicSettingsPanel::refresh_engine_hint()
{
	if (m_engine_hint == nullptr)
	{
		return;
	}
	// 插帧模式不做超分：超分引擎缺失提示与本模式无关，避免误导用户
	if (m_media_kind == MediaKind::VIDEO
		&& m_processing_mode == VideoProcessingMode::INTERPOLATE)
	{
		m_engine_hint->hide();
		return;
	}
	if (!m_catalog_known)
	{
		m_engine_hint->hide();
		return;
	}
	// 逐条列出引擎族不可用原因（引擎未安装 / 模型或权重缺失，含具体路径），
	// 便于用户按提示补装引擎或补齐模型文件。
	QStringList reason_lines;
	for (const EngineCatalogInfo::EngineReason &reason :
		 m_unavailable_engine_reasons)
	{
		if (reason.m_reason.isEmpty())
		{
			continue;
		}
		reason_lines.append(BasicSettingsPanel::tr("%1 不可用：%2")
								.arg(engine_family_to_string(reason.m_family),
									 reason.m_reason));
	}
	if (m_available_models.isEmpty())
	{
		// 一个可用模型都没有：通常是 bin 目录缺失 / 引擎未安装
		QString text = BasicSettingsPanel::tr(
			"未检测到可用的超分引擎，请检查 bin 目录或引擎安装。");
		if (!reason_lines.isEmpty())
		{
			text += QStringLiteral("\n")
					+ reason_lines.join(QStringLiteral("\n"));
		}
		m_engine_hint->setText(text);
		m_engine_hint->set_error(true);
		m_engine_hint->show();
		return;
	}
	if (reason_lines.isEmpty())
	{
		m_engine_hint->hide();
		return;
	}
	m_engine_hint->setText(
		BasicSettingsPanel::tr("部分引擎不可用（只显示权重齐全的模型）：")
		+ QStringLiteral("\n") + reason_lines.join(QStringLiteral("\n")));
	m_engine_hint->set_error(false);
	m_engine_hint->show();
}

void
BasicSettingsPanel::refresh_processing_mode_visibility()
{
	// 插帧模式：模型 / 放大倍数不参与处理（插帧为原分辨率、只提升帧率），
	// 隐藏并禁用这两行；超分模式下恢复（图片模式不受影响）。
	const bool interpolate
		= (m_media_kind == MediaKind::VIDEO
		   && m_processing_mode == VideoProcessingMode::INTERPOLATE);
	m_model_row->setVisible(!interpolate);
	m_scale_row->setVisible(!interpolate);
	m_model_combo->setEnabled(!interpolate);
	m_scale_combo->setEnabled(!interpolate);
	m_interpolation_hint->setVisible(interpolate);
	m_video_hint->setVisible(m_media_kind == MediaKind::VIDEO && !interpolate);
	// 引擎缺失提示的可见性依赖处理方式（插帧模式下隐藏）
	refresh_engine_hint();
}

QList<ModelType>
BasicSettingsPanel::visible_models(ImageType v_image_type) const
{
	QList<ModelType> result;
	for (const EngineFamily family : all_engine_families())
	{
		result.append(visible_models_for_engine(family, v_image_type));
	}
	return result;
}

QList<ModelType>
BasicSettingsPanel::visible_models_for_engine(EngineFamily v_engine,
											  ImageType v_image_type) const
{
	// 可用性未知（控制器尚未探测）时展示全部模型：保证窗口构造阶段下拉有
	// 内容，探测结果在同一事件循环首拍前下发覆盖。
	const QList<ModelType> candidates
		= m_catalog_known ? m_available_models : all_model_types();
	QList<ModelType> result;
	for (const ModelType model : model_types_for_engine(v_engine))
	{
		if (candidates.contains(model))
		{
			result.append(model);
		}
	}
	// 推荐项排到 Real-ESRGAN 分组第一（仍是同一分组，不破坏分组语义）：
	// 视频模式推荐 realesr-animevideov3，动漫图片推荐 x4plus-anime，
	// 真实图片推荐 x4plus；其余引擎分组保持模型表顺序。
	ModelType preferred = ModelType::REAL_ESRGAN_X4PLUS;
	if (m_media_kind == MediaKind::VIDEO)
	{
		preferred = ModelType::REAL_ESR_ANIMEVIDEOV3;
	}
	else if (v_image_type == ImageType::ANIME_IMAGE)
	{
		preferred = ModelType::REAL_ESRGAN_X4PLUS_ANIME;
	}
	if (v_engine == EngineFamily::REAL_ESRGAN && result.contains(preferred))
	{
		result.removeAll(preferred);
		result.prepend(preferred);
	}
	return result;
}

QList<int>
BasicSettingsPanel::available_scales(ModelType v_model_type) const
{
	const ModelDescriptor &descriptor = model_descriptor(v_model_type);
	if (!m_catalog_known)
	{
		// 可用性未知：按模型表展示（与改造前行为一致）
		return descriptor.m_supported_scales;
	}
	for (const EngineCatalogInfo::ModelScaleInfo &info : m_model_scales)
	{
		if (info.m_model != v_model_type)
		{
			continue;
		}
		// 保持描述表顺序，只保留权重文件齐全的倍数（缺失某些倍数权重的
		// 模型不展示对应选项，避免选中后才在引擎侧失败）
		QList<int> result;
		for (const int scale : descriptor.m_supported_scales)
		{
			if (info.m_scales.contains(scale))
			{
				result.append(scale);
			}
		}
		return result.isEmpty() ? QList<int>{ descriptor.m_default_scale }
								: result;
	}
	return descriptor.m_supported_scales;
}

ModelType
BasicSettingsPanel::preferred_model(ImageType v_image_type) const
{
	const QList<ModelType> models = visible_models(v_image_type);
	ModelType preferred = ModelType::REAL_ESRGAN_X4PLUS;
	if (m_media_kind == MediaKind::VIDEO)
	{
		preferred = ModelType::REAL_ESR_ANIMEVIDEOV3;
	}
	else if (v_image_type == ImageType::ANIME_IMAGE)
	{
		preferred = ModelType::REAL_ESRGAN_X4PLUS_ANIME;
	}
	if (models.contains(preferred))
	{
		return preferred;
	}
	if (!models.isEmpty())
	{
		return models.first();
	}
	// 无可用模型：返回语义默认值（collect 仍给出合法枚举，开始处理前由
	// 控制器校验引擎缺失并提示）
	return preferred;
}

int
BasicSettingsPanel::first_model_index() const
{
	for (int i = 0; i < m_model_combo->count(); ++i)
	{
		if (m_model_combo->itemData(i).isValid())
		{
			return i;
		}
	}
	return -1;
}

void
BasicSettingsPanel::rebuild_image_type_items()
{
	const QSignalBlocker blocker(m_image_type_combo);
	m_image_type_combo->clear();
	const auto add_item = [this](ImageType v_type, const QString &v_tooltip)
	{
		m_image_type_combo->addItem(image_type_to_string(v_type),
									static_cast<int>(v_type));
		m_image_type_combo->setItemData(m_image_type_combo->count() - 1,
										v_tooltip, Qt::ToolTipRole);
	};
	add_item(ImageType::REAL_IMAGE, ToolTips::image_type_real());
	add_item(ImageType::ANIME_IMAGE, ToolTips::image_type_anime());
}

void
BasicSettingsPanel::rebuild_model_items(ImageType v_image_type,
										ModelType v_select)
{
	const QSignalBlocker blocker(m_model_combo);
	m_model_combo->clear();
	for (const EngineFamily family : all_engine_families())
	{
		const QList<ModelType> family_models
			= visible_models_for_engine(family, v_image_type);
		if (family_models.isEmpty())
		{
			continue;
		}
		// 引擎分组标题：不可选条目，只承担视觉分组
		m_model_combo->addItem(
			QStringLiteral("— %1 —").arg(engine_family_to_string(family)));
		disable_combo_item(m_model_combo, m_model_combo->count() - 1);
		for (const ModelType model : family_models)
		{
			m_model_combo->addItem(model_display_name(model),
								   static_cast<int>(model));
			m_model_combo->setItemData(m_model_combo->count() - 1,
									   model_tooltip(model), Qt::ToolTipRole);
		}
	}
	// 选中目标：调用方指定值 → 推荐模型 → 第一个模型项（跳过分组标题）
	int target = m_model_combo->findData(static_cast<int>(v_select));
	if (target < 0)
	{
		target = m_model_combo->findData(
			static_cast<int>(preferred_model(v_image_type)));
	}
	if (target < 0)
	{
		target = first_model_index();
	}
	if (target >= 0)
	{
		m_model_combo->setCurrentIndex(target);
	}
}

void
BasicSettingsPanel::rebuild_scale_items(ModelType v_model_type,
										ScaleFactor v_select)
{
	const QSignalBlocker blocker(m_scale_combo);
	m_scale_combo->clear();
	const ModelDescriptor &descriptor = model_descriptor(v_model_type);
	const auto add_item = [this](ScaleFactor v_factor)
	{
		m_scale_combo->addItem(scale_factor_to_string(v_factor),
							   static_cast<int>(v_factor));
	};
	for (const int scale : available_scales(v_model_type))
	{
		const ScaleFactor factor = scale_factor_for(scale);
		// 只展示 ScaleFactor 能表达的 2/3/4 倍（描述表当前也仅这三档）
		if (scale_value(factor) != scale)
		{
			continue;
		}
		add_item(factor);
	}
	if (m_scale_combo->count() == 0)
	{
		// 描述表异常时的兜底：至少给出模型默认倍数，避免空下拉
		add_item(scale_factor_for(descriptor.m_default_scale));
	}
	// 保持当前倍数；新模型不支持时回退到其默认倍数
	select_combo_enum(m_scale_combo, v_select);
	if (m_scale_combo->currentIndex() < 0)
	{
		select_combo_enum(m_scale_combo,
						  scale_factor_for(descriptor.m_default_scale));
	}
	if (m_scale_combo->currentIndex() < 0)
	{
		m_scale_combo->setCurrentIndex(0);
	}
}

void
BasicSettingsPanel::update_tooltips()
{
	const ImageType image_type
		= combo_enum_value(m_image_type_combo, ImageType::REAL_IMAGE);
	m_image_type_combo->setToolTip(image_type == ImageType::ANIME_IMAGE
									   ? ToolTips::image_type_anime()
									   : ToolTips::image_type_real());

	const ModelType model_type
		= combo_enum_value(m_model_combo, ModelType::REAL_ESRGAN_X4PLUS);
	m_model_combo->setToolTip(model_tooltip(model_type));
	// 放大倍数候选随模型变化：默认模型只有 4x，2x/3x 仅部分模型提供；
	// 用对应提示避免列出当前不可选的 2x/3x。
	m_scale_combo->setToolTip(
		m_scale_combo->count() > 1
			? ToolTips::scale_option()
			: BasicSettingsPanel::tr("放大倍数：当前模型固定为 4x。"));
}

void
BasicSettingsPanel::update_label_widths()
{
	int width = LabeledWidget::default_label_width();
	const LabeledWidget *rows[]
		= { m_image_type_row, m_model_row, m_scale_row };
	for (const LabeledWidget *row : rows)
	{
		if (row != nullptr && row->label() != nullptr)
		{
			width = qMax(width, row->measure_label_width(row->label()->text()));
		}
	}
	for (LabeledWidget *row : { m_image_type_row, m_model_row, m_scale_row })
	{
		if (row != nullptr)
		{
			row->set_label_width(width);
		}
	}
}

void
BasicSettingsPanel::retranslate_ui()
{
	set_title(BasicSettingsPanel::tr("基本设置"));
	m_image_type_row->set_label(BasicSettingsPanel::tr("图片类型"));
	m_model_row->set_label(BasicSettingsPanel::tr("模型"));
	m_scale_row->set_label(BasicSettingsPanel::tr("放大倍数"));
	m_interpolation_hint->setText(
		BasicSettingsPanel::tr("插帧模式不做超分，分辨率不变；"
							   "模型与放大倍数仅在超分模式使用。"));
	// 先记住当前枚举值，再重建条目文本（含引擎分组标题），最后按 data 恢复
	const ImageType image_type
		= combo_enum_value(m_image_type_combo, ImageType::REAL_IMAGE);
	const ModelType model_type
		= combo_enum_value(m_model_combo, preferred_model(image_type));
	const ScaleFactor scale_factor = combo_enum_value(
		m_scale_combo,
		scale_factor_for(model_descriptor(model_type).m_default_scale));

	rebuild_image_type_items();
	select_combo_enum(m_image_type_combo, image_type);
	rebuild_model_items(image_type, model_type);
	rebuild_scale_items(model_type, scale_factor);

	update_tooltips();
	update_label_widths();
	refresh_video_hint();
	refresh_processing_mode_visibility();
}

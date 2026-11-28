#ifndef BASICSETTINGSPANEL_H
#define BASICSETTINGSPANEL_H

// ============================================================================
// 视图层 - 基本设置卡（cc-switch v4 卡片体系）
//
// 表单行：左标签 13px 二级文字、右控件定宽 32 高（LabeledWidget）。
// 负责模型与放大倍数选项的联动（不同图片类型可用模型不同，
// 不同模型支持不同放大倍数），此联动逻辑归属视图层。
//
// 多引擎：模型下拉按引擎族分组（Real-ESRGAN / Real-CUGAN / waifu2x /
// RealSR），分组标题为不可选条目；只展示控制器下发的可用模型（引擎可执行
// 文件 + 默认倍数权重齐全），缺失引擎在模型行下方给出原因提示。图片类型只
// 决定推荐（默认选中）模型，不再过滤可用模型列表。缩放下拉按引擎目录中该
// 模型权重齐全的倍数过滤（EngineCatalogInfo::m_model_scales 下发）。
//
// 模式差异：图片模式显示「图片类型」；视频模式隐藏该行，模型列表直接提供
// 全部可用模型（默认推荐 realesr-animevideov3），避免「视频页配图片模型」
// 的歧义；两种模式的选择由 MainWindow 分别保存/恢复。
//
// i18n：所有用户可见文案走 tr()；组合框条目用 userData 承载枚举值
// （不再按显示文本反解），retranslate_ui() 重建条目文本并保留当前选择。
// ============================================================================

#include "card_widget.h"

#include "mediasettings.h"

class HintLabel;
class LabeledWidget;
class QComboBox;

class BasicSettingsPanel : public CardWidget
{
	Q_OBJECT

  public:
	explicit BasicSettingsPanel(QWidget *v_parent = nullptr);

	BasicSettings
	collect() const;

	// 图片 / 视频模式：视频模式隐藏图片类型行并显示视频推荐提示
	void
	set_media_kind(MediaKind v_kind);

	// 多引擎可用性（控制器探测 bin 目录后下发）：
	//   v_installed_engines：已安装的超分引擎族（用于缺失提示）；
	//   v_available_models：可实际运行的模型（模型下拉只展示这些）。
	// 未下发时按「可用性未知」处理（展示全部模型），保证窗口构造阶段下拉
	// 不为空；控制器在 initialize() 里会立即下发真实探测结果。
	void
	set_engine_availability(const QList<EngineFamily> &v_installed_engines,
							const QList<ModelType> &v_available_models);

	// 语言切换：重设卡片标题 / 标签 / 组合框条目（含引擎分组标题）与
	// tooltip，保留当前选择
	void
	retranslate_ui();

  public slots:
	void
	apply(const BasicSettings &v_settings);
	void
	reset_to_defaults();

  private slots:
	void
	on_image_type_changed();
	void
	on_model_changed();

  private:
	// 重建组合框条目（itemData 承载枚举；QSignalBlocker 包裹，不触发联动）
	void
	rebuild_image_type_items();
	void
	rebuild_model_items(ImageType v_image_type, ModelType v_select);
	void
	rebuild_scale_items(ModelType v_model_type, ScaleFactor v_select);
	void
	refresh_video_hint();
	void
	refresh_engine_hint();

	// 当前模式 / 图片类型下应展示的模型（按引擎族分组顺序；已过滤不可用项）
	QList<ModelType>
	visible_models(ImageType v_image_type) const;
	// 某一引擎族在当前模式下应展示的模型（保持表内顺序，推荐项排本组第一）
	QList<ModelType>
	visible_models_for_engine(EngineFamily v_engine, ImageType v_image_type) const;
	// 当前模式 / 图片类型的推荐模型（下拉为空或保存的模型不可用时回退）
	ModelType
	preferred_model(ImageType v_image_type) const;
	// 组合框中第一个真正的模型项下标（跳过引擎分组标题；-1 = 无）
	int
	first_model_index() const;

	void
	update_tooltips();
	void
	update_label_widths();

	LabeledWidget *m_image_type_row;
	LabeledWidget *m_model_row;
	LabeledWidget *m_scale_row;
	HintLabel *m_video_hint;
	HintLabel *m_engine_hint;
	MediaKind m_media_kind = MediaKind::IMAGE;
	QComboBox *m_image_type_combo;
	QComboBox *m_model_combo;
	QComboBox *m_scale_combo;

	// 引擎可用性（由控制器下发；probed 之前的列表为空且不作为过滤依据）
	QList<EngineFamily> m_installed_engines;
	QList<ModelType> m_available_models;
	bool m_availability_probed = false;
};

#endif // BASICSETTINGSPANEL_H

#ifndef VIDEOSETTINGSGROUP_H
#define VIDEOSETTINGSGROUP_H

// ============================================================================
// 视图层 - 视频设置卡（cc-switch v4 卡片体系）
//
// 编码格式 / 编码质量 / 视频插帧三行表单 + 卡头「恢复视频默认设置」图标按钮；
// 图片模式下隐藏这些行、显示「仅视频模式可用」提示（卡片外壳保留，避免布局
// 跳动）。插帧下拉为「关闭 / 帧率 ×2 / 帧率 ×4」，说明文字提示输出帧率 =
// 原帧率 × 倍数；RIFE 插帧引擎缺失时禁用该行并给出安装提示。
//
// i18n：文案走 tr()；组合框条目用 userData 承载枚举（编码名不翻译，改为 data
// 后不再按显示文本反解），retranslate_ui() 重建条目文本并保留当前选择。
// ============================================================================

#include "card_widget.h"

#include "mediasettings.h"

class ActionButton;
class HintLabel;
class LabeledWidget;
class QComboBox;

class VideoSettingsGroup : public CardWidget
{
	Q_OBJECT

  public:
	explicit VideoSettingsGroup(QWidget *v_parent = nullptr);

	VideoEncoding
	encoding() const;
	VideoQuality
	quality() const;
	// 视频插帧（图片模式忽略；关闭 / 帧率 ×2 / 帧率 ×4）
	InterpolationMode
	interpolation() const;

	// 图片模式下隐藏编码 / 插帧相关控件、显示提示（卡片外壳保留）
	void
	set_controls_visible(bool v_visible);

	// RIFE 插帧引擎可用性（控制器探测 bin 目录后下发）：
	// 不可用时禁用插帧下拉、回退「关闭」并显示安装 / 权重缺失原因。
	void
	set_interpolation_availability(bool v_available, const QString &v_reason);

	// 语言切换：重设卡片标题 / 标签 / 提示 / 组合框条目与 tooltip
	void
	retranslate_ui();

  public slots:
	void
	reset_to_defaults();

  private:
	// 重建组合框条目（itemData 承载枚举；QSignalBlocker 包裹）
	void
	rebuild_encoding_items(VideoEncoding v_select);
	void
	rebuild_quality_items(VideoQuality v_select);
	void
	rebuild_interpolation_items(InterpolationMode v_select);
	void
	refresh_interpolation_hint();
	void
	update_tooltips();
	void
	update_label_widths();

	ActionButton *m_refresh_btn;
	LabeledWidget *m_encoding_row;
	LabeledWidget *m_quality_row;
	LabeledWidget *m_interpolation_row;
	QComboBox *m_encoding_combo;
	QComboBox *m_quality_combo;
	QComboBox *m_interpolation_combo;
	HintLabel *m_image_mode_hint;
	HintLabel *m_interpolation_hint;
	bool m_controls_visible;
	// 默认 true：控制器 initialize() 会在窗口显示前下发真实探测结果
	bool m_interpolation_available = true;
	// RIFE 不可用原因（EngineCatalog 提供，空 = 可用 / 未知）
	QString m_interpolation_reason;
};

#endif // VIDEOSETTINGSGROUP_H

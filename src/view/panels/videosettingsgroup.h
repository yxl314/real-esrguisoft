#ifndef VIDEOSETTINGSGROUP_H
#define VIDEOSETTINGSGROUP_H

// ============================================================================
// 视图层 - 视频设置卡（cc-switch v4 卡片体系）
//
// 侧栏改造后「超分 / 插帧」不再由卡内「处理方式」下拉表达，而由工作台入口
// （超分处理页 / 插帧处理页）决定，本卡只按入口渲染：
//   - 处理方式行始终隐藏（控件保留为内部状态载体，不删除 tr 文案）；
//   - 超分处理页（视频媒体类型）：「编码格式 / 编码质量」可见，插帧三行
//     （插帧设置 / 插帧模型 / 转场阈值）始终隐藏；模型 / 放大倍数由基本
//     设置卡展示（该页处理方式恒为 UPSCALE）；
//   - 插帧处理页：展示「插帧设置」行（帧率 ×2 / ×4，默认 ×2）、「插帧模型」
//     行、「转场阈值」行（0.00–1.00，0 = 关闭）、输出语义提示与两步处理提示，
//     编码格式 / 编码质量仍可见；基本设置卡隐藏（并禁用）模型 / 放大倍数。
//
// 处理方式与领域语义：主窗口按入口调用 set_workbench_entry()，本卡的
// processing_mode() 返回入口决定的枚举；收集设置时仍只换算为
// MediaSettings::m_interpolation（超分页 → OFF；插帧页 → X2 / X4），
// 领域 video_processing_mode() 契约不变。旧模型（anime / HD / UHD）只支持
// ×2 的限制（interpolation_model_max_multiplier）在插帧页继续生效。
//
// 图片模式下整卡隐藏（卡片外壳保留）。RIFE 插帧引擎缺失时插帧行整体隐藏
// （不再展示一组全禁用控件），改为一句结论 + 短原因 + 「前往设置页」按钮；
// 插帧页仍保持插帧语义，开始处理时由控制器前置校验报明确错误。
// i18n：文案走 tr()；组合框条目用 userData 承载枚举（不按显示文本反解），
// retranslate_ui() 重建条目文本并保留当前选择。
// ============================================================================

#include "card_widget.h"

#include "enginecataloginfo.h"
#include "mediasettings.h"

class ActionButton;
class HintLabel;
class LabeledWidget;
class QComboBox;
class QDoubleSpinBox;

class VideoSettingsGroup : public CardWidget
{
	Q_OBJECT

  public:
	explicit VideoSettingsGroup(QWidget *v_parent = nullptr);

	// 当前工作台入口对应的处理方式：超分处理页 = UPSCALE，插帧处理页 =
	// INTERPOLATE。由 MainWindow 在切页时经 set_workbench_entry() 下发；
	// 卡内「处理方式」行已隐藏，组合框只作为内部状态载体保留。
	VideoProcessingMode
	processing_mode() const;
	// 工作台入口下发：锁定处理方式并刷新行可见性（处理方式行恒隐藏，
	// 插帧三行仅在插帧入口 + 视频可见时展示）。不触发 processing_mode_changed。
	void
	set_workbench_entry(VideoProcessingMode v_entry);
	VideoEncoding
	encoding() const;
	VideoQuality
	quality() const;
	// 插帧设置：超分模式恒为 OFF；插帧模式为 X2 / X4（默认 X2）
	InterpolationMode
	interpolation() const;
	// 插帧模型：默认 rife-v4.6（通用）；仅插帧模式生效。选中模型不可用时
	// 回退默认模型（v4.6 也不可用时由引擎不可用逻辑整体禁用插帧）。
	InterpolationModel
	interpolation_model() const;
	// 转场阈值（场景切换检测）：0.00 = 关闭（默认）；仅插帧模式生效。
	// 返回控件当前值（已 clamp 到 [0, 1]），是否生效由 collect_settings 按
	// 处理方式统一判定。
	double
	scene_threshold() const;

	// 图片模式下隐藏编码 / 处理方式 / 插帧相关控件、显示提示（卡片外壳保留）
	void
	set_controls_visible(bool v_visible);

	// RIFE 插帧引擎可用性（控制器探测 bin 目录后下发）：
	// 不可用时禁用「插帧」选项、回退超分并显示安装 / 权重缺失原因。
	void
	set_interpolation_availability(bool v_available, const QString &v_reason);
	// 每个插帧模型的可用性（控制器探测 bin 目录后下发；顺序即 UI 顺序）：
	// 不可用条目禁用并在条目 tooltip 给出缺失原因；默认/回退 v4.6。
	void
	set_interpolation_models(
		const QList<EngineCatalogInfo::InterpolationModelInfo> &v_models);

	// 语言切换：重设卡片标题 / 标签 / 提示 / 组合框条目与 tooltip
	void
	retranslate_ui();

  signals:
	// 处理方式切换（基本设置卡据此隐藏 / 恢复模型与放大倍数）
	void
	processing_mode_changed(VideoProcessingMode v_mode);
	// RIFE 插帧引擎不可用时的「前往设置页」动作（主窗口切到设置页）。
	void
	navigate_settings_requested();

  public slots:
	void
	reset_to_defaults();

  private slots:
	void
	on_processing_mode_changed();
	// 插帧模型切换：旧模型（anime / HD / UHD）不支持 -n，只能 ×2；
	// 重建倍数条目（禁用 ×4，必要时回退 ×2）并刷新提示。
	void
	on_interpolation_model_changed();

  private:
	// 当前所选插帧模型是否支持帧率 ×4（RIFE 的 -n 仅 rife-v4 系支持）
	bool
	interpolation_x4_supported() const;

	// 重建组合框条目（itemData 承载枚举；QSignalBlocker 包裹）
	void
	rebuild_processing_mode_items(VideoProcessingMode v_select);
	void
	rebuild_encoding_items(VideoEncoding v_select);
	void
	rebuild_quality_items(VideoQuality v_select);
	void
	rebuild_interpolation_items(InterpolationMode v_select);
	// 重建「插帧模型」条目：不可用条目禁用 + tooltip 原因；选中不可用模型
	// 时回退 v4.6（v4.6 也不可用时选第一个可用条目，全部不可用则保持默认）。
	void
	rebuild_interpolation_model_items(InterpolationModel v_select);
	// 模型不可用原因（空 = 可用 / 未下发）：来自控制器下发的模型可用性列表。
	QString
	interpolation_model_unavailable_reason(InterpolationModel v_model) const;
	// RIFE 不可用原因的「短结论」：去掉 EngineCatalog 原因里的长绝对路径，
	// 只保留可读的结论（完整原因留在 tooltip，避免界面上出现路径墙）。
	QString
	interpolation_short_reason() const;
	// 处理方式 / 图片模式 / 引擎可用性共同决定各行的可见与可用状态
	void
	refresh_processing_mode_visibility();
	void
	refresh_interpolation_hint();
	void
	update_tooltips();
	void
	update_label_widths();

	ActionButton *m_refresh_btn;
	LabeledWidget *m_processing_mode_row;
	LabeledWidget *m_encoding_row;
	LabeledWidget *m_quality_row;
	LabeledWidget *m_interpolation_row;
	LabeledWidget *m_interpolation_model_row;
	LabeledWidget *m_scene_threshold_row;
	QComboBox *m_processing_mode_combo;
	QComboBox *m_encoding_combo;
	QComboBox *m_quality_combo;
	QComboBox *m_interpolation_combo;
	QComboBox *m_interpolation_model_combo;
	QDoubleSpinBox *m_scene_threshold_spin;
	HintLabel *m_image_mode_hint;
	HintLabel *m_interpolation_hint;
	HintLabel *m_interpolation_install_hint;
	// RIFE 不可用时「前往设置页检查引擎路径」的可行动按钮
	ActionButton *m_interpolation_install_btn;
	// 入口决定的处理方式（默认超分处理页）；processing_mode() 的唯一来源
	VideoProcessingMode m_entry_mode = VideoProcessingMode::UPSCALE;
	bool m_controls_visible;
	// 默认 true：控制器 initialize() 会在窗口显示前下发真实探测结果
	bool m_interpolation_available = true;
	// RIFE 不可用原因（EngineCatalog 提供，空 = 可用 / 未知）
	QString m_interpolation_reason;
	// 每个插帧模型的可用性（控制器下发；空 = 未探测，按全部可用处理）
	QList<EngineCatalogInfo::InterpolationModelInfo> m_interpolation_models;
};

#endif // VIDEOSETTINGSGROUP_H

#ifndef FRAMEINTERPOLATOR_H
#define FRAMEINTERPOLATOR_H

// ============================================================================
// 基础设施层（媒体） - RIFE 插帧执行器
//
// 视频链路插帧阶段：把「输入 PNG 序列目录」插帧为「输出 PNG 序列目录」，
// 帧数按倍数增长（2 倍 / 4 倍）。底层调用 rife-ncnn-vulkan：
//   rife-ncnn-vulkan -i <in_dir> -o <out_dir> -n <目标总帧数> -f png
//                    -m <model_dir> [-g N] [-x] -j load:proc:save
//
// 引擎语义注意（实测 rife-ncnn-vulkan 2022 版）：
//   - `-n` 是**目标输出总帧数**（不是倍数！）。省略时默认输出 2×输入帧数，
//     因此 2 倍可省略 -n，4 倍必须显式传 4×输入帧数；
//   - `-f` 是输出文件名 pattern（`%08d.png` 风格），传 `png` 时引擎按
//     `%08d.png` 命名；本类在结束后统一重命名为 FrameDecoder 兼容的
//     `frame%08d.png`，供 VideoEncoder 直接复用；
//   - 引擎 stderr 只有 GPU 枚举信息，没有百分比进度：本类用「已写出的
//     PNG 文件数 / 目标帧数」做进度估算（与 BatchProgressWatcher 同思路）。
//
// 设计要点：
//   - 与 VideoJobWorker 的引擎调用风格一致：阻塞执行 + 进度回调 + 取消轮询；
//   - 参数构造统一走 ExeCommand::interpolate_arguments()，本类只负责执行、
//     进度估算与产物数量校验；
//   - 返回 Result 而不是抛异常，失败原因可直接展示给用户。
// ============================================================================

#include "execommand.h"
#include "mediasettings.h"

#include <QList>
#include <QString>

#include <functional>

class FrameInterpolator
{
  public:
	struct Options
	{
		QString m_input_dir;	// 输入 PNG 序列目录（frame00000001.png ...）
		QString m_output_dir;	// 输出 PNG 序列目录（必须已存在或可创建）
		QString m_model_dir;	// bin/rife/<所选插帧模型目录>（rife-v4.6 等）
		QString m_thread_count; // load:proc:save
		GPUDevice m_gpu_device = GPUDevice::AUTO;
		bool m_tta = false;
		int m_multiplier = 2;	   // 输出帧率倍数 2 / 4
		int m_expected_frames = 0; // 期望输出帧数（0 = 按输入帧数×倍数计算）
		// 场景切换下标（原始帧 0 基，已排序去重，可空）：元素 k 表示第 k 帧
		// 与第 k+1 帧之间是场景切换。全部插帧 / 重命名完成后按
		// scene_hold_pairs() 用「前一原始帧」覆盖跨场景插值帧（不增删帧）。
		QList<int> m_scene_cuts;
		// 所选模型是否支持 `-n` 自定义输出帧数（仅 rife-v4 系支持）。false 时
		// 不传 -n，按引擎默认 ×2 输出；调用方必须保证 m_multiplier == 2。
		bool m_custom_frame_count = true;
	};

	struct Result
	{
		bool m_ok = false;
		QString m_error;
		int m_frames_written = 0;
	};

	// 进度回调：已处理帧数 / 总帧数（总帧数为 0 时未知）
	void
	set_progress_callback(std::function<void(int, int)> v_callback);
	// 取消检查：返回 true 时尽快终止引擎并返回失败（错误文案为「已取消」）
	void
	set_cancel_checker(std::function<bool()> v_checker);
	// 暂停检查：返回 true 时挂起引擎进程（Windows 进程树挂起），恢复后继续；
	// 与 VideoJobWorker 超分阶段的暂停语义一致（不写回用户设置）。
	void
	set_pause_checker(std::function<bool()> v_checker);

	// 阻塞执行；v_executable 为 rife-ncnn-vulkan 绝对路径
	Result
	run(const QString &v_executable, const Options &v_options);

	// 插帧后的目标输出帧数 = 输入帧数 × 倍数（引擎 -n 参数即该值）。
	// 输入帧数非法（<=0）时返回 0；倍数 < 1 时按 1 处理。
	static int
	target_frame_count(int v_input_frames, int v_multiplier);

	// 插帧后的帧率有理数换算：num/den × multiplier 并约分（如 1199/50 ×2
	// → 1199/25）。任一分量为非正或乘后溢出 int 时返回 false，由调用方
	// 回退到 double 帧率路径。
	static bool
	scaled_frame_rate(int v_frame_rate_num, int v_frame_rate_den,
					  int v_multiplier, int *v_out_num, int *v_out_den);

	// ------------------------------------------------------------------
	// 跨场景保持（转场阈值 > 0 时生效）
	//
	// RIFE 在场景切换处会生成本质上是两段无关画面混合的插值帧（鬼影）。
	// 工程折中：切点处不生成插值帧，用「前一原始帧」的拷贝替代，帧数 / 帧率 /
	// 时长完全不变（只做替换输出帧，不删帧 / 不加帧）。
	//
	// 输出布局（K 倍，见 docs/design/interpolation.md §3）：原始帧 Fk 位于输出
	// 下标 k×K；cut k 之后本应出现 K-1 个插值帧（下标 k×K+1 .. k×K+K-1），
	// 全部替换为下标 k×K（= Fk）的拷贝。
	// ------------------------------------------------------------------
	struct SceneHoldPair
	{
		int m_destination = 0; // 输出帧下标（0 基，frame%08d 的第 n 帧）
		int m_source = 0;	   // 替代来源帧下标（cut 前一个原始帧的输出位置）
	};

	// 纯函数：对每个 cut k（0 <= k <= input_frames-2）生成上述替换对；
	// 越界 / 重复 cut 忽略，multiplier <= 1 或输入帧数 <= 1 时返回空列表。
	// 结果按 m_destination 升序。
	static QList<SceneHoldPair>
	scene_hold_pairs(int v_input_frames, int v_multiplier,
					 const QList<int> &v_scene_cuts);

	// ------------------------------------------------------------------
	// 分批执行（A-8 视频帧分批加固扩展到插帧）
	//
	// 历史 A-8 只覆盖超分阶段：单个引擎进程连续处理整段视频帧（数百帧）
	// 会让 GPU 长时间 dispatch，触发 nvlddmkm 153 / TDR。插帧同样按
	// k_default_batch_frames（50）「新帧」/批切分，相邻批重叠 1 帧作为
	// RIFE 的相邻帧对输入，每批一个独立引擎进程（批间由 ExeRunner 全局
	// 串行 gate 保证 >=500ms 冷却）。
	//
	// 拼接规则（与 rife-ncnn-vulkan 实测输出布局绑定）：
	//   - 每批 -n = 该批输入帧数 × 倍数，输出布局为
	//     [F0, 插值×（倍数-1）, F1, ..., 末输入帧, 末输入帧重复×（倍数-1）]；
	//   - 非首批：丢弃本批第一个输出帧（= 上一批末输入帧，与上一批末帧重复）；
	//   - 非末批：丢弃本批末尾（倍数-1）个「末帧重复」输出帧；
	//   - 末批：保留全部输出（末帧重复是当前单批行为的一部分）。
	//   - 拼接后总帧数 = 输入帧数 × 倍数；单批（<= 批大小+1 帧）行为与未
	//     分批时逐帧一致。
	// ------------------------------------------------------------------
	static constexpr int k_default_batch_frames = 50;

	// 单批执行计划（纯数据：供分批规划 / 拼接单元测试与执行器共用）。
	struct BatchPlan
	{
		int m_start_frame = 0;	   // 本批第一个输入帧在原始序列中的下标（0 基）
		int m_input_frames = 0;	   // 本批送引擎的输入帧数（含重叠帧）
		int m_target_frames = 0;   // 本批引擎 -n = m_input_frames × 倍数
		int m_keep_first = 0;	   // 拼接时本批输出中第一个保留帧的下标（0 基）
		int m_keep_frames = 0;	   // 拼接时本批保留的输出帧数
		bool m_last_batch = false; // 末批：保留末尾重复帧，不丢弃
	};

	// 分批规划：把 v_input_frames 帧按 v_batch_frames 个「新帧」切批，相邻批
	// 重叠 1 帧。末批输入到结尾；输入帧数 <= 0 时返回空列表。
	static QList<BatchPlan>
	plan_batches(int v_input_frames, int v_multiplier,
				 int v_batch_frames = k_default_batch_frames);

	// 分批执行并拼接后的总帧数（= 输入帧数 × 倍数；非法输入返回 0）。
	static int
	batched_frame_count(int v_input_frames, int v_multiplier,
						int v_batch_frames = k_default_batch_frames);

  private:
	std::function<void(int, int)> m_progress_callback;
	std::function<bool()> m_cancel_checker;
	std::function<bool()> m_pause_checker;
};

#endif // FRAMEINTERPOLATOR_H

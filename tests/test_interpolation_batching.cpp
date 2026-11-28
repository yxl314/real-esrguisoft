// ============================================================================
// 视频插帧（RIFE）分批执行（T4）测试
//
// 背景：项目历史加固 A-8（docs/design/交接文档.md）要求视频帧按 50 帧/批、
// 批间冷却，避免单个引擎进程连续处理整段帧触发 nvlddmkm 153/TDR；该加固此前
// 只覆盖超分阶段，插帧（RIFE）仍是一段帧一次性处理。本测试覆盖分批规划与
// 拼接的纯逻辑（可单测、不启动引擎）：
//   - 分批规划：批次数 / 每批输入帧数 / 每批 -n（= 本批输入帧数 × 倍数）；
//   - 拼接规则：非首批丢弃第一个输出帧（与上一批末帧重复）、非末批丢弃
//     末尾（倍数-1）个重复帧、末批保留全部，拼接总数 = 输入帧数 × 倍数；
//   - 单批（<= 批大小+1 帧）计划与改造前单次引擎调用完全一致（-n / 产物）。
//
// 纪律：本测试不得启动真实 AI 引擎（不设置 RESR_TEST_ENGINE、不运行
// rife-ncnn-vulkan）。引擎输出布局用「帧标签」模拟：rife-ncnn-vulkan 2022 版
// `-n` 是目标输出总帧数（不是倍数），倍数 K 时输出布局为
//   F0, 插值 ×（K-1）, F1, 插值 ×（K-1）, ..., 末帧 ×K
// （实测依据：docs/design/interpolation.md §3 与 .tmp-engine/rife-smoke 产物）。
// ============================================================================

#include "frameinterpolator.h"

#include <QStringList>
#include <QtTest/QtTest>

namespace
{

// 模拟 rife-ncnn-vulkan 对一段输入帧的输出布局（-n = 输入帧数×倍数）：
// 前 M-1 帧每帧后跟（K-1）个插值帧，最后是末帧重复 K 次（原帧 + K-1 个
// 结尾重复帧），总数 = M×K。批 k 的帧标签带原始下标，便于校验拼接顺序。
QStringList
simulate_engine_output(const FrameInterpolator::BatchPlan &v_plan,
					   int v_multiplier)
{
	QStringList output;
	for (int index = 0; index + 1 < v_plan.m_input_frames; ++index)
	{
		const int frame_index = v_plan.m_start_frame + index;
		output << QStringLiteral("F%1").arg(frame_index);
		for (int step = 1; step < v_multiplier; ++step)
		{
			output << QStringLiteral("I%1_%2").arg(frame_index).arg(step);
		}
	}
	const int last_index = v_plan.m_start_frame + v_plan.m_input_frames - 1;
	for (int repeat = 0; repeat < v_multiplier; ++repeat)
	{
		output << QStringLiteral("F%1").arg(last_index);
	}
	return output;
}

// 按计划把各批输出拼接起来（与 FrameInterpolator::run 的拼接规则一致：
// 每批只保留 [m_keep_first, m_keep_first + m_keep_frames) 区间）。
QStringList
merge_batches(const QList<FrameInterpolator::BatchPlan> &v_plans,
			  int v_multiplier)
{
	QStringList merged;
	for (const FrameInterpolator::BatchPlan &plan : v_plans)
	{
		const QStringList batch_output
			= simulate_engine_output(plan, v_multiplier);
		for (int index = 0; index < plan.m_keep_frames; ++index)
		{
			merged << batch_output.at(plan.m_keep_first + index);
		}
	}
	return merged;
}

// 未分批（改造前）单次引擎调用的输出布局：整段 N 帧一次性送引擎（-n = N×K），
// 拼接后就是期望的完整序列（首帧 + 逐对插值 + 末帧重复）。
QStringList
unbatched_output(int v_input_frames, int v_multiplier)
{
	FrameInterpolator::BatchPlan plan;
	plan.m_start_frame = 0;
	plan.m_input_frames = v_input_frames;
	plan.m_target_frames
		= FrameInterpolator::target_frame_count(v_input_frames, v_multiplier);
	plan.m_keep_first = 0;
	plan.m_keep_frames = plan.m_target_frames;
	plan.m_last_batch = true;
	return simulate_engine_output(plan, v_multiplier);
}

const QList<int> k_test_frame_counts = { 2, 3, 50, 51, 100, 101, 120 };

} // namespace

class InterpolationBatchingTest : public QObject
{
	Q_OBJECT

  private slots:
	// ---- 分批规划 ----
	void
	plan_single_batch_boundaries();
	void
	plan_multi_batch_splits();
	void
	plan_custom_batch_size();
	void
	plan_invalid_inputs();

	// ---- 拼接规则（帧数 + 与未分批布局逐帧一致） ----
	void
	merge_frame_count_is_multiplied();
	void
	merge_matches_unbatched_layout();
	void
	merge_keeps_boundary_frames_once();

	// ---- 单批（<= 51 帧）与改造前行为一致 ----
	void
	single_batch_unchanged();
};

void
InterpolationBatchingTest::plan_single_batch_boundaries()
{
	// 输入 <= 批大小+1（50+1=51）帧时只有一批：与改造前的单次引擎调用一致。
	for (const int input_frames : { 2, 3, 50, 51 })
	{
		for (const int multiplier : { 2, 4 })
		{
			const QList<FrameInterpolator::BatchPlan> plans
				= FrameInterpolator::plan_batches(input_frames, multiplier);
			QCOMPARE(plans.size(), 1);
			const FrameInterpolator::BatchPlan &plan = plans.first();
			QCOMPARE(plan.m_start_frame, 0);
			QCOMPARE(plan.m_input_frames, input_frames);
			QCOMPARE(plan.m_target_frames, input_frames * multiplier);
			// 单批：不丢弃任何产物（首帧保留，末帧重复保留 = 改造前行为）。
			QCOMPARE(plan.m_keep_first, 0);
			QCOMPARE(plan.m_keep_frames, input_frames * multiplier);
			QVERIFY(plan.m_last_batch);
		}
	}
}

void
InterpolationBatchingTest::plan_multi_batch_splits()
{
	// N=100：2 批。批 0 输入 51 帧（50 新帧 + 1 重叠），末批输入 50 帧。
	{
		const QList<FrameInterpolator::BatchPlan> plans
			= FrameInterpolator::plan_batches(100, 2);
		QCOMPARE(plans.size(), 2);
		QCOMPARE(plans.at(0).m_start_frame, 0);
		QCOMPARE(plans.at(0).m_input_frames, 51);
		QCOMPARE(plans.at(0).m_target_frames, 102);
		QVERIFY(!plans.at(0).m_last_batch);
		QCOMPARE(plans.at(1).m_start_frame, 50);
		QCOMPARE(plans.at(1).m_input_frames, 50);
		QCOMPARE(plans.at(1).m_target_frames, 100);
		QVERIFY(plans.at(1).m_last_batch);
	}
	// N=101：2 批，末批输入 51 帧（50 新帧 + 末尾 1 帧）。
	{
		const QList<FrameInterpolator::BatchPlan> plans
			= FrameInterpolator::plan_batches(101, 2);
		QCOMPARE(plans.size(), 2);
		QCOMPARE(plans.at(0).m_input_frames, 51);
		QCOMPARE(plans.at(1).m_start_frame, 50);
		QCOMPARE(plans.at(1).m_input_frames, 51);
		QCOMPARE(plans.at(1).m_target_frames, 102);
		QVERIFY(plans.at(1).m_last_batch);
	}
	// N=120：3 批（50/50/20 新帧），批间重叠 1 帧。
	{
		const QList<FrameInterpolator::BatchPlan> plans
			= FrameInterpolator::plan_batches(120, 2);
		QCOMPARE(plans.size(), 3);
		const QList<int> expected_starts = { 0, 50, 100 };
		const QList<int> expected_inputs = { 51, 51, 20 };
		const QList<int> expected_targets = { 102, 102, 40 };
		const QList<int> expected_keeps = { 101, 100, 39 };
		for (int index = 0; index < plans.size(); ++index)
		{
			const FrameInterpolator::BatchPlan &plan = plans.at(index);
			QCOMPARE(plan.m_start_frame, expected_starts.at(index));
			QCOMPARE(plan.m_input_frames, expected_inputs.at(index));
			QCOMPARE(plan.m_target_frames, expected_targets.at(index));
			QCOMPARE(plan.m_keep_frames, expected_keeps.at(index));
			QCOMPARE(plan.m_last_batch, index == plans.size() - 1);
		}
		// 拼接保留区间：非首批首个输出丢弃；非末批末尾 1 帧（x2）重复丢弃。
		QCOMPARE(plans.at(0).m_keep_first, 0);
		QCOMPARE(plans.at(1).m_keep_first, 1);
		QCOMPARE(plans.at(2).m_keep_first, 1);
	}
	// 4 倍：每批 -n = 输入帧数×4，非末批末尾丢弃 3 个重复帧。
	{
		const QList<FrameInterpolator::BatchPlan> plans
			= FrameInterpolator::plan_batches(120, 4);
		QCOMPARE(plans.size(), 3);
		const QList<int> expected_targets = { 204, 204, 80 };
		const QList<int> expected_keeps = { 201, 200, 79 };
		for (int index = 0; index < plans.size(); ++index)
		{
			QCOMPARE(plans.at(index).m_target_frames,
					 expected_targets.at(index));
			QCOMPARE(plans.at(index).m_keep_frames, expected_keeps.at(index));
		}
	}
}

void
InterpolationBatchingTest::plan_custom_batch_size()
{
	// 批大小可配（默认 50）：N=25、批大小 10 → 3 批（10/10/5 新帧）。
	const QList<FrameInterpolator::BatchPlan> plans
		= FrameInterpolator::plan_batches(25, 2, 10);
	QCOMPARE(plans.size(), 3);
	QCOMPARE(plans.at(0).m_start_frame, 0);
	QCOMPARE(plans.at(0).m_input_frames, 11);
	QCOMPARE(plans.at(1).m_start_frame, 10);
	QCOMPARE(plans.at(1).m_input_frames, 11);
	QCOMPARE(plans.at(2).m_start_frame, 20);
	QCOMPARE(plans.at(2).m_input_frames, 5);
	QCOMPARE(FrameInterpolator::batched_frame_count(25, 2, 10), 50);
	// 批间重叠 1 帧：下一批起始 = 上一批起始 + 批大小。
	QCOMPARE(plans.at(1).m_start_frame, plans.at(0).m_start_frame + 10);
	QCOMPARE(plans.at(2).m_start_frame, plans.at(1).m_start_frame + 10);
	// 批大小为 0 / 负数时回退默认 50：N=120 → 3 批。
	QCOMPARE(FrameInterpolator::plan_batches(120, 2, 0).size(),
			 FrameInterpolator::plan_batches(120, 2).size());
	QCOMPARE(FrameInterpolator::plan_batches(120, 2, -5).size(),
			 FrameInterpolator::plan_batches(120, 2).size());
}

void
InterpolationBatchingTest::plan_invalid_inputs()
{
	// 非法输入：空计划（调用方应报错），不允许把坏计划送进引擎。
	QVERIFY(FrameInterpolator::plan_batches(0, 2).isEmpty());
	QVERIFY(FrameInterpolator::plan_batches(-3, 2).isEmpty());
	QCOMPARE(FrameInterpolator::batched_frame_count(0, 2), 0);
	QCOMPARE(FrameInterpolator::batched_frame_count(-3, 4), 0);
	// 倍数 <= 0 按 1 处理（与 target_frame_count 的语义一致）。
	const QList<FrameInterpolator::BatchPlan> plans
		= FrameInterpolator::plan_batches(8, 0);
	QCOMPARE(plans.size(), 1);
	QCOMPARE(plans.first().m_target_frames, 8);
	QCOMPARE(FrameInterpolator::batched_frame_count(8, 0), 8);
}

void
InterpolationBatchingTest::merge_frame_count_is_multiplied()
{
	// 覆盖任务要求的 N=2,3,50,51,100,101,120：拼接后总帧数 = N × 倍数。
	for (const int input_frames : k_test_frame_counts)
	{
		for (const int multiplier : { 2, 4 })
		{
			const QList<FrameInterpolator::BatchPlan> plans
				= FrameInterpolator::plan_batches(input_frames, multiplier);
			QVERIFY2(!plans.isEmpty(), qPrintable(QStringLiteral("N=%1 K=%2")
													  .arg(input_frames)
													  .arg(multiplier)));
			int keep_total = 0;
			int target_total = 0;
			for (const FrameInterpolator::BatchPlan &plan : plans)
			{
				keep_total += plan.m_keep_frames;
				target_total += plan.m_target_frames;
				// 每批输入帧数不超过批大小+1；末批至少 2 帧（RIFE 相邻帧对）。
				QVERIFY(plan.m_input_frames <= 51);
				QVERIFY(plan.m_input_frames >= 2);
				QCOMPARE(plan.m_target_frames,
						 plan.m_input_frames * multiplier);
				QVERIFY(plan.m_keep_frames > 0);
				QVERIFY(plan.m_keep_first >= 0);
				QVERIFY(plan.m_keep_first + plan.m_keep_frames
						<= plan.m_target_frames);
			}
			// 拼接总数 = 输入帧数 × 倍数（= 未分批时的目标帧数）。
			QCOMPARE(keep_total, input_frames * multiplier);
			QCOMPARE(FrameInterpolator::batched_frame_count(input_frames,
															multiplier),
					 input_frames * multiplier);
			// 每处重叠 1 帧：各批输入帧数之和 = N + (批次数 - 1)；
			// 每批 -n = 本批输入帧数×倍数，因此 -n 之和 = 该值×倍数。
			const int expected_input_total = input_frames + (plans.size() - 1);
			QCOMPARE(target_total, expected_input_total * multiplier);
		}
	}
}

void
InterpolationBatchingTest::merge_matches_unbatched_layout()
{
	// 强断言：分批执行 + 拼接后的帧序列必须与「未分批单次调用」的帧序列
	// 完全一致（逐帧标签相等），即分批只改变执行方式，不改变产物语义。
	for (const int input_frames : k_test_frame_counts)
	{
		for (const int multiplier : { 2, 4 })
		{
			const QStringList expected
				= unbatched_output(input_frames, multiplier);
			QCOMPARE(expected.size(), input_frames * multiplier);
			const QStringList merged = merge_batches(
				FrameInterpolator::plan_batches(input_frames, multiplier),
				multiplier);
			QCOMPARE(merged.size(), expected.size());
			QCOMPARE(merged, expected);
		}
	}
}

void
InterpolationBatchingTest::merge_keeps_boundary_frames_once()
{
	// 边界原帧（批间重叠帧）在最终序列中恰好出现一次，且位置与未分批布局
	// 一致：F49/F50 是 N=120 的批边界（X2：在输出序列下标 98/100）。
	const QList<FrameInterpolator::BatchPlan> plans
		= FrameInterpolator::plan_batches(120, 2);
	const QStringList merged = merge_batches(plans, 2);
	QCOMPARE(merged.size(), 240);
	for (const int boundary : { 49, 50, 99, 100 })
	{
		const QString label = QStringLiteral("F%1").arg(boundary);
		QCOMPARE(merged.count(label), 1);
		// 原帧 Fn 位于输出序列的 2n 下标（x2 布局：F0,I,F1,I,...）。
		QCOMPARE(merged.indexOf(label), boundary * 2);
	}
	// 末帧重复保留：F119 在结尾出现 2 次（原帧 + 1 个重复帧）。
	QCOMPARE(merged.count(QStringLiteral("F119")), 2);
	QCOMPARE(merged.last(), QStringLiteral("F119"));
}

void
InterpolationBatchingTest::single_batch_unchanged()
{
	// 单批（<= 51 帧）时每批参数与改造前的单次调用一致：
	//   - 输入帧数 = N（不额外复制重叠帧）；
	//   - -n = target_frame_count(N, 倍数)（改造前唯一换算入口）；
	//   - 保留全部产物、不丢弃任何首/末帧 → 产物命名 frame00000001..N×K。
	for (const int input_frames : { 2, 3, 50, 51 })
	{
		for (const int multiplier : { 2, 4 })
		{
			const QList<FrameInterpolator::BatchPlan> plans
				= FrameInterpolator::plan_batches(input_frames, multiplier);
			QCOMPARE(plans.size(), 1);
			QCOMPARE(plans.first().m_input_frames, input_frames);
			QCOMPARE(plans.first().m_target_frames,
					 FrameInterpolator::target_frame_count(input_frames,
														   multiplier));
			QCOMPARE(plans.first().m_keep_frames,
					 FrameInterpolator::target_frame_count(input_frames,
														   multiplier));
		}
	}
}

QTEST_GUILESS_MAIN(InterpolationBatchingTest)
#include "test_interpolation_batching.moc"

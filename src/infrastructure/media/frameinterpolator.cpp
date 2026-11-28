#include "frameinterpolator.h"

#include "exerunner.h"
#include "logger.h"
#include "mediaframe.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QTimer>

#include <algorithm>
#include <limits>
#include <numeric>
#include <utility>

namespace
{

// 首次失败（异常退出 / 帧数不符 / 损坏帧）后，用更保守的 -j 1:1:1 重试
// 一次。与视频超分阶段的模板一致：只重试本次调用，不写回用户设置。
constexpr int K_MAX_INTERPOLATION_ATTEMPTS = 2;

// 进度估算 / 取消 / 暂停轮询间隔：引擎输出没有百分比，只能按产物文件数估算。
constexpr int K_PROGRESS_POLL_INTERVAL_MS = 250;

// 单次引擎执行的结果
struct EngineAttempt
{
	bool m_process_ok = false;
	bool m_cancelled = false;
	int m_exit_code = 0;
	QStringList m_failures;
};

QString
translate(const char *v_text)
{
	return QCoreApplication::translate("FrameInterpolator", v_text);
}

// 输出目录中的 PNG 产物（引擎输出命名由 -f pattern 决定，默认 %08d.png；
// 这里不假设具体文件名，按文件名升序收集，成功后统一重命名）。
QFileInfoList
output_png_files(const QString &v_dir_path)
{
	return QDir(v_dir_path)
		.entryInfoList(QStringList{ QStringLiteral("*.png") }, QDir::Files,
					   QDir::Name);
}

int
count_written_frames(const QString &v_dir_path)
{
	int count = 0;
	for (const QFileInfo &info : output_png_files(v_dir_path))
	{
		if (info.size() > 0)
		{
			++count;
		}
	}
	return count;
}

bool
clear_output_png_files(const QString &v_dir_path, QString *v_error)
{
	for (const QFileInfo &info : output_png_files(v_dir_path))
	{
		if (!QFile::remove(info.absoluteFilePath()))
		{
			*v_error = translate("无法清理旧的插帧产物：%1")
						   .arg(info.absoluteFilePath());
			return false;
		}
	}
	return true;
}

void
report_progress(const std::function<void(int, int)> &v_callback, int v_done,
				int v_total)
{
	if (v_callback)
	{
		v_callback(v_done, v_total);
	}
}

} // namespace

void
FrameInterpolator::set_progress_callback(
	std::function<void(int, int)> v_callback)
{
	m_progress_callback = std::move(v_callback);
}

void
FrameInterpolator::set_cancel_checker(std::function<bool()> v_checker)
{
	m_cancel_checker = std::move(v_checker);
}

void
FrameInterpolator::set_pause_checker(std::function<bool()> v_checker)
{
	m_pause_checker = std::move(v_checker);
}

int
FrameInterpolator::target_frame_count(int v_input_frames, int v_multiplier)
{
	if (v_input_frames <= 0)
	{
		return 0;
	}
	const int multiplier = (v_multiplier > 0) ? v_multiplier : 1;
	const qint64 frames = static_cast<qint64>(v_input_frames) * multiplier;
	if (frames > std::numeric_limits<int>::max())
	{
		return std::numeric_limits<int>::max();
	}
	return static_cast<int>(frames);
}

bool
FrameInterpolator::scaled_frame_rate(int v_frame_rate_num, int v_frame_rate_den,
									 int v_multiplier, int *v_out_num,
									 int *v_out_den)
{
	if (v_out_num == nullptr || v_out_den == nullptr)
	{
		return false;
	}
	*v_out_num = 0;
	*v_out_den = 1;
	if (v_frame_rate_num <= 0 || v_frame_rate_den <= 0 || v_multiplier <= 0)
	{
		return false;
	}
	const qint64 scaled_num
		= static_cast<qint64>(v_frame_rate_num) * v_multiplier;
	if (scaled_num > std::numeric_limits<int>::max())
	{
		return false;
	}
	// 约分：如 1199/50 ×2 = 2398/50 → 1199/25，避免编码器写出冗余有理数。
	const int divisor
		= std::gcd(static_cast<int>(scaled_num), v_frame_rate_den);
	*v_out_num = static_cast<int>(scaled_num) / divisor;
	*v_out_den = v_frame_rate_den / divisor;
	return true;
}

QList<FrameInterpolator::BatchPlan>
FrameInterpolator::plan_batches(int v_input_frames, int v_multiplier,
								int v_batch_frames)
{
	QList<BatchPlan> plans;
	if (v_input_frames <= 0)
	{
		return plans;
	}
	const int multiplier = (v_multiplier > 0) ? v_multiplier : 1;
	const int batch_frames
		= (v_batch_frames > 0) ? v_batch_frames : k_default_batch_frames;

	int start = 0;
	while (start < v_input_frames)
	{
		// 非末批再带 1 帧重叠（下一批首帧）：RIFE 用它生成跨批边界的
		// 插值帧；末批没有下一帧，输入到结尾即可。
		const bool last_batch = (start + batch_frames >= v_input_frames - 1);
		BatchPlan plan;
		plan.m_start_frame = start;
		plan.m_input_frames
			= last_batch ? (v_input_frames - start)
						 : qMin(batch_frames + 1, v_input_frames - start);
		plan.m_target_frames
			= target_frame_count(plan.m_input_frames, multiplier);
		plan.m_last_batch = last_batch;
		// 非首批：第一个输出是上一批的末输入帧（与上一批末帧重复），丢弃；
		// 非末批：末尾（倍数-1）帧是「末帧重复」，丢弃；末批保留全部。
		plan.m_keep_first = (plans.isEmpty()) ? 0 : 1;
		const int tail_drop = last_batch ? 0 : (multiplier - 1);
		plan.m_keep_frames
			= plan.m_target_frames - plan.m_keep_first - tail_drop;
		if (plan.m_input_frames < 2 || plan.m_keep_frames <= 0)
		{
			// 规划不变量被破坏（正常输入不会发生）：返回空计划让调用方报错，
			// 而不是把半批坏数据送入引擎。
			plans.clear();
			return plans;
		}
		plans.append(plan);
		if (last_batch)
		{
			break;
		}
		start += batch_frames;
	}
	return plans;
}

int
FrameInterpolator::batched_frame_count(int v_input_frames, int v_multiplier,
									   int v_batch_frames)
{
	int total = 0;
	for (const BatchPlan &plan :
		 plan_batches(v_input_frames, v_multiplier, v_batch_frames))
	{
		total += plan.m_keep_frames;
	}
	return total;
}

QList<FrameInterpolator::SceneHoldPair>
FrameInterpolator::scene_hold_pairs(int v_input_frames, int v_multiplier,
									const QList<int> &v_scene_cuts)
{
	QList<SceneHoldPair> pairs;
	// 1 帧没有相邻帧对，倍数 1 没有插值帧：都不需要替换。
	if (v_input_frames <= 1 || v_multiplier <= 1)
	{
		return pairs;
	}

	// 排序去重：调用方可能传入未排序 / 重复 cuts（例如多段视频合并后的
	// 下标拼接），纯函数自己保证不重复输出替换对。
	QList<int> cuts = v_scene_cuts;
	std::sort(cuts.begin(), cuts.end());
	cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());

	for (const int cut : cuts)
	{
		// 合法 cut：第 cut 帧与第 cut+1 帧之间有切换 ⇒ 0 <= cut <= N-2；
		// 末帧 cut（cut = N-1）没有后继帧，越界 / 负值同样忽略。
		if (cut < 0 || cut > v_input_frames - 2)
		{
			continue;
		}
		const int source = cut * v_multiplier;
		for (int offset = 1; offset < v_multiplier; ++offset)
		{
			SceneHoldPair pair;
			pair.m_source = source;
			pair.m_destination = source + offset;
			pairs.append(pair);
		}
	}
	return pairs;
}

FrameInterpolator::Result
FrameInterpolator::run(const QString &v_executable, const Options &v_options)
{
	Result result;

	// ------------------------------------------------------------------
	// 1) 前置校验：全部在启动引擎前完成，错误原因可直接展示给用户
	// ------------------------------------------------------------------
	if (v_executable.trimmed().isEmpty())
	{
		result.m_error = translate("未指定插帧引擎可执行文件");
		return result;
	}
	const QFileInfo executable_info(QDir::cleanPath(v_executable));
	if (!executable_info.isFile())
	{
		result.m_error = translate("找不到插帧引擎可执行文件：%1")
							 .arg(executable_info.absoluteFilePath());
		return result;
	}
	if (!executable_info.isExecutable())
	{
		// 与超分引擎一致：Linux 上随包引擎是 Windows PE，提前给出明确原因。
		result.m_error = translate("插帧引擎不可执行（当前平台无法运行）：%1")
							 .arg(executable_info.absoluteFilePath());
		return result;
	}

	if (v_options.m_input_dir.trimmed().isEmpty())
	{
		result.m_error = translate("插帧输入帧目录为空");
		return result;
	}
	const QString input_dir_path = QDir::cleanPath(v_options.m_input_dir);
	if (!QFileInfo(input_dir_path).isDir())
	{
		result.m_error
			= translate("插帧输入帧目录不存在：%1").arg(input_dir_path);
		return result;
	}

	if (v_options.m_output_dir.trimmed().isEmpty())
	{
		result.m_error = translate("插帧输出帧目录为空");
		return result;
	}
	const QString output_dir_path = QDir::cleanPath(v_options.m_output_dir);
	if (!QDir().mkpath(output_dir_path))
	{
		result.m_error
			= translate("无法创建插帧输出目录：%1").arg(output_dir_path);
		return result;
	}

	if (!v_options.m_model_dir.trimmed().isEmpty()
		&& !QFileInfo(QDir::cleanPath(v_options.m_model_dir)).isDir())
	{
		result.m_error = translate("插帧模型目录缺失：%1")
							 .arg(QDir::cleanPath(v_options.m_model_dir));
		return result;
	}

	if (v_options.m_multiplier < 1)
	{
		result.m_error = translate("插帧倍数非法（%1）：仅支持 2 倍 / 4 倍")
							 .arg(v_options.m_multiplier);
		return result;
	}

	// 输入帧序列：与 FrameDecoder / VideoEncoder 相同的 frame%08d.png 约定。
	const QStringList input_frames = MediaFrameSequence::list_frame_files(
		input_dir_path, QStringLiteral("frame"), QStringLiteral("png"));
	if (input_frames.isEmpty())
	{
		result.m_error = translate("插帧输入目录中没有可用帧（frame*.png）：%1")
							 .arg(input_dir_path);
		return result;
	}
	const int input_frame_count = static_cast<int>(input_frames.size());
	// RIFE 以相邻帧对为输入：1 帧视频无法插帧，明确报错而不是让引擎空跑。
	if (input_frame_count < 2)
	{
		result.m_error = translate("插帧至少需要 2 帧（当前只有 %1 帧）")
							 .arg(input_frame_count);
		return result;
	}

	// 输入帧尺寸必须一致（同一视频拆帧天然满足）；不一致时引擎会在推理阶段
	// 越界崩溃，这里提前用 PNG 头信息校验并给出可读原因。
	const QString first_frame_path
		= QDir(input_dir_path).filePath(input_frames.first());
	const QSize first_frame_size = QImageReader(first_frame_path).size();
	if (!first_frame_size.isValid())
	{
		result.m_error
			= translate("无法读取插帧输入帧：%1").arg(first_frame_path);
		return result;
	}
	for (const QString &frame_name : input_frames)
	{
		const QString frame_path = QDir(input_dir_path).filePath(frame_name);
		const QSize size = QImageReader(frame_path).size();
		if (!size.isValid())
		{
			result.m_error
				= translate("无法读取插帧输入帧：%1").arg(frame_path);
			return result;
		}
		if (size != first_frame_size)
		{
			result.m_error
				= translate("插帧输入帧尺寸不一致（%1 为 %2x%3，其余为 %4x%5）")
					  .arg(frame_name)
					  .arg(size.width())
					  .arg(size.height())
					  .arg(first_frame_size.width())
					  .arg(first_frame_size.height());
			return result;
		}
	}

	// ------------------------------------------------------------------
	// 2) 分批规划：50 帧/批 + 1 帧重叠（A-8 加固扩展到插帧）
	//
	// 单批（输入 <= 批大小+1 帧）时计划只有一批、保留全部产物，执行参数与
	// 未分批时逐字节一致；多批时每批一个独立引擎进程，由 ExeRunner 全局
	// 串行 gate 保证批间冷却。
	// ------------------------------------------------------------------
	const int multiplier
		= (v_options.m_multiplier > 0) ? v_options.m_multiplier : 1;
	QList<BatchPlan> batches = plan_batches(input_frame_count, multiplier);
	if (batches.isEmpty())
	{
		result.m_error = translate("插帧分批规划失败（输入 %1 帧 / 倍数 %2）")
							 .arg(input_frame_count)
							 .arg(multiplier);
		return result;
	}
	const int computed_target
		= batched_frame_count(input_frame_count, multiplier);
	int target_frames = computed_target;
	if (v_options.m_expected_frames > 0
		&& v_options.m_expected_frames != computed_target)
	{
		if (batches.size() == 1)
		{
			// 单批保留改造前语义：不静默改写调用方期望，按调用方给出的目标
			// 帧数执行，产物仍严格校验。
			batches[0].m_target_frames = v_options.m_expected_frames;
			batches[0].m_keep_first = 0;
			batches[0].m_keep_frames = v_options.m_expected_frames;
			target_frames = v_options.m_expected_frames;
			LOG_WARNING(
				QStringLiteral(
					"Interpolation expected frames (%1) != input frames (%2) x "
					"multiplier (%3); using expected frames")
					.arg(v_options.m_expected_frames)
					.arg(input_frame_count)
					.arg(multiplier));
		}
		else
		{
			// 多批时每批 -n 由 BatchPlan 推导（本批输入帧数×倍数），无法按
			// 任意期望总帧数改写：按规划总数执行并告警。
			LOG_WARNING(
				QStringLiteral(
					"Interpolation batched mode (%1 batches) ignores expected "
					"frames %2 != input frames (%3) x multiplier (%4); using "
					"%5")
					.arg(batches.size())
					.arg(v_options.m_expected_frames)
					.arg(input_frame_count)
					.arg(multiplier)
					.arg(target_frames));
		}
	}
	if (target_frames <= 0)
	{
		result.m_error = translate("插帧目标帧数非法：%1").arg(target_frames);
		return result;
	}

	// 输出目录由调用方独占（视频管线用 QTemporaryDir 子目录）：清掉旧 PNG，
	// 保证失败重试 / 重复调用幂等，不会把上一轮半成品混进产物。
	QString clear_error;
	if (!clear_output_png_files(output_dir_path, &clear_error))
	{
		result.m_error = clear_error;
		return result;
	}

	// 分批工作目录放在输出目录内的隐藏子目录：与最终产物同一卷，拼接重命名
	// 不会跨卷失败；函数返回（成功 / 失败 / 取消）时由 guard 递归清理。
	const QString batches_root
		= QDir(output_dir_path)
			  .filePath(QStringLiteral(".resr-interp-batches"));
	QDir(batches_root).removeRecursively();
	struct BatchesRootGuard
	{
		QString m_path;
		~BatchesRootGuard()
		{
			QDir(m_path).removeRecursively();
		}
	} batches_guard{ batches_root };
	Q_UNUSED(batches_guard);

	report_progress(m_progress_callback, 0, target_frames);
	LOG_INFO(QStringLiteral("RIFE interpolation: %1 frame(s), x%2 -> target %3 "
							"frame(s) in %4 batch(es) of <= %5 frame(s), "
							"model=%6")
				 .arg(input_frame_count)
				 .arg(multiplier)
				 .arg(target_frames)
				 .arg(batches.size())
				 .arg(k_default_batch_frames)
				 .arg(v_options.m_model_dir));

	// 单批引擎执行：阻塞等待进程结束，期间由 250ms 定时器轮询取消 / 暂停并
	// 估算进度（引擎 stderr 只有 GPU 枚举信息，没有百分比）。进度按「已拼接
	// 到输出目录的帧数 + 本批已产出且将要保留的帧数」估算。
	const auto run_engine_once
		= [this, &executable_info, &v_options, target_frames](
			  const QString &v_batch_input_dir,
			  const QString &v_batch_output_dir, const BatchPlan &v_plan,
			  int v_frames_before, bool v_safe_retry) -> EngineAttempt
	{
		EngineAttempt attempt;
		ExeRunner runner;
		QEventLoop loop;
		bool termination_received = false;

		QObject::connect(&runner, &ExeRunner::finished, &loop,
						 [&attempt, &loop, &termination_received](
							 bool v_process_ok, int v_exit_code,
							 const QStringList &v_failures)
						 {
							 attempt.m_process_ok = v_process_ok;
							 attempt.m_exit_code = v_exit_code;
							 attempt.m_failures = v_failures;
							 termination_received = true;
							 loop.quit();
						 });
		QObject::connect(
			&runner, &ExeRunner::start_failed, &loop,
			[&attempt, &loop, &termination_received](const QString &v_error)
			{
				if (!v_error.isEmpty())
				{
					attempt.m_failures << v_error;
				}
				termination_received = true;
				loop.quit();
			});
		QObject::connect(
			&runner, &ExeRunner::stopped, &loop,
			[&attempt, &loop, &termination_received]()
			{
				attempt.m_cancelled = true;
				termination_received = true;
				loop.quit();
			},
			Qt::DirectConnection);

		QTimer control_timer;
		control_timer.setInterval(K_PROGRESS_POLL_INTERVAL_MS);
		QObject::connect(&control_timer, &QTimer::timeout, &runner,
						 [this, &runner, &attempt, &v_batch_output_dir, &v_plan,
						  v_frames_before, target_frames]()
						 {
							 // 取消优先：立即终止引擎进程（ExeRunner::stop 同步等待退出并
							 // 清理进程树 / Job Object），随后由 stopped 信号结束等待。
							 if (m_cancel_checker && m_cancel_checker())
							 {
								 attempt.m_cancelled = true;
								 runner.stop();
								 return;
							 }
							 // 暂停 / 恢复：与超分阶段一致，挂起 / 恢复引擎进程树。
							 if (m_pause_checker && m_pause_checker())
							 {
								 if (runner.state() == ProcessState::RUNNING)
								 {
									 runner.pause();
								 }
							 }
							 else if (runner.state() == ProcessState::PAUSED)
							 {
								 runner.resume();
							 }
							 report_progress(m_progress_callback,
											 v_frames_before
												 + qMin(count_written_frames(
															v_batch_output_dir),
														v_plan.m_keep_frames),
											 target_frames);
						 });
		control_timer.start();

		// 参数统一由 ExeCommand 构造：rife 的 `-n` 是目标输出总帧数（不是
		// 倍数），本批 -n = 本批输入帧数 × 倍数。旧模型（anime/HD/UHD）不
		// 支持 -n，传 0 让参数构造省略该选项，按引擎默认 ×2 输出（调用方已
		// 保证此时倍数为 2，本批产物帧数校验仍按输入×倍数进行）。
		// 输出保持 `-f png`（引擎按 %08d.png 命名），拼接阶段再统一重命名为
		// frame%08d.png。
		const int batch_target_frames = v_options.m_custom_frame_count
											? v_plan.m_target_frames
											: 0;
		const QStringList arguments = ExeCommand::interpolate_arguments(
			v_batch_input_dir, v_batch_output_dir, batch_target_frames,
			v_options.m_gpu_device, v_options.m_tta, v_options.m_thread_count,
			v_options.m_model_dir, v_safe_retry);

		runner.start(executable_info.absoluteFilePath(), arguments);
		// start() 在极端情况下会同步发 start_failed/finished：此时不能再进
		// 事件循环，否则永远等不到第二次终止信号。
		if (!termination_received)
		{
			loop.exec();
		}
		control_timer.stop();
		report_progress(m_progress_callback,
						v_frames_before
							+ qMin(count_written_frames(v_batch_output_dir),
								   v_plan.m_keep_frames),
						target_frames);
		return attempt;
	};

	// ------------------------------------------------------------------
	// 3) 逐批阻塞执行 + 拼接：每批失败（异常退出 / 帧数不符 / 损坏帧）时用
	//    安全参数重试一次；拼接按 BatchPlan 的保留区间把产物重命名为
	//    FrameDecoder / VideoEncoder 兼容的 frame%08d.png。
	// ------------------------------------------------------------------
	QElapsedTimer elapsed_timer;
	elapsed_timer.start();
	int frames_merged = 0;

	for (int batch_index = 0; batch_index < batches.size(); ++batch_index)
	{
		const BatchPlan &plan = batches.at(batch_index);
		if (m_cancel_checker && m_cancel_checker())
		{
			result.m_error = translate("插帧已取消");
			result.m_frames_written = frames_merged;
			LOG_INFO(QStringLiteral("RIFE interpolation cancelled"));
			return result;
		}

		const QString batch_input_dir
			= QDir(batches_root)
				  .filePath(QStringLiteral("in-%1").arg(batch_index));
		const QString batch_output_dir
			= QDir(batches_root)
				  .filePath(QStringLiteral("out-%1").arg(batch_index));
		if (!QDir().mkpath(batch_input_dir) || !QDir().mkpath(batch_output_dir))
		{
			result.m_error
				= translate("无法创建插帧分批临时目录：%1").arg(batches_root);
			result.m_frames_written = frames_merged;
			return result;
		}

		// 复制本批输入帧（重叠帧两批各存一份）：引擎只吃批内目录，且目录里
		// 只能有本批帧，否则 -n 的目标帧数语义会被多余帧打乱。
		for (int offset = 0; offset < plan.m_input_frames; ++offset)
		{
			const QString frame_name
				= input_frames.at(plan.m_start_frame + offset);
			const QString source_path
				= QDir(input_dir_path).filePath(frame_name);
			if (!QFile::copy(source_path,
							 QDir(batch_input_dir).filePath(frame_name)))
			{
				result.m_error
					= translate("复制插帧输入帧失败：%1").arg(source_path);
				result.m_frames_written = frames_merged;
				return result;
			}
		}

		if (batches.size() > 1)
		{
			LOG_INFO(QStringLiteral("RIFE batch %1/%2: input frames [%3, %4] "
									"(%5 frame(s)), -n %6")
						 .arg(batch_index + 1)
						 .arg(batches.size())
						 .arg(plan.m_start_frame)
						 .arg(plan.m_start_frame + plan.m_input_frames - 1)
						 .arg(plan.m_input_frames)
						 .arg(plan.m_target_frames));
		}

		EngineAttempt attempt;
		bool batch_retried = false;
		bool batch_ok = false;
		QString failure_reason;
		for (int attempt_index = 0;
			 attempt_index < K_MAX_INTERPOLATION_ATTEMPTS; ++attempt_index)
		{
			if (attempt_index > 0)
			{
				batch_retried = true;
				// 清理本批上一次的半成品（保留批输入帧），进度回本批起点。
				QString cleanup_error;
				if (!clear_output_png_files(batch_output_dir, &cleanup_error))
				{
					result.m_error = cleanup_error;
					result.m_frames_written = frames_merged;
					return result;
				}
				report_progress(m_progress_callback, frames_merged,
								target_frames);
			}

			attempt = run_engine_once(batch_input_dir, batch_output_dir, plan,
									  frames_merged, attempt_index > 0);
			const int written = count_written_frames(batch_output_dir);

			// 取消：不再重试，错误文案由调用方按「已取消」处理。
			if (attempt.m_cancelled || (m_cancel_checker && m_cancel_checker()))
			{
				result.m_error = translate("插帧已取消");
				result.m_frames_written = frames_merged + written;
				LOG_INFO(QStringLiteral("RIFE interpolation cancelled"));
				return result;
			}

			// 成功判定：进程正常退出 + 无失败标记 + 产物帧数达标 + 无坏帧。
			const int file_count = output_png_files(batch_output_dir).size();
			const bool count_ok = (file_count == plan.m_target_frames)
								  && (written == plan.m_target_frames);
			if (attempt.m_process_ok && attempt.m_failures.isEmpty()
				&& count_ok)
			{
				batch_ok = true;
				break;
			}

			// 组装本次失败原因（与未分批时同一套文案，便于用户理解）。
			failure_reason.clear();
			if (!attempt.m_process_ok)
			{
				if (!attempt.m_failures.isEmpty())
				{
					failure_reason = attempt.m_failures.first();
				}
				else
				{
					failure_reason = translate("插帧引擎异常退出（退出码 %1）")
										 .arg(attempt.m_exit_code);
				}
			}
			else if (!attempt.m_failures.isEmpty())
			{
				failure_reason = attempt.m_failures.first();
			}
			else if (!count_ok)
			{
				if (file_count == plan.m_target_frames
					&& written < plan.m_target_frames)
				{
					failure_reason
						= translate("插帧产物存在 0 字节损坏帧（%1 帧）")
							  .arg(plan.m_target_frames - written);
				}
				else
				{
					failure_reason
						= translate("插帧产物帧数不符（期望 %1 帧，实际 %2 "
									"帧，退出码 %3）")
							  .arg(plan.m_target_frames)
							  .arg(written)
							  .arg(attempt.m_exit_code);
				}
			}
			else
			{
				failure_reason = translate("插帧失败（未知原因）");
			}

			LOG_WARNING(
				QStringLiteral("RIFE interpolation attempt %1/%2 failed "
							   "(batch %3/%4): %5")
					.arg(attempt_index + 1)
					.arg(K_MAX_INTERPOLATION_ATTEMPTS)
					.arg(batch_index + 1)
					.arg(batches.size())
					.arg(failure_reason));
		}

		if (!batch_ok)
		{
			QString reason = failure_reason;
			if (batch_retried)
			{
				reason = translate("插帧引擎异常，已用安全参数重试仍失败（%1）")
							 .arg(reason);
			}
			if (batches.size() > 1)
			{
				reason = translate("第 %1/%2 批：%3")
							 .arg(batch_index + 1)
							 .arg(batches.size())
							 .arg(reason);
			}
			result.m_error = reason;
			result.m_frames_written
				= frames_merged + count_written_frames(batch_output_dir);
			return result;
		}

		// 拼接：按 BatchPlan 的保留区间把本批产物按最终顺序重命名到输出目录
		// （批产物在子目录中，目标名不会与之冲突，无需两阶段重命名）。
		const QFileInfoList batch_outputs = output_png_files(batch_output_dir);
		for (int keep_offset = 0; keep_offset < plan.m_keep_frames;
			 ++keep_offset)
		{
			const int output_index = plan.m_keep_first + keep_offset;
			if (output_index < 0 || output_index >= batch_outputs.size())
			{
				result.m_error
					= translate("插帧分批产物帧数不足（第 %1 批：至少需要 "
								"%2 帧，实际 %3 帧）")
						  .arg(batch_index + 1)
						  .arg(plan.m_keep_first + plan.m_keep_frames)
						  .arg(batch_outputs.size());
				result.m_frames_written = frames_merged;
				return result;
			}
			const QString source_path
				= batch_outputs.at(output_index).absoluteFilePath();
			const QString target_path
				= QDir(output_dir_path)
					  .filePath(MediaFrameSequence::frame_file_name(
						  QStringLiteral("frame"), QStringLiteral("png"),
						  frames_merged + keep_offset + 1));
			if (!QFile::rename(source_path, target_path))
			{
				result.m_error
					= translate("无法重命名插帧产物：%1").arg(source_path);
				result.m_frames_written = frames_merged;
				return result;
			}
		}
		frames_merged += plan.m_keep_frames;
		report_progress(m_progress_callback, frames_merged, target_frames);

		QDir(batch_input_dir).removeRecursively();
		QDir(batch_output_dir).removeRecursively();
	}

	// ------------------------------------------------------------------
	// 4) 收尾校验：拼接总数 / 产物帧数 / 无 0 字节坏帧
	// ------------------------------------------------------------------
	const int written_total = count_written_frames(output_dir_path);
	if (frames_merged != target_frames
		|| output_png_files(output_dir_path).size() != target_frames
		|| written_total != target_frames)
	{
		result.m_error = translate("插帧产物帧数不符（期望 %1 帧，实际 %2 帧）")
							 .arg(target_frames)
							 .arg(written_total);
		result.m_frames_written = written_total;
		return result;
	}

	// ------------------------------------------------------------------
	// 5) 跨场景保持（可选，转场阈值 > 0 时调用方传入 cuts）：
	//    全部插帧完成、重命名为 frame%08d.png 之后，把切点后的插值帧替换为
	//    前一原始帧的拷贝（不增删帧，帧数数学不变）。分批拼接在此之前的
	//    步骤已完成，因此替换只作用于最终序列。
	// ------------------------------------------------------------------
	if (!v_options.m_scene_cuts.isEmpty())
	{
		const QList<SceneHoldPair> holds
			= scene_hold_pairs(input_frame_count, multiplier,
							   v_options.m_scene_cuts);
		if (!holds.isEmpty())
		{
			// 有效 cut 数 = 替换对 / 每个 cut 的插值帧数（>= 2 时成立）。
			const int valid_cuts
				= (multiplier > 1) ? holds.size() / (multiplier - 1) : 0;
			LOG_INFO(
				QStringLiteral("Applying scene holds: %1 frame(s) across %2 "
							   "cut(s)")
					.arg(holds.size())
					.arg(valid_cuts));
			for (const SceneHoldPair &hold : holds)
			{
				const QString source_path
					= QDir(output_dir_path)
						  .filePath(MediaFrameSequence::frame_file_name(
							  QStringLiteral("frame"), QStringLiteral("png"),
							  hold.m_source + 1));
				const QString target_path
					= QDir(output_dir_path)
						  .filePath(MediaFrameSequence::frame_file_name(
							  QStringLiteral("frame"), QStringLiteral("png"),
							  hold.m_destination + 1));
				// 理论不可达（scene_hold_pairs 已按输入帧数生成），防御
				// expected_frames 被调用方显式改写的非标准布局。
				if (hold.m_destination < 0
					|| hold.m_destination >= target_frames)
				{
					LOG_WARNING(
						QStringLiteral("Scene hold destination out of range: "
									   "%1 (target frames %2)")
							.arg(hold.m_destination)
							.arg(target_frames));
					continue;
				}
				if (!QFileInfo(source_path).isFile())
				{
					result.m_error = translate("场景保持源帧缺失：%1")
										 .arg(source_path);
					result.m_frames_written = frames_merged;
					return result;
				}
				// 覆盖已存在的目标帧：QFile::copy 目标存在会失败，先删后拷；
				// 删除 / 复制失败都必须报错，不能静默保留跨场景混合帧。
				if ((QFile::exists(target_path)
					 && !QFile::remove(target_path))
					|| !QFile::copy(source_path, target_path))
				{
					result.m_error = translate("场景保持帧复制失败：%1 -> %2")
										 .arg(source_path, target_path);
					result.m_frames_written = frames_merged;
					return result;
				}
			}
		}
	}

	result.m_ok = true;
	result.m_frames_written = target_frames;
	report_progress(m_progress_callback, target_frames, target_frames);
	LOG_INFO(QStringLiteral("RIFE interpolation finished: %1 -> %2 frame(s) "
							"in %3 batch(es) in %4 ms")
				 .arg(input_frame_count)
				 .arg(target_frames)
				 .arg(batches.size())
				 .arg(elapsed_timer.elapsed()));
	return result;
}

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

	// 目标输出帧数：调用方显式指定优先，否则按 输入帧数 × 倍数 计算。
	const int computed_target
		= target_frame_count(input_frame_count, v_options.m_multiplier);
	const int target_frames = (v_options.m_expected_frames > 0)
								  ? v_options.m_expected_frames
								  : computed_target;
	if (v_options.m_expected_frames > 0
		&& v_options.m_expected_frames != computed_target)
	{
		// 不静默改写调用方期望：按调用方给出的目标帧数执行，产物仍严格校验。
		LOG_WARNING(
			QStringLiteral(
				"Interpolation expected frames (%1) != input frames (%2) x "
				"multiplier (%3); using expected frames")
				.arg(v_options.m_expected_frames)
				.arg(input_frame_count)
				.arg(v_options.m_multiplier));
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

	report_progress(m_progress_callback, 0, target_frames);
	LOG_INFO(QStringLiteral("RIFE interpolation: %1 frame(s), x%2 -> target %3 "
							"frame(s), model=%4")
				 .arg(input_frame_count)
				 .arg(v_options.m_multiplier)
				 .arg(target_frames)
				 .arg(v_options.m_model_dir));

	// 单次引擎执行：阻塞等待进程结束，期间由 100/250ms 定时器轮询
	// 取消 / 暂停并估算进度（引擎 stderr 只有 GPU 枚举信息，没有百分比）。
	const auto run_engine_once
		= [this, &executable_info, &v_options, &input_dir_path,
		   &output_dir_path, target_frames](bool v_safe_retry) -> EngineAttempt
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
		QObject::connect(
			&control_timer, &QTimer::timeout, &runner,
			[this, &runner, &attempt, &output_dir_path, target_frames]()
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
								count_written_frames(output_dir_path),
								target_frames);
			});
		control_timer.start();

		// 参数统一由 ExeCommand 构造：rife 的 `-n` 是目标输出总帧数（不是
		// 倍数），契约第三参数即 target_frames。输出保持 `-f png`（引擎按
		// %08d.png 命名），产物在本类末尾统一重命名为 frame%08d.png。
		const QStringList arguments = ExeCommand::interpolate_arguments(
			input_dir_path, output_dir_path, target_frames,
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
						count_written_frames(output_dir_path), target_frames);
		return attempt;
	};

	// ------------------------------------------------------------------
	// 2) 阻塞执行：失败（异常退出 / 帧数不符 / 损坏帧）时用安全参数重试一次
	// ------------------------------------------------------------------
	QElapsedTimer elapsed_timer;
	elapsed_timer.start();
	EngineAttempt attempt;
	bool succeeded = false;
	QString failure_reason;
	bool retried = false;

	for (int attempt_index = 0; attempt_index < K_MAX_INTERPOLATION_ATTEMPTS;
		 ++attempt_index)
	{
		if (attempt_index > 0)
		{
			retried = true;
			// 清理上一次的半成品（保留输入帧），进度回到插帧阶段起点。
			QString cleanup_error;
			if (!clear_output_png_files(output_dir_path, &cleanup_error))
			{
				result.m_error = cleanup_error;
				return result;
			}
			report_progress(m_progress_callback, 0, target_frames);
		}

		attempt = run_engine_once(attempt_index > 0);
		const int written = count_written_frames(output_dir_path);

		// 取消：不再重试，错误文案由调用方按「已取消」处理。
		if (attempt.m_cancelled || (m_cancel_checker && m_cancel_checker()))
		{
			result.m_error = translate("插帧已取消");
			result.m_frames_written = written;
			LOG_INFO(QStringLiteral("RIFE interpolation cancelled"));
			return result;
		}

		// 成功判定：进程正常退出 + 无失败标记 + 产物帧数达标 + 无 0 字节坏帧。
		const int file_count = output_png_files(output_dir_path).size();
		const bool count_ok
			= (file_count == target_frames) && (written == target_frames);
		if (attempt.m_process_ok && attempt.m_failures.isEmpty() && count_ok)
		{
			succeeded = true;
			break;
		}

		// 组装本次失败原因（供重试提示 / 最终用户可见错误使用）。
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
			if (file_count == target_frames && written < target_frames)
			{
				failure_reason = translate("插帧产物存在 0 字节损坏帧（%1 帧）")
									 .arg(target_frames - written);
			}
			else
			{
				failure_reason
					= translate("插帧产物帧数不符（期望 %1 帧，实际 %2 帧，"
								"退出码 %3）")
						  .arg(target_frames)
						  .arg(written)
						  .arg(attempt.m_exit_code);
			}
		}
		else
		{
			failure_reason = translate("插帧失败（未知原因）");
		}

		LOG_WARNING(QStringLiteral("RIFE interpolation attempt %1/%2 failed: "
								   "%3")
						.arg(attempt_index + 1)
						.arg(K_MAX_INTERPOLATION_ATTEMPTS)
						.arg(failure_reason));
	}

	if (!succeeded)
	{
		if (retried)
		{
			result.m_error
				= translate("插帧引擎异常，已用安全参数重试仍失败（%1）")
					  .arg(failure_reason);
		}
		else
		{
			result.m_error = failure_reason;
		}
		result.m_frames_written = count_written_frames(output_dir_path);
		return result;
	}

	// ------------------------------------------------------------------
	// 3) 产物重命名为 FrameDecoder / VideoEncoder 兼容的 frame%08d.png
	// ------------------------------------------------------------------
	const QFileInfoList output_files = output_png_files(output_dir_path);
	if (output_files.size() != target_frames)
	{
		result.m_error = translate("插帧产物帧数不符（期望 %1 帧，实际 %2 帧）")
							 .arg(target_frames)
							 .arg(output_files.size());
		return result;
	}
	// 两阶段重命名：先改到中间名，再改成 frame%08d.png，避免目标名与其余
	// 源文件名偶然冲突（引擎 pattern 理论上只产生一种命名，这里做防御）。
	QStringList temporary_paths;
	temporary_paths.reserve(output_files.size());
	for (int index = 0; index < output_files.size(); ++index)
	{
		const QString temporary_path
			= QDir(output_dir_path)
				  .filePath(QStringLiteral(".resr-interp-%1").arg(index));
		if (!QFile::rename(output_files.at(index).absoluteFilePath(),
						   temporary_path))
		{
			result.m_error
				= translate("无法重命名插帧产物：%1")
					  .arg(output_files.at(index).absoluteFilePath());
			return result;
		}
		temporary_paths << temporary_path;
	}
	for (int index = 0; index < temporary_paths.size(); ++index)
	{
		const QString target_path
			= QDir(output_dir_path)
				  .filePath(MediaFrameSequence::frame_file_name(
					  QStringLiteral("frame"), QStringLiteral("png"),
					  index + 1));
		if (!QFile::rename(temporary_paths.at(index), target_path))
		{
			result.m_error = translate("无法重命名插帧产物：%1")
								 .arg(temporary_paths.at(index));
			return result;
		}
	}

	result.m_ok = true;
	result.m_frames_written = target_frames;
	report_progress(m_progress_callback, target_frames, target_frames);
	LOG_INFO(QStringLiteral("RIFE interpolation finished: %1 -> %2 frame(s) "
							"in %3 ms")
				 .arg(input_frame_count)
				 .arg(target_frames)
				 .arg(elapsed_timer.elapsed()));
	return result;
}

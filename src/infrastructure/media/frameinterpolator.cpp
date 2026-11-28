#include "frameinterpolator.h"

#include "exerunner.h"

#include <QDir>
#include <QFileInfo>
#include <QStringList>

#include <utility>

void
FrameInterpolator::set_progress_callback(std::function<void(int, int)> v_callback)
{
	m_progress_callback = std::move(v_callback);
}

void
FrameInterpolator::set_cancel_checker(std::function<bool()> v_checker)
{
	m_cancel_checker = std::move(v_checker);
}

FrameInterpolator::Result
FrameInterpolator::run(const QString &v_executable, const Options &v_options)
{
	// TODO(task-interp): 由插帧分支实现（执行 rife、进度估算、产物校验、取消）
	// 基线占位：明确失败而不是静默成功，避免调用方误判。
	Result result;
	result.m_ok = false;
	result.m_error = QStringLiteral("插帧执行器尚未实现");
	Q_UNUSED(v_executable);
	Q_UNUSED(v_options);
	return result;
}

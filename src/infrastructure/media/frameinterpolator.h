#ifndef FRAMEINTERPOLATOR_H
#define FRAMEINTERPOLATOR_H

// ============================================================================
// 基础设施层（媒体） - RIFE 插帧执行器
//
// 视频链路插帧阶段：把「输入 PNG 序列目录」插帧为「输出 PNG 序列目录」，
// 帧数按倍数增长（2 倍 / 4 倍）。底层调用 rife-ncnn-vulkan：
//   rife-ncnn-vulkan -i <in_dir> -o <out_dir> -n <multiplier> -f png
//                    -m <model_dir> [-g N] [-x] -j load:proc:save
//
// 设计要点：
//   - 与 VideoJobWorker 的引擎调用风格一致：阻塞执行 + 进度回调 + 取消轮询；
//   - 参数构造统一走 ExeCommand::interpolate_arguments()，本类只负责执行、
//     进度估算与产物数量校验；
//   - 返回 Result 而不是抛异常，失败原因可直接展示给用户。
// ============================================================================

#include "execommand.h"
#include "mediasettings.h"

#include <QString>

#include <functional>

class FrameInterpolator
{
  public:
	struct Options
	{
		QString m_input_dir;		 // 输入 PNG 序列目录（frame00000001.png ...）
		QString m_output_dir;		 // 输出 PNG 序列目录（必须已存在或可创建）
		QString m_model_dir;		 // bin/rife/rife-v4.6
		QString m_thread_count;		 // load:proc:save
		GPUDevice m_gpu_device = GPUDevice::AUTO;
		bool m_tta = false;
		int m_multiplier = 2;		 // 输出帧率倍数 2 / 4
		int m_expected_frames = 0;	 // 期望输出帧数（0 = 不校验）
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

	// 阻塞执行；v_executable 为 rife-ncnn-vulkan 绝对路径
	Result
	run(const QString &v_executable, const Options &v_options);

  private:
	std::function<void(int, int)> m_progress_callback;
	std::function<bool()> m_cancel_checker;
};

#endif // FRAMEINTERPOLATOR_H

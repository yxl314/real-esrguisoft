#ifndef EXERUNNER_H
#define EXERUNNER_H

// ============================================================================
// 基础设施层 - 外部可执行程序生命周期管理
//
// 职责单一：启动一个外部进程、按行解析合并输出、支持暂停 / 恢复 / 停止。
//   - stdout 与 stderr 合并（realesrgan 的进度与错误全部在 stderr）；
//   - 行缓冲解析交给 ExeOutputParser（进度百分比 / 失败标记）；
//   - Windows 下通过挂起进程树实现暂停，停止时递归终止子进程；
//   - **进程级全局串行**（TDR 加固，task-34）：同一进程内任意时刻最多一个
//     外部引擎进程；并发 start 进入异步待启动队列（不阻塞调用线程），上一个
//     进程结束到下一次真正启动之间至少间隔 K_ENGINE_COOLDOWN_MS；stop/析构
//     会取消队列，保证"停止后不再启动引擎"语义不回退；
//   - **跨进程全局串行**（T3，2026-11-28 NVIDIA 驱动事故根因修复）：在进程内
//     gate 之上叠加跨进程锁（Windows 命名互斥量 / POSIX flock 锁文件），保证
//     同一台机器同一用户会话内任意时刻最多一个引擎进程（跨 worktree / GUI
//     副本 / 测试进程）；拿不到跨进程锁时复用异步队列，每 250ms 非阻塞重试，
//     不阻塞调用线程 / UI；等待超过 2s 记 WARNING，并暴露静态诊断计数供日志
//     与测试观察。分工：闸门只做事前预防（阻止并行引擎），驱动挂死后的自愈由
//     常驻看门狗负责（tools/gpu-watchdog.ps1，见 docs/design/gpu-watchdog.md）；
//   - **孤儿进程清理**：Windows 用 Job Object（KILL_ON_JOB_CLOSE）把引擎及其
//     子进程纳入作业，退出/停止/析构/kill 超时时强制清理；POSIX 使用进程组 kill。
// 不负责输出产物校验（成功与否由模型层的 job 服务按产物判定）。
// ============================================================================

#include <QMutex>
#include <QObject>
#include <atomic>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>

#include "processstatus.h"

class ExeRunner : public QObject
{
	Q_OBJECT

  public:
	explicit ExeRunner(QObject *v_parent = nullptr);
	~ExeRunner() override;

	// 启动外部程序（每次 start 对应一次完整任务）。
	// 上一个进程尚未真正结束时拒绝启动，并通过 start_failed + finished(false)
	// 明确报告，而不是静默忽略（避免调用方一直等不到结果）。
	void
	start(const QString &v_program, const QStringList &v_arguments);
	void
	pause();
	void
	resume();
	void
	stop();

	ProcessState
	state() const;
	bool
	is_running() const;
	int
	progress() const;
	qint64
	process_id() const;
	// 最近一次运行中识别到的失败标记（引擎失败时退出码仍可能为 0）
	QStringList
	failures() const;

	// 跨进程引擎闸门诊断计数（T3）：供日志与测试观察跨进程互斥行为。
	// 计数为进程级静态量、原子读取；测试可在用例间 reset。
	struct CrossProcessGateDiagnostics
	{
		quint64 m_acquire_attempts = 0; // 尝试获取次数（含被其他进程占用）
		quint64 m_acquire_success = 0;	// 成功获取次数
		quint64 m_contention = 0;		// 因其他进程占用而失败的次数
		quint64 m_abandoned = 0;		// WAIT_ABANDONED 接管次数（前一个持锁
										// 进程异常退出，POSIX 为 0）
		quint64 m_retries = 0;			// 异步重试次数
		quint64 m_warnings = 0;			// 等待超过 2s 的警告次数
		quint64 m_total_wait_ms = 0;	// 累计等待毫秒（仅统计最终成功的等待）
		quint64 m_max_wait_ms = 0;		// 单次最长等待毫秒
		bool m_held = false;			// 本进程当前是否持有跨进程闸门
	};
	static CrossProcessGateDiagnostics
	cross_process_gate_diagnostics();
	static void
	reset_cross_process_gate_diagnostics();
	// 跨进程闸门标识：Windows 命名互斥量名 / POSIX 锁文件绝对路径。
	static QString
	cross_process_gate_name();
	// 本进程是否持有跨进程引擎闸门（诊断 / 测试用；跨进程实时性不保证）。
	static bool
	cross_process_gate_held();

  signals:
	void
	progress_changed(int v_percent);
	void
	current_file_changed(const QString &v_file_name);
	void
	state_changed(ProcessState v_state);
	// 进程结束：v_process_ok = 正常退出且退出码 0（产物仍需调用方校验）
	void
	finished(bool v_process_ok, int v_exit_code, const QStringList &v_failures);
	// 用户主动停止：正常中止，并非失败
	void
	stopped();
	// 启动失败（可执行文件不存在 / 无执行权限等）
	void
	start_failed(const QString &v_error);

  private slots:
	void
	on_process_started();
	void
	on_process_finished(int v_exit_code, QProcess::ExitStatus v_exit_status);
	void
	on_process_ready_read();
	void
	on_process_error_occurred(QProcess::ProcessError v_error);

  private:
	// 真正启动 QProcess（由 start() 直接调用，或由全局串行 gate 在冷却后调度）。
	void
	start_now(const QString &v_program, const QStringList &v_arguments);

	// 全局串行 gate（进程级静态状态，跨 ExeRunner 实例生效）。
	struct PendingStart
	{
		QPointer<ExeRunner> m_runner;
		QString m_program;
		QStringList m_arguments;
	};
	static bool
	try_begin_engine_or_queue(ExeRunner *v_runner, const QString &v_program,
							  const QStringList &v_arguments);
	static void
	dispatch_pending_engines();
	static void
	schedule_dispatch(qint64 v_delay_ms);
	static void
	release_global_gate();
	static void
	remove_pending_engine(ExeRunner *v_runner);
	// 释放本实例占用的 gate（幂等；进程结束 / 启动失败 / stop / 析构路径调用）。
	void
	release_engine_gate();

	// ---- 跨进程引擎闸门（T3，叠加在进程内 gate 之上）----
	//
	// 获取 / 释放顺序不变量（防止死锁与泄漏，改动时必须保持）：
	//   1. 获取方向：先拿进程内 gate（s_gate_mutex 保护），成功后再**非阻塞**
	//      尝试跨进程锁（WaitForSingleObject(0) / flock(LOCK_NB)）；跨进程锁
	//      拿不到时保留进程内 gate（防止本进程其他请求插队），进入异步重试
	//      （K_CROSS_PROCESS_RETRY_MS），绝不忙等、不阻塞调用线程 / UI；
	//   2. 释放方向：先归还跨进程锁、再清进程内 gate（release_global_gate 内
	//      同一次持锁完成）；跨进程锁只做非阻塞尝试，不存在"持有 A 等 B"的
	//      锁顺序死锁；
	//   3. 线程归属：Windows 互斥量按线程归属（ReleaseMutex 必须由获取线程
	//      调用），因此跨进程锁的获取与释放都发生在 ExeRunner 所属线程：
	//      start() 直接路径由调用线程获取，queued 调度由 queued lambda 在目标
	//      线程获取；进程结束（finished）、stop()、析构按 QObject 线程亲和性
	//      约定同样在该线程调用。检测到跨线程释放时记 ERROR 并保留锁（优先
	//      保证"跨进程最多一个引擎"的安全不变量，进程退出时由操作系统回收，
	//      下一个进程会收到 WAIT_ABANDONED）；
	//   4. 只归还已获取的层：进程内 gate 尚未获取（排队中）或跨进程锁尚未获取
	//      （等待中）的实例 stop()/析构时，绝不误释放另一层锁。
	static bool
	try_acquire_cross_process_gate();
	static void
	release_cross_process_gate();
	static void
	record_cross_process_wait_finished(qint64 v_wait_ms);
	static void
	log_cross_process_gate_degraded_once();
	// 进入"等待其他进程释放跨进程闸门"状态：保留进程内 gate，定时非阻塞重试。
	void
	begin_cross_process_wait(const QString &v_program,
							 const QStringList &v_arguments);
	// 定时器回调：非阻塞重试跨进程锁，成功后才真正启动 QProcess。
	void
	retry_cross_process_start(const QString &v_program,
							  const QStringList &v_arguments);
	// 两层 gate 都已就绪：重置状态、发出 RUNNING 并启动 QProcess。
	void
	launch_process(const QString &v_program, const QStringList &v_arguments);
	// 跨进程等待无法继续（没有事件循环可延迟重试）：归还 gate 并明确报失败，
	// 避免调用方一直等不到 finished / start_failed。
	void
	abort_cross_process_start(const QString &v_error_message);

	// 消费行缓冲；v_flush_partial 为 true 时把残留的半行也解析掉
	void
	consume_buffer(bool v_flush_partial);
	void
	emit_finished_once(bool v_process_ok, int v_exit_code,
					   const QStringList &v_failures);
	// 同步等待 QProcess 真正结束；超时返回 false（调用方决定如何收尾）。
	bool
	wait_for_finished(int v_timeout_ms);
	void
	reset_state();

#ifdef Q_OS_WIN
	QList<qint64>
	get_child_processes(qint64 v_parent_pid);
	bool
	suspend_process_tree(qint64 v_pid);
	bool
	resume_process_tree();
	void
	close_suspended_handles();
#endif

	// 相邻两次引擎进程结束 -> 下一次启动之间的最小冷却时间（TDR 加固）。
	static constexpr int K_ENGINE_COOLDOWN_MS = 500;

	static constexpr int K_SHUTDOWN_WAIT_MS = 5000;

	// 全局 gate 静态状态（定义在 exerunner.cpp）
	static bool s_gate_active;
	static qint64 s_last_engine_finish_ms;
	static QList<PendingStart> s_pending_starts;
	static QMutex s_gate_mutex;

	// 跨进程锁非阻塞重试间隔：另一进程占用引擎闸门时每 250ms 重试一次。
	static constexpr int K_CROSS_PROCESS_RETRY_MS = 250;
	// 等待跨进程锁超过该阈值记 WARNING（另一进程长时间使用引擎 / 可能挂死）。
	static constexpr qint64 K_CROSS_PROCESS_WARN_MS = 2000;

	// 跨进程 gate 静态状态（定义在 exerunner.cpp；原子量可跨线程读取）
	static std::atomic<bool> s_cross_gate_held;
	static std::atomic<quint64> s_cross_acquire_attempts;
	static std::atomic<quint64> s_cross_acquire_success;
	static std::atomic<quint64> s_cross_contention_count;
	static std::atomic<quint64> s_cross_abandoned_count;
	static std::atomic<quint64> s_cross_retry_count;
	static std::atomic<quint64> s_cross_warning_count;
	static std::atomic<quint64> s_cross_total_wait_ms;
	static std::atomic<quint64> s_cross_max_wait_ms;
	static std::atomic<bool> s_cross_degraded_warned;
#ifdef Q_OS_WIN
	// HANDLE 以 void* 保存，头文件不引入 <windows.h>。
	static void *s_cross_mutex_handle;
	// 获取跨进程互斥量的线程 id（Windows 互斥量按线程归属，释放必须同线程）。
	static unsigned long s_cross_mutex_owner_thread;
#else
	// POSIX 跨进程锁文件描述符（-1 表示尚未打开）。
	static int s_cross_lock_fd;
#endif

	QProcess *m_process;
	ProcessState m_state = ProcessState::IDLE;
	int m_progress = 0;
	QString m_current_file;
	QStringList m_failures;
	QString m_line_buffer;
	bool m_stopping = false;
	bool m_finished_emitted = false;
	// 本次任务已进入全局待启动队列（尚未真正 start）。
	// 跨线程访问（调用线程 / dispatch 定时器 / queued lambda），必须原子化。
	std::atomic<bool> m_queued_start{ false };
	// 本实例是否持有全局 gate（真正启动后为 true，进程结束/Canceled 后释放）。
	// 用 exchange(false) 归还，天然避免 stop/析构/迟到 lambda 的重复释放。
	std::atomic<bool> m_gate_acquired{ false };
	// 本实例已持有进程内 gate、正在异步等待跨进程锁（尚未真正启动 QProcess）。
	// 跨线程访问（获取线程 / 重试定时器 / stop / 析构），必须原子化。
	std::atomic<bool> m_cross_wait_active{ false };
	// 本轮跨进程等待开始时间（单调毫秒）与">2s 警告已记录"标记。
	std::atomic<qint64> m_cross_wait_start_ms{ 0 };
	std::atomic<bool> m_cross_wait_warned{ false };

#ifdef Q_OS_WIN
	QList<void *> m_suspended_handles;
	// Job Object 句柄（KILL_ON_JOB_CLOSE）：把引擎及其子进程纳入作业。
	void *m_job_handle = nullptr;
	void
	create_job_for_current_process();
	void
	terminate_job();
	void
	close_job();
#endif
};

#endif // EXERUNNER_H

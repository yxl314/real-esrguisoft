// 跨进程引擎互斥（T3）测试。
//
// 背景（2026-11-28 事故复盘）：ExeRunner 的「同一时刻最多一个引擎进程 +
// 500ms 冷却」是进程内静态状态，跨进程无效；多个测试进程/开发副本各自拉起
// Vulkan 引擎会打挂本机 NVIDIA 驱动（nvlddmkm 153 刷屏，见
// docs/design/agent-verification-rules.md）。
//
// 本文件覆盖：
//   1. 跨进程锁空闲时「获取即启动」；
//   2. 进程内排队顺序与 500ms 冷却不回退；
//   3. stop() / 析构 / queued 取消的锁归还（不泄漏、停止后不再启动）；
//   4. 跨进程占用时的异步重试、>2s WARNING 自检与最终放行；
//   5. worker 线程（queued 调度路径）下跨进程锁在目标线程获取/释放
//      （Windows 互斥量线程归属不变量）。
//
// 纪律：本测试不启动任何真实 AI 引擎（realesrgan/rife/realcugan/waifu2x/
// realsr）与软件本体；所有"引擎"都是本测试 exe 自己的 --fake-engine-sleep
// 假进程，或由第二份测试 exe（--hold-cross-gate）经真实 ExeRunner + 假进程
// 持有命名互斥。禁止设置 RESR_TEST_ENGINE=1。

#include "exerunner.h"

#include <QtTest/QtTest>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QProcess>
#include <QThread>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace
{

// 假引擎目标进程的等待时长（毫秒）。保证"够长以便观察持锁状态"，但不拖慢
// 默认 ctest（非引擎用例，见 docs/design/agent-verification-rules.md）。
constexpr int K_SHORT_ENGINE_MS = 800;
constexpr int K_MEDIUM_ENGINE_MS = 1200;
// 停止/析构用例里的"长任务"：远大于用例观察窗口，确保被 kill 而非自然结束。
constexpr int K_LONG_ENGINE_MS = 8000;
// 跨进程等待相关超时。
constexpr int K_START_TIMEOUT_MS = 20000;
constexpr int K_FINISH_TIMEOUT_MS = 30000;
constexpr int K_HOLDER_START_TIMEOUT_MS = 15000;

QString
test_executable_path()
{
	return QCoreApplication::applicationFilePath();
}

// 假引擎参数：本测试 exe 以 --fake-engine-sleep <ms> 启动，纯 sleep 后退出，
// 不加载任何模型 / GPU API。
QStringList
fake_engine_arguments(int v_sleep_ms)
{
	return { QStringLiteral("--fake-engine-sleep"),
			 QString::number(v_sleep_ms) };
}

// 等待 ExeRunner 真正拉起子进程（不阻塞事件循环：QTest::qWait 会处理事件）。
bool
wait_until_runner_started(ExeRunner &v_runner, int v_timeout_ms)
{
	QElapsedTimer timer;
	timer.start();
	while (v_runner.process_id() == 0 && timer.elapsed() < v_timeout_ms)
	{
		QTest::qWait(10);
	}
	return v_runner.process_id() != 0;
}

// 假引擎进程（--fake-engine-sleep）：只 sleep，不碰模型 / GPU / 引擎。
int
run_fake_engine(int v_sleep_ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(v_sleep_ms));
	return 0;
}

// 第二份测试进程的"持锁者"模式（--hold-cross-gate <ms>）：用真实 ExeRunner
// 启动一个假引擎进程，从而真正持有 Windows 命名互斥量 / POSIX 锁文件；假引擎
// 结束后释放并退出。GATE_HELD / GATE_RELEASED 标记供父测试进程同步。
int
run_cross_gate_holder(int v_hold_ms)
{
	ExeRunner runner;
	bool finished = false;
	bool start_failed = false;
	QObject::connect(&runner, &ExeRunner::finished,
					 [&finished](bool, int, const QStringList &)
					 { finished = true; });
	QObject::connect(&runner, &ExeRunner::start_failed,
					 [&start_failed](const QString &) { start_failed = true; });

	runner.start(test_executable_path(), fake_engine_arguments(v_hold_ms));

	QElapsedTimer timer;
	timer.start();
	while (runner.process_id() == 0 && !start_failed
		   && timer.elapsed() < K_HOLDER_START_TIMEOUT_MS)
	{
		QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
		QThread::msleep(5);
	}
	if (runner.process_id() == 0)
	{
		std::fprintf(stderr, "GATE_HELD_FAILED\n");
		std::fflush(stderr);
		return 2;
	}

	// 假引擎进程已启动 => 跨进程锁已由本进程持有。
	std::fprintf(stdout, "GATE_HELD\n");
	std::fflush(stdout);

	while (!finished && !start_failed
		   && timer.elapsed() < v_hold_ms + K_HOLDER_START_TIMEOUT_MS)
	{
		QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
		QThread::msleep(5);
	}
	std::fprintf(stdout, "GATE_RELEASED\n");
	std::fflush(stdout);
	return (finished || start_failed) ? 0 : 3;
}

// 等待子进程 stdout 出现指定标记（持有者进程的 GATE_HELD 等）。
bool
wait_for_output_marker(QProcess &v_process, const QString &v_marker,
					   int v_timeout_ms, QString &v_output)
{
	QElapsedTimer timer;
	timer.start();
	while (timer.elapsed() < v_timeout_ms)
	{
		v_output += QString::fromUtf8(v_process.readAllStandardOutput());
		if (v_output.contains(v_marker))
		{
			return true;
		}
		if (!v_process.waitForReadyRead(50))
		{
			if (v_process.state() == QProcess::NotRunning)
			{
				v_output
					+= QString::fromUtf8(v_process.readAllStandardOutput());
				return v_output.contains(v_marker);
			}
		}
	}
	v_output += QString::fromUtf8(v_process.readAllStandardOutput());
	return v_output.contains(v_marker);
}

// 跨进程持锁者进程的 RAII 包装：用例断言失败提前返回时也必须杀掉，
// 否则第二份进程会一直持有命名互斥量，影响后续用例（测试隔离）。
class CrossGateHolder
{
  public:
	~CrossGateHolder()
	{
		if (m_process.state() != QProcess::NotRunning)
		{
			m_process.kill();
			m_process.waitForFinished(5000);
		}
	}

	bool
	start(int v_hold_ms)
	{
		m_process.start(test_executable_path(),
						{ QStringLiteral("--hold-cross-gate"),
						  QString::number(v_hold_ms) });
		return m_process.waitForStarted(10000);
	}

	bool
	wait_held(int v_timeout_ms)
	{
		return wait_for_output_marker(m_process, QStringLiteral("GATE_HELD"),
									  v_timeout_ms, m_output);
	}

	bool
	wait_finished(int v_timeout_ms)
	{
		// QProcess::waitForFinished 对"已经结束"的进程返回 false，这里先判断
		// 状态，避免把"早已正常退出"误判为失败。
		if (m_process.state() != QProcess::NotRunning)
		{
			m_process.waitForFinished(v_timeout_ms);
		}
		m_output += QString::fromUtf8(m_process.readAllStandardOutput());
		return m_process.state() == QProcess::NotRunning;
	}

	bool
	finished_normally() const
	{
		return m_process.exitStatus() == QProcess::NormalExit
			   && m_process.exitCode() == 0;
	}

	QString
	output() const
	{
		return m_output;
	}

  private:
	QProcess m_process;
	QString m_output;
};

// worker 线程用例：复刻生产用法——worker 线程内创建 ExeRunner 并 start()。
// 当进程内 gate 被主线程占用时，请求经 dispatch 调度到本线程执行，跨进程锁
// 也必须在**本线程**获取 / 释放（Windows 命名互斥量按线程归属）。
class RunnerThread : public QThread
{
  public:
	explicit RunnerThread(int v_engine_ms) : m_engine_ms(v_engine_ms) {}

	void
	run() override
	{
		ExeRunner runner;
		QEventLoop loop;
		QObject::connect(&runner, &ExeRunner::finished, &loop,
						 [this, &loop](bool v_ok, int, const QStringList &)
						 {
							 m_ok.store(v_ok);
							 m_finished.store(true);
							 loop.quit();
						 });
		QObject::connect(&runner, &ExeRunner::start_failed, &loop,
						 [this, &loop](const QString &)
						 {
							 m_finished.store(true);
							 loop.quit();
						 });
		// 注意：worker 线程没有主线程的 in-process gate；此请求会被排队，
		// 由全局 dispatch 在冷却后授予 gate 并在本线程内真正启动。
		runner.start(test_executable_path(),
					 fake_engine_arguments(m_engine_ms));
		if (!m_finished.load())
		{
			loop.exec();
		}
	}

	std::atomic<bool> m_finished{ false };
	std::atomic<bool> m_ok{ false };

  private:
	int m_engine_ms;
};

} // namespace

class ExeRunnerGateTest : public QObject
{
	Q_OBJECT

  private slots:
	// 闸门标识 / 诊断计数的基础契约（纯逻辑，不启动进程）。
	void
	gate_identity_and_diagnostics_contract();

	// 1) 跨进程锁空闲：start() 同步获取即启动，进程运行期间持锁，结束后归还。
	void
	cross_gate_acquired_immediately_when_free();

	// 2) 进程内排队顺序与 500ms 冷却不回退：第二个请求排队，第一个结束后
	//    至少冷却约 500ms 才启动。
	void
	queued_requests_start_in_order_after_cooldown();

	// 3) stop() 运行中的引擎：锁归还，后续任务可以启动。
	void
	stop_releases_gate_for_next_runner();

	// 4) 析构兜底：引擎仍在运行时析构 ExeRunner，锁归还且子进程被清理。
	void
	destructor_releases_gate_while_running();

	// 5) queued 取消：排队中的请求 stop() 后永不启动，且不影响后续任务。
	void
	cancel_queued_request_releases_without_start();

	// 6) 跨进程占用：第二份进程持锁时异步重试（不阻塞调用线程），等待超过
	//    2s 记 WARNING，对方释放后最终放行。
	void
	cross_process_contention_retries_and_warns();

	// 7) 跨进程等待中 stop()：取消等待、归还进程内 gate，对方释放后也不再启动。
	void
	stop_cancels_cross_process_wait();

	// 8) 跨进程等待中析构：析构不得阻塞等待跨进程锁，且不泄漏进程内 gate。
	void
	destructor_cancels_cross_process_wait_without_blocking();

	// 9) worker 线程 queued 调度路径：跨进程锁在目标线程获取/释放，用完归还。
	void
	queued_dispatch_in_worker_thread_releases_cross_gate();
};

void
ExeRunnerGateTest::gate_identity_and_diagnostics_contract()
{
	QVERIFY(!ExeRunner::cross_process_gate_name().isEmpty());
#ifdef Q_OS_WIN
	QVERIFY2(ExeRunner::cross_process_gate_name().startsWith(
				 QStringLiteral("Local\\")),
			 "Windows 命名互斥应位于 Local\\ 会话命名空间");
#else
	QVERIFY(ExeRunner::cross_process_gate_name().contains(
		QStringLiteral("resr-engine-gate.lock")));
#endif

	QVERIFY(!ExeRunner::cross_process_gate_held());

	ExeRunner::reset_cross_process_gate_diagnostics();
	const ExeRunner::CrossProcessGateDiagnostics diagnostics
		= ExeRunner::cross_process_gate_diagnostics();
	QCOMPARE(diagnostics.m_acquire_attempts, quint64(0));
	QCOMPARE(diagnostics.m_acquire_success, quint64(0));
	QCOMPARE(diagnostics.m_contention, quint64(0));
	QCOMPARE(diagnostics.m_retries, quint64(0));
	QCOMPARE(diagnostics.m_warnings, quint64(0));
	QCOMPARE(diagnostics.m_total_wait_ms, quint64(0));
	QCOMPARE(diagnostics.m_held, false);
}

void
ExeRunnerGateTest::cross_gate_acquired_immediately_when_free()
{
	ExeRunner::reset_cross_process_gate_diagnostics();

	bool finished = false;
	bool process_ok = false;
	ExeRunner runner;
	QObject::connect(
		&runner, &ExeRunner::finished,
		[&finished, &process_ok](bool v_ok, int, const QStringList &)
		{
			process_ok = v_ok;
			finished = true;
		});

	runner.start(test_executable_path(),
				 fake_engine_arguments(K_MEDIUM_ENGINE_MS));

	// 跨进程锁空闲时 start() 内同步获取，因此返回时已持锁（无 250ms 重试）。
	QVERIFY2(ExeRunner::cross_process_gate_held(),
			 "跨进程锁空闲时 start() 应立即持锁");
	const ExeRunner::CrossProcessGateDiagnostics acquired
		= ExeRunner::cross_process_gate_diagnostics();
	QCOMPARE(acquired.m_acquire_success, quint64(1));
	QCOMPARE(acquired.m_contention, quint64(0));

	QVERIFY(wait_until_runner_started(runner, K_START_TIMEOUT_MS));
	QVERIFY(ExeRunner::cross_process_gate_held());
	QTRY_VERIFY_WITH_TIMEOUT(finished, K_FINISH_TIMEOUT_MS);
	QVERIFY(process_ok);
	QVERIFY(!ExeRunner::cross_process_gate_held());
}

void
ExeRunnerGateTest::queued_requests_start_in_order_after_cooldown()
{
	ExeRunner first;
	ExeRunner second;
	bool first_done = false;
	bool second_done = false;
	bool first_ok = false;
	bool second_ok = false;
	QObject::connect(&first, &ExeRunner::finished,
					 [&](bool v_ok, int, const QStringList &)
					 {
						 first_ok = v_ok;
						 first_done = true;
					 });
	QObject::connect(&second, &ExeRunner::finished,
					 [&](bool v_ok, int, const QStringList &)
					 {
						 second_ok = v_ok;
						 second_done = true;
					 });

	first.start(test_executable_path(),
				fake_engine_arguments(K_MEDIUM_ENGINE_MS));
	QVERIFY(wait_until_runner_started(first, K_START_TIMEOUT_MS));

	// 第一个引擎运行期间：第二个请求必须进入异步队列（不阻塞、不并行启动）。
	second.start(test_executable_path(),
				 fake_engine_arguments(K_SHORT_ENGINE_MS));
	QTest::qWait(200);
	QCOMPARE(second.process_id(), qint64(0));
	QVERIFY(second.is_running());

	QTRY_VERIFY_WITH_TIMEOUT(first_done, K_FINISH_TIMEOUT_MS);
	QVERIFY(first_ok);

	// 冷却不变量：第一个结束后至少约 500ms 才真正启动第二个。
	QElapsedTimer cooldown;
	cooldown.start();
	QTRY_VERIFY_WITH_TIMEOUT(second.process_id() != 0, K_FINISH_TIMEOUT_MS);
	QVERIFY2(cooldown.elapsed() >= 400,
			 qPrintable(QStringLiteral("第二个引擎在冷却结束前启动：%1ms")
							.arg(cooldown.elapsed())));
	QTRY_VERIFY_WITH_TIMEOUT(second_done, K_FINISH_TIMEOUT_MS);
	QVERIFY(second_ok);
}

void
ExeRunnerGateTest::stop_releases_gate_for_next_runner()
{
	ExeRunner runner;
	runner.start(test_executable_path(),
				 fake_engine_arguments(K_LONG_ENGINE_MS));
	QVERIFY(wait_until_runner_started(runner, K_START_TIMEOUT_MS));
	QVERIFY(ExeRunner::cross_process_gate_held());

	int stopped_count = 0;
	QObject::connect(&runner, &ExeRunner::stopped,
					 [&stopped_count]() { ++stopped_count; });

	QElapsedTimer stop_timer;
	stop_timer.start();
	runner.stop();
	QCOMPARE(stopped_count, 1);
	QVERIFY2(stop_timer.elapsed() < 5000, "stop() 不应长时间阻塞");
	QVERIFY(!ExeRunner::cross_process_gate_held());

	// 锁已归还：后续任务（冷却后）可以正常启动并完成。
	bool next_done = false;
	bool next_ok = false;
	ExeRunner next;
	QObject::connect(&next, &ExeRunner::finished,
					 [&](bool v_ok, int, const QStringList &)
					 {
						 next_ok = v_ok;
						 next_done = true;
					 });
	next.start(test_executable_path(),
			   fake_engine_arguments(K_SHORT_ENGINE_MS));
	QTRY_VERIFY_WITH_TIMEOUT(next_done, K_FINISH_TIMEOUT_MS);
	QVERIFY(next_ok);
}

void
ExeRunnerGateTest::destructor_releases_gate_while_running()
{
	qint64 child_pid = 0;
	{
		ExeRunner runner;
		runner.start(test_executable_path(),
					 fake_engine_arguments(K_LONG_ENGINE_MS));
		QVERIFY(wait_until_runner_started(runner, K_START_TIMEOUT_MS));
		child_pid = runner.process_id();
		QVERIFY(child_pid != 0);
		QVERIFY(ExeRunner::cross_process_gate_held());
	} // 析构：stop + 回收子进程 + 归还两层 gate

	QVERIFY2(!ExeRunner::cross_process_gate_held(), "析构后跨进程锁必须归还");

	// 兜底验证：后续任务能启动（进程内 gate 也没有泄漏）。
	bool next_done = false;
	ExeRunner next;
	QObject::connect(&next, &ExeRunner::finished,
					 [&next_done](bool, int, const QStringList &)
					 { next_done = true; });
	next.start(test_executable_path(),
			   fake_engine_arguments(K_SHORT_ENGINE_MS));
	QTRY_VERIFY_WITH_TIMEOUT(next_done, K_FINISH_TIMEOUT_MS);
}

void
ExeRunnerGateTest::cancel_queued_request_releases_without_start()
{
	ExeRunner active;
	ExeRunner queued;
	bool active_done = false;
	bool queued_finished = false;
	int queued_stopped = 0;
	QObject::connect(&active, &ExeRunner::finished,
					 [&active_done](bool, int, const QStringList &)
					 { active_done = true; });
	QObject::connect(&queued, &ExeRunner::finished,
					 [&queued_finished](bool, int, const QStringList &)
					 { queued_finished = true; });
	QObject::connect(&queued, &ExeRunner::stopped,
					 [&queued_stopped]() { ++queued_stopped; });

	active.start(test_executable_path(),
				 fake_engine_arguments(K_MEDIUM_ENGINE_MS));
	QVERIFY(wait_until_runner_started(active, K_START_TIMEOUT_MS));

	queued.start(test_executable_path(),
				 fake_engine_arguments(K_SHORT_ENGINE_MS));
	QTest::qWait(100);
	QCOMPARE(queued.process_id(), qint64(0));

	queued.stop();
	QCOMPARE(queued_stopped, 1);
	QVERIFY(!queued.is_running());

	QTRY_VERIFY_WITH_TIMEOUT(active_done, K_FINISH_TIMEOUT_MS);
	// 冷却 + 至少一个 dispatch 周期后，取消的请求仍不得启动。
	QTest::qWait(1500);
	QCOMPARE(queued.process_id(), qint64(0));
	QVERIFY(!queued_finished);
}

void
ExeRunnerGateTest::cross_process_contention_retries_and_warns()
{
	// 第二份测试进程通过真实 ExeRunner 持有跨进程锁 4.5s。
	CrossGateHolder holder;
	QVERIFY(holder.start(4500));
	QVERIFY2(holder.wait_held(K_HOLDER_START_TIMEOUT_MS),
			 qPrintable(
				 QStringLiteral("持有者进程未就绪：%1").arg(holder.output())));

	ExeRunner::reset_cross_process_gate_diagnostics();
	bool finished = false;
	bool process_ok = false;
	ExeRunner runner;
	QObject::connect(
		&runner, &ExeRunner::finished,
		[&finished, &process_ok](bool v_ok, int, const QStringList &)
		{
			process_ok = v_ok;
			finished = true;
		});

	QElapsedTimer wait_timer;
	wait_timer.start();
	runner.start(test_executable_path(),
				 fake_engine_arguments(K_MEDIUM_ENGINE_MS));

	// 调用线程必须立即返回（start() 不阻塞等待跨进程锁）；等待期间引擎
	// 不得启动，且应已发生非阻塞重试（250ms 一次）。
	QVERIFY2(wait_timer.elapsed() < 1000, "start() 不应阻塞等待跨进程锁");
	QTest::qWait(1500);
	QCOMPARE(runner.process_id(), qint64(0));
	QVERIFY(!runner.cross_process_gate_held());
	const ExeRunner::CrossProcessGateDiagnostics waiting
		= ExeRunner::cross_process_gate_diagnostics();
	QVERIFY2(waiting.m_contention >= 1, "应记录到跨进程锁竞争");
	QVERIFY2(waiting.m_retries >= 1, "应发生异步重试");
	QCOMPARE(waiting.m_acquire_success, quint64(0));

	// 持有者释放后最终放行（等待 >2s => 必须有 WARNING 自检计数）。
	QTRY_VERIFY_WITH_TIMEOUT(runner.process_id() != 0, K_START_TIMEOUT_MS);
	const qint64 waited_ms = wait_timer.elapsed();
	QVERIFY2(
		waited_ms >= 2500,
		qPrintable(
			QStringLiteral("跨进程等待时间异常偏短：%1ms").arg(waited_ms)));
	const ExeRunner::CrossProcessGateDiagnostics acquired
		= ExeRunner::cross_process_gate_diagnostics();
	QVERIFY(acquired.m_acquire_success >= 1);
	QVERIFY2(acquired.m_total_wait_ms >= 2000,
			 "累计等待毫秒应反映 >2s 的跨进程等待");
	QVERIFY2(acquired.m_warnings >= 1,
			 "等待跨进程锁超过 2s 必须记录 WARNING 自检计数");

	QTRY_VERIFY_WITH_TIMEOUT(finished, K_FINISH_TIMEOUT_MS);
	QVERIFY(process_ok);
	QVERIFY2(
		holder.wait_finished(K_FINISH_TIMEOUT_MS),
		qPrintable(
			QStringLiteral("持有者进程未正常结束：%1").arg(holder.output())));
	QVERIFY2(
		holder.finished_normally(),
		qPrintable(
			QStringLiteral("持有者进程异常退出：%1").arg(holder.output())));
}

void
ExeRunnerGateTest::stop_cancels_cross_process_wait()
{
	CrossGateHolder holder;
	QVERIFY(holder.start(3500));
	QVERIFY2(holder.wait_held(K_HOLDER_START_TIMEOUT_MS),
			 qPrintable(
				 QStringLiteral("持有者进程未就绪：%1").arg(holder.output())));

	ExeRunner runner;
	bool finished = false;
	int stopped_count = 0;
	QObject::connect(&runner, &ExeRunner::finished,
					 [&finished](bool, int, const QStringList &)
					 { finished = true; });
	QObject::connect(&runner, &ExeRunner::stopped,
					 [&stopped_count]() { ++stopped_count; });

	runner.start(test_executable_path(),
				 fake_engine_arguments(K_MEDIUM_ENGINE_MS));
	QTest::qWait(900);
	QCOMPARE(runner.process_id(), qint64(0));
	QVERIFY(!runner.cross_process_gate_held());

	runner.stop();
	QCOMPARE(stopped_count, 1);
	QVERIFY(!runner.is_running());

	// 持有者释放后，被取消的请求连迟到定时器都不得再拉引擎。
	QVERIFY(holder.wait_finished(K_FINISH_TIMEOUT_MS));
	QTest::qWait(1200);
	QCOMPARE(runner.process_id(), qint64(0));
	QVERIFY(!finished);

	// 进程内 gate 已归还：后续任务可以正常启动并完成。
	bool next_done = false;
	ExeRunner next;
	QObject::connect(&next, &ExeRunner::finished,
					 [&next_done](bool, int, const QStringList &)
					 { next_done = true; });
	next.start(test_executable_path(),
			   fake_engine_arguments(K_SHORT_ENGINE_MS));
	QTRY_VERIFY_WITH_TIMEOUT(next_done, K_FINISH_TIMEOUT_MS);
}

void
ExeRunnerGateTest::destructor_cancels_cross_process_wait_without_blocking()
{
	CrossGateHolder holder;
	QVERIFY(holder.start(3500));
	QVERIFY2(holder.wait_held(K_HOLDER_START_TIMEOUT_MS),
			 qPrintable(
				 QStringLiteral("持有者进程未就绪：%1").arg(holder.output())));

	QElapsedTimer lifetime;
	lifetime.start();
	{
		ExeRunner runner;
		runner.start(test_executable_path(),
					 fake_engine_arguments(K_MEDIUM_ENGINE_MS));
		QTest::qWait(500);
		QCOMPARE(runner.process_id(), qint64(0));
		QVERIFY(!runner.cross_process_gate_held());
	} // 析构：不得同步等待跨进程锁（否则会阻塞约 3s 直到持有者释放）

	QVERIFY2(lifetime.elapsed() < 2500,
			 qPrintable(QStringLiteral("析构被跨进程等待阻塞：%1ms")
							.arg(lifetime.elapsed())));

	QVERIFY(holder.wait_finished(K_FINISH_TIMEOUT_MS));

	// 进程内 gate 已归还：后续任务可以正常启动并完成。
	bool next_done = false;
	ExeRunner next;
	QObject::connect(&next, &ExeRunner::finished,
					 [&next_done](bool, int, const QStringList &)
					 { next_done = true; });
	next.start(test_executable_path(),
			   fake_engine_arguments(K_SHORT_ENGINE_MS));
	QTRY_VERIFY_WITH_TIMEOUT(next_done, K_FINISH_TIMEOUT_MS);
}

void
ExeRunnerGateTest::queued_dispatch_in_worker_thread_releases_cross_gate()
{
	ExeRunner::reset_cross_process_gate_diagnostics();

	// 主线程先占住进程内 gate，强制 worker 线程的请求走 queued 调度路径。
	ExeRunner active;
	bool active_done = false;
	QObject::connect(&active, &ExeRunner::finished,
					 [&active_done](bool, int, const QStringList &)
					 { active_done = true; });
	active.start(test_executable_path(), fake_engine_arguments(1800));
	QVERIFY(wait_until_runner_started(active, K_START_TIMEOUT_MS));
	QVERIFY(ExeRunner::cross_process_gate_held());

	RunnerThread worker(1200);
	worker.start();

	QTRY_VERIFY_WITH_TIMEOUT(active_done, K_FINISH_TIMEOUT_MS);
	// worker 线程的 queued 启动会在冷却后由 dispatch 投递到该线程执行；
	// 跨进程锁必须在 worker 线程获取并在同一线程释放（Windows 互斥量语义）。
	QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), K_FINISH_TIMEOUT_MS);
	QVERIFY(worker.wait(5000));
	QVERIFY2(worker.m_finished.load(), "worker 线程的引擎任务未结束");
	QVERIFY2(worker.m_ok.load(), "worker 线程的假引擎应正常退出");
	QVERIFY2(!ExeRunner::cross_process_gate_held(),
			 "worker 线程结束后跨进程锁必须归还");

	// 锁真的归还了：主线程后续任务仍能启动（否则会永久排队）。
	bool final_done = false;
	bool final_ok = false;
	ExeRunner final_runner;
	QObject::connect(
		&final_runner, &ExeRunner::finished,
		[&final_done, &final_ok](bool v_ok, int, const QStringList &)
		{
			final_ok = v_ok;
			final_done = true;
		});
	final_runner.start(test_executable_path(),
					   fake_engine_arguments(K_SHORT_ENGINE_MS));
	QTRY_VERIFY_WITH_TIMEOUT(final_done, K_FINISH_TIMEOUT_MS);
	QVERIFY(final_ok);

	const ExeRunner::CrossProcessGateDiagnostics diagnostics
		= ExeRunner::cross_process_gate_diagnostics();
	QVERIFY2(diagnostics.m_acquire_success >= 3,
			 "主线程 active + worker + 后续任务应至少成功获取 3 次跨进程锁");
}

int
main(int argc, char *argv[])
{
	// 假引擎模式：不创建 QCoreApplication，纯 sleep 后退出。
	if (argc >= 3 && QByteArray(argv[1]) == "--fake-engine-sleep")
	{
		return run_fake_engine(QByteArray(argv[2]).toInt());
	}

	QCoreApplication app(argc, argv);

	// 跨进程锁持有者模式：由父测试进程用 QProcess 启动的第二份测试 exe。
	if (argc >= 3 && QByteArray(argv[1]) == "--hold-cross-gate")
	{
		return run_cross_gate_holder(QByteArray(argv[2]).toInt());
	}

	ExeRunnerGateTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "test_exerunner_gate.moc"

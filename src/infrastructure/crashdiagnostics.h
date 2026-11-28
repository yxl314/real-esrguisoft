#pragma once

// 崩溃防护与诊断（T4 主线，问题 1：软件启动不久后崩溃）
//
// 2026-11-28 现象（本机 WER/Application 日志取证）：软件本体从 Qt Creator 启动
// 约 2s 后在 GPP64.dll（GamePP 注入 overlay，版本 3.7.63.725，偏移 0x9e9c6）
// 内以 0xc0000005 崩溃；同一进程控制台输出先出现 GAMEPP-IPC-OVERLAY 共享内存/
// 信号量创建失败。
//
// 2026-11-28 补充取证（注入者与追溯注入）：
//   - 注入者是 GamePP 的 GPPPlatform.exe（...\GamePPSdk\1.2.1618.725\ 下的平台
//     进程）：只结束 GPPPlatform 而保留 GamePP 主程序时，本软件可存活 12s+；
//     GamePP 全部组件在运行时则约 2-3s 崩溃。
//   - 追溯注入：先启动本软件（存活），再手动启动 GPPPlatform.exe，已运行的本
//     软件会在 ~3s 内被注入并崩溃——注入并非只针对新进程。
//   - 崩溃进程模块列表同时含 d3d11.dll / dxgi.dll（Qt Multimedia 预览），疑似
//     GPP SDK 针对 D3D11 进程注入 overlay。
//
// 软件无法阻止第三方 DLL 在自身进程内访问违例，但可以：
//   1) 启动时检测已知第三方注入模块与注入者进程，给出「退出 GamePP（至少结束
//      GPPPlatform.exe）/ 以管理员身份运行 / 更新或卸载 GamePP」等可操作提示；
//   2) 装未处理异常过滤器，崩溃时落盘诊断信息（异常码、崩溃模块、模块列表、
//      崩溃时刻 GPP 相关进程快照、日志尾部），便于事后定位而不是只有 WER 的
//      模块名。
//
// 纯逻辑（匹配表 / 注入筛选 / 建议文案 / 文件名格式）必须可单测：测试中不加载
// 真实注入 DLL、不启动 GUI、不制造真实崩溃。设计说明见
// docs/design/crash-diagnostics.md。

#include <QDateTime>
#include <QString>
#include <QStringList>

namespace CrashDiagnostics
{

// 已知第三方注入/覆盖层模块「匹配模式」表（小写；支持通配符，见
// module_name_matches_pattern）：无通配 = 文件名全等，末尾 * = 前缀匹配，
// 开头 * = 后缀匹配，两端 * = 包含匹配。
// 当前表覆盖本机取证到的三类：GamePP（游戏加加）、GameViewer（网易远程）、
// VMware（mksSandbox 图形沙箱）。
QStringList
known_third_party_overlay_modules();

// 已知第三方注入「进程」匹配模式表（同样支持通配符，ASCII 小写）。
// 2026-11-28 补充取证：GamePP 的 GPPPlatform.exe 是持续注入者——只结束它而
// 保留 GamePP 主程序，本软件可存活 12s+；而重新启动 GPPPlatform.exe 会在 ~3s
// 内对「已经运行」的本软件追溯注入并导致崩溃。因此进程检测与模块检测同等重要。
QStringList
known_third_party_overlay_processes();

// 纯函数：进程名是否命中单个匹配模式（大小写不敏感；传入路径时只比较文件名）。
bool
module_name_matches_pattern(const QString &v_file_name,
							const QString &v_pattern);

// 从「正在运行的进程名列表」中筛出命中项（纯函数；大小写不敏感；按名称去重，
// 保留入参原始写法与顺序）。进程名通常带 .exe。
QStringList
detect_known_processes(const QStringList &v_running_process_names);

// 纯函数：命中进程所属产品名；未命中返回空串。
QString
process_product_name(const QString &v_process_name);

// 从已加载模块全路径列表中筛出命中项（大小写不敏感，仅比较文件名部分）。
// 纯函数：不访问系统状态。返回值保留入参中的原始文件名写法；按文件名去重
// （大小写不敏感），顺序与入参一致。
QStringList
detect_known_injections(const QStringList &v_loaded_module_paths);

// 纯函数：命中模块所属产品名（如 "GamePP（游戏加加）"）；未命中返回空串。
QString
injection_product_name(const QString &v_module_path);

// 针对命中项生成用户可读建议（中文，供 GUI/日志使用）；无命中返回空串。
// 纯函数：只依赖静态匹配表，不访问系统状态。
QString
injection_guidance(const QStringList &v_detected_modules);

// 同上，并额外考虑「正在运行的已知注入进程」（GamePP 注入者 GPPPlatform.exe
// 等）：即使它还没把 DLL 注入本进程，也应提示用户；文案包含三条可操作路径
// （退出 GamePP / 以管理员身份运行 / 更新或卸载 GamePP），并说明 GPPPlatform
// 对已运行进程的追溯注入行为。两者都为空时返回空串。
QString
injection_guidance(const QStringList &v_detected_modules,
				   const QStringList &v_detected_processes);

// 当前进程已加载模块全路径（Windows: Toolhelp32Snapshot 枚举模块；其它平台
// 返回空）。失败时返回空列表，不抛异常。
QStringList
loaded_module_paths();

// 当前系统正在运行的进程名（Windows: Toolhelp32Snapshot 枚举进程；其它平台
// 返回空）。用于检测"注入者已启动但尚未注入"的情形；失败时返回空列表。
QStringList
running_process_names();

// 纯函数：崩溃日志文件名，格式固定为 crash-yyyyMMdd-HHmmss.log。
// 使用传入 QDateTime 的本地字段（测试可用固定时间断言格式）。
QString
crash_log_file_name(const QDateTime &v_when);

// 纯函数：Windows 异常码的可读说明（中文）。未知码返回带十六进制码的兜底文案。
QString
exception_code_description(quint32 v_code);

// 安装崩溃句柄（Windows: SetUnhandledExceptionFilter + std::set_terminate；
// 其它平台: std::set_terminate 写 stderr 兜底）。幂等：重复调用只生效一次。
// 崩溃时写 <程序目录>/logs/crash-<时间戳>.log（异常码/地址/崩溃模块/已加载模块
// 清单并标出已知注入/最近日志尾部），然后让系统按未处理异常终止进程。
void
install_crash_handlers();

// 最近一次由崩溃句柄写出的诊断日志路径；未发生崩溃时为空。
QString
last_crash_log_path();

} // namespace CrashDiagnostics

#pragma once

// 崩溃防护与诊断（T4 主线，问题 1：软件启动不久后崩溃）
//
// 2026-11-28 现象：软件本体启动约 2s 后在 GPP64.dll（GamePP 注入 overlay）
// 内 0xc0000005 崩溃；同一进程日志同时出现 GAMEPP-IPC-OVERLAY 共享内存/信号量
// 创建失败。软件无法阻止第三方 DLL 在自身进程内访问违例，但可以：
//   1) 启动时检测已知第三方注入模块，给出「退出 GamePP/GameViewer 后重启」等
//      可操作提示；
//   2) 装未处理异常过滤器，崩溃时落盘诊断信息（异常码、模块列表、日志尾部），
//      便于事后定位而不是只有 WER 的模块名。
//
// 本文件为 T4 的实现骨架：纯逻辑必须可单测（不在测试里加载真实注入 DLL）。

#include <QString>
#include <QStringList>

namespace CrashDiagnostics
{

// 本机实测过的第三方注入/覆盖层模块名（小写匹配，含部分匹配）。
// 说明：GamePP 的 GPP64.dll 会在任意进程中加载并 hook；GameViewer 为网易
// 远程控制 SDK；mksSandbox 相关模块属于 VMware。
QStringList
known_third_party_overlay_modules();

// 从已加载模块全路径列表中筛出命中项（大小写不敏感，仅比较文件名部分）。
// 纯函数：不访问系统状态。
QStringList
detect_known_injections(const QStringList &v_loaded_module_paths);

// 针对命中项生成用户可读建议（中文，供 GUI/日志使用）；无命中返回空串。
QString
injection_guidance(const QStringList &v_detected_modules);

// 当前进程已加载模块全路径（Windows: 枚举模块；其它平台返回空）。
QStringList
loaded_module_paths();

// 安装未处理异常过滤器（Windows）/ 日志兜底（其它平台）。幂等。
// 崩溃日志写入 logs/crash-<时间戳>.log，返回该路径（失败返回空）。
void
install_crash_handlers();

// 最近一次安装后的崩溃日志路径（未发生崩溃时为空）。
QString
last_crash_log_path();

} // namespace CrashDiagnostics

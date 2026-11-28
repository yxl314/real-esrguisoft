// Windows 平台头文件必须早于 Qt 头文件：本文件统一用 Unicode（W）版 Win32 API，
// 而 Toolhelp32 的宽字符声明（Module32FirstW/Module32NextW、MODULEENTRY32W 的
// 完整定义）只在包含 <tlhelp32.h> 时已定义 UNICODE 才可见；若等 Qt 头文件先包含
// 了 <windows.h>，随后再定义 UNICODE 已来不及。
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

#include "crashdiagnostics.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>

namespace CrashDiagnostics
{

namespace
{

// ---------------------------------------------------------------------------
// 已知第三方注入 / 覆盖层模块匹配表
//
// 取证依据（2026-11-28 本机，只读扫描 + WER/Application 日志）：
//   - GamePP（游戏加加）SDK 1.2.1618.725 目录：
//       GPP64.dll（文件版本 3.7.63.725，WER 记录为 real-esrguisoft.exe 的
//       faulting module，偏移 0x9e9c6，异常 0xc0000005）、GPP32.dll、
//       GPP_VKLayer64.dll（Vulkan 隐式层）、GameTracker32/64.dll；
//   - GameViewer（网易远程）：C:\Program Files\Netease\GameViewer（含
//       GameViewerService / GameViewerServer 常驻进程）；
//   - VMware Workstation：C:\Program Files\VMware\VMware Workstation 下的
//       x64/mksSandbox.exe、x64/mksSandbox-debug.exe，其图形 hook 会进入宿主进程。
//
// pattern 必须是 ASCII 小写，支持通配（见 module_name_matches_pattern）：
//   无通配 = 文件名全等；末尾 * = 前缀；开头 * = 后缀；两端 * = 包含。
// product 为 UTF-8 中文，崩溃报告由 Win32 路径直接写盘，不经过 QString。
// ---------------------------------------------------------------------------
struct OverlayRule
{
	const char *m_pattern;
	const char *m_product;
};

constexpr OverlayRule kOverlayRules[] = {
	// GamePP（游戏加加）注入组件。
	{ "gpp64.dll", "GamePP（游戏加加）" },
	{ "gpp32.dll", "GamePP（游戏加加）" },
	{ "gpp_vklayer64.dll", "GamePP（游戏加加）" },
	{ "gametracker32.dll", "GamePP（游戏加加）" },
	{ "gametracker64.dll", "GamePP（游戏加加）" },
	// GameViewer（网易远程控制，前缀匹配覆盖其各版本注入 DLL）。
	{ "gameviewer*", "GameViewer（网易远程）" },
	// VMware 图形沙箱 / OpenGL hook（前缀匹配 mksSandbox*）。
	{ "mkssandbox*", "VMware（mksSandbox 图形沙箱）" },
};

// 按产品给出可操作处置建议（与 kOverlayRules 的 product 一一对应）。
// 说明：GamePP 的强制要求与关闭步骤在 injection_guidance() 中单独展开（见
// kGameppMandatoryNotice / kGameppCloseSteps），这里只保留其它产品。
struct ProductAdvice
{
	const char *m_product;
	const char *m_advice;
};

constexpr ProductAdvice kProductAdvices[] = {
	{ "GameViewer（网易远程）",
	  "退出 GameViewer 及其后台服务（GameViewerService / GameViewerServer）；"
	  "若仍崩溃，暂停其远程/串流功能或卸载后重试" },
	{ "VMware（mksSandbox 图形沙箱）",
	  "关闭正在运行的 VMware 虚拟机或退出 VMware Workstation；"
	  "mksSandbox 的图形 hook 会进入本进程，反复崩溃时先卸载或禁用 VMware 再重试" },
};

// ---------------------------------------------------------------------------
// 已知第三方「注入者进程」匹配表
//
// 2026-11-28 补充取证（lead 现场实验）：
//   - 注入者是 GamePP 的 GPPPlatform.exe（位于 %LOCALAPPDATA% 下的
//     GamePPSdk\1.2.1618.725 目录）。只结束 GPPPlatform、保留 GamePP 主程序
//     时，本软件可存活 12s+；GamePP 全部组件在运行时约 2-3s 崩溃。
//   - 追溯注入：先启动本软件（存活），再手动启动 GPPPlatform.exe，已运行的
//     本软件会在 ~3s 内被注入并崩溃——即它不只注入"新进程"。
// 因此即使尚未在模块列表中看到 GPP64.dll，只要注入者进程在运行也应告警。
// 进程表当前只覆盖 GamePP 注入者家族（GameViewer / VMware 仍由模块检测覆盖）。
// ---------------------------------------------------------------------------
struct ProcessRule
{
	const char *m_pattern;
	const char *m_product;
};

constexpr ProcessRule kProcessRules[] = {
	{ "gppplatform.exe", "GamePP（游戏加加）" },
	{ "gamepp.exe", "GamePP（游戏加加）" },
	{ "gamepplauncher.exe", "GamePP（游戏加加）" },
	// 本机 GamePPSdk 目录实测存在的注入/功能辅助进程。
	{ "injecthelper*.exe", "GamePP（游戏加加）" },
	{ "gppfeature*.exe", "GamePP（游戏加加）" },
};

/// GamePP 产品名（guidance 中单独展开强制要求）。
constexpr const char *kGameppProduct = "GamePP（游戏加加）";

// 用户决定（2026-11-28）：不再考虑与 GamePP 共存，用户指引必须是强制要求。
// 技术背景（管理员运行可能降低注入成功率等实验结论）只保留在设计文档，
// 不进入用户可见文案。
constexpr const char *kGameppMandatoryNotice
	= "【强制要求】使用本软件前必须完全退出 GamePP（游戏加加），包括其注入平台 "
	  "GPPPlatform.exe；GamePP 运行期间本软件会崩溃（启动后约 2-3 秒出现 "
	  "0xC0000005），不支持共存。";
constexpr const char *kGameppCloseSteps
	= "关闭步骤：1) 退出 GamePP 主程序（托盘图标右键退出）；2) 打开任务管理器"
	  "确认没有 GPPPlatform.exe / GamePP.exe 残留（有则结束进程）；3) 若它自动"
	  "重启，在「任务计划程序」禁用 GamePP 的登录自启任务（GamePlusPlus，指向 "
	  "GamePP.exe /start）并关闭 GamePP 设置里的开机自启，然后重启本软件。";

/// 通用兜底建议（模块未命中产品表时）。
constexpr const char *kUnknownProductAdvice
	= "在任务管理器 / 文件属性中确认该模块来源后，退出或卸载对应软件再重试";

constexpr quint32 kAccessViolation = 0xC0000005u;

/// 只取路径的文件名部分（同时接受 Windows 反斜杠与 POSIX 斜杠，便于跨平台测试）。
QString
file_name_part(const QString &v_path)
{
	QString name = v_path.trimmed();
	name.replace(QLatin1Char('\\'), QLatin1Char('/'));
	const qsizetype slash = name.lastIndexOf(QLatin1Char('/'));
	if (slash >= 0)
	{
		name = name.mid(slash + 1);
	}
	return name;
}

/// 已小写化的文件名是否命中已小写化的模式（语义与 module_name_matches_pattern 一致）。
bool
matches_lower_name(const QString &v_name_lower, const QString &v_pattern_lower)
{
	if (v_name_lower.isEmpty() || v_pattern_lower.isEmpty())
	{
		return false;
	}
	bool prefix = false;
	bool suffix = false;
	QString core = v_pattern_lower;
	if (core.startsWith(QLatin1Char('*')))
	{
		suffix = true;
		core.remove(0, 1);
	}
	if (core.endsWith(QLatin1Char('*')))
	{
		prefix = true;
		core.chop(1);
	}
	// 仅由通配符组成的模式（如 "*"）不命中任何模块，避免"全部告警"。
	if (core.isEmpty())
	{
		return false;
	}
	if (prefix && suffix)
	{
		return v_name_lower.contains(core);
	}
	if (prefix)
	{
		return v_name_lower.startsWith(core);
	}
	if (suffix)
	{
		return v_name_lower.endsWith(core);
	}
	return v_name_lower == core;
}

/// 产品名 -> 处置建议（UTF-8 中文）。
QString
advice_for_product(const QString &v_product)
{
	for (const ProductAdvice &advice : kProductAdvices)
	{
		if (v_product == QString::fromUtf8(advice.m_product))
		{
			return QString::fromUtf8(advice.m_advice);
		}
	}
	return QString::fromUtf8(kUnknownProductAdvice);
}

// ---------------------------------------------------------------------------
// 崩溃报告：Win32 实现
//
// 纪律（见 docs/design/crash-diagnostics.md）：崩溃处理函数运行在已损坏的
// 进程里，不得抛异常、不得分配 Qt 对象/堆内存、不得等待可能已被占用的锁、
// 不得调用会触发二次崩溃的复杂逻辑。因此这里只用 Win32 API + 栈缓冲/静态
// 缓冲写 UTF-8 文件；模块快照用 Toolhelp32（与 loaded_module_paths 同源）。
// ---------------------------------------------------------------------------
#ifdef Q_OS_WIN

constexpr DWORD kMaxModulesInReport = 1024;
constexpr DWORD kMaxPathChars = 1024;
constexpr int kLogTailBytes = 8192;
constexpr int kModuleNameAsciiCapacity = 160;

constexpr const char *kLogBaseName = "real-esrguisoft";

/// 最近一次崩溃报告路径；写完后置位。崩溃进程随后会被系统终止，主要供
/// last_crash_log_path()（以及调试/测试）读取。
wchar_t g_last_crash_log_path[kMaxPathChars] = L"";
std::atomic<bool> g_last_crash_log_path_ready{ false };

struct ReportWriter
{
	HANDLE m_file = INVALID_HANDLE_VALUE;

	void
	write_raw(const char *v_data, DWORD v_size)
	{
		if (m_file == INVALID_HANDLE_VALUE || v_data == nullptr || v_size == 0)
		{
			return;
		}
		DWORD written = 0;
		(void)WriteFile(m_file, v_data, v_size, &written, nullptr);
	}

	void
	write(const char *v_text)
	{
		if (v_text == nullptr)
		{
			return;
		}
		write_raw(v_text, static_cast<DWORD>(std::strlen(v_text)));
	}

	void
	write_line(const char *v_text)
	{
		write(v_text);
		write("\r\n");
	}

	void
	writef(const char *v_format, ...)
	{
		char buffer[1024];
		va_list arguments;
		va_start(arguments, v_format);
		const int length
			= std::vsnprintf(buffer, sizeof(buffer), v_format, arguments);
		va_end(arguments);
		if (length <= 0)
		{
			return;
		}
		const int clamped = length < static_cast<int>(sizeof(buffer))
								? length
								: static_cast<int>(sizeof(buffer)) - 1;
		write_raw(buffer, static_cast<DWORD>(clamped));
	}
};

/// 把 UTF-16 文本按 UTF-8 写入报告（超长路径截断，不分配内存）。
void
write_utf16_text(ReportWriter &v_writer, const wchar_t *v_text)
{
	if (v_text == nullptr || v_text[0] == L'\0')
	{
		v_writer.write("<空>");
		return;
	}
	char buffer[2048];
	const int bytes = WideCharToMultiByte(CP_UTF8, 0, v_text, -1, buffer,
										  static_cast<int>(sizeof(buffer)),
										  nullptr, nullptr);
	if (bytes <= 1)
	{
		v_writer.write("<文本转换失败>");
		return;
	}
	v_writer.write_raw(buffer, static_cast<DWORD>(bytes - 1));
}

/// 模块路径的目录部分（末尾不带分隔符）。
bool
application_directory(wchar_t *v_out, DWORD v_capacity)
{
	if (v_out == nullptr || v_capacity < 4)
	{
		return false;
	}
	const DWORD length = GetModuleFileNameW(nullptr, v_out, v_capacity);
	if (length == 0 || length >= v_capacity)
	{
		return false;
	}
	for (DWORD index = length; index > 0; --index)
	{
		const wchar_t character = v_out[index - 1];
		if (character == L'\\' || character == L'/')
		{
			v_out[index - 1] = L'\0';
			return true;
		}
	}
	return false;
}

/// 取模块文件名部分并转 ASCII 小写（非 ASCII 字符记为 '?'；已知注入规则均为
/// ASCII，足够匹配）。返回 false 表示没有可用文件名。
bool
module_file_name_ascii_lower(const wchar_t *v_path, char *v_out, int v_capacity)
{
	if (v_path == nullptr || v_out == nullptr || v_capacity <= 1)
	{
		return false;
	}
	int length = 0;
	while (v_path[length] != L'\0' && length < 512)
	{
		++length;
	}
	int start = 0;
	for (int index = 0; index < length; ++index)
	{
		if (v_path[index] == L'\\' || v_path[index] == L'/')
		{
			start = index + 1;
		}
	}
	int output = 0;
	for (int index = start; index < length && output < v_capacity - 1; ++index)
	{
		const wchar_t character = v_path[index];
		if (character >= L'A' && character <= L'Z')
		{
			v_out[output++] = static_cast<char>(character - L'A' + 'a');
		}
		else if (character > 0 && character < 128)
		{
			v_out[output++] = static_cast<char>(character);
		}
		else
		{
			v_out[output++] = '?';
		}
	}
	v_out[output] = '\0';
	return output > 0;
}

/// 与 matches_lower_name 语义一致的 ASCII 版本（崩溃路径不分配内存）。
bool
ascii_pattern_matches(const char *v_name_lower, const char *v_pattern_lower)
{
	const size_t name_length = std::strlen(v_name_lower);
	const size_t pattern_length = std::strlen(v_pattern_lower);
	if (name_length == 0 || pattern_length == 0)
	{
		return false;
	}
	bool prefix = false;
	bool suffix = false;
	size_t start = 0;
	size_t end = pattern_length;
	if (v_pattern_lower[start] == '*')
	{
		suffix = true;
		++start;
	}
	if (end > start && v_pattern_lower[end - 1] == '*')
	{
		prefix = true;
		--end;
	}
	const size_t core_length = end - start;
	if (core_length == 0)
	{
		return false;
	}
	const char *core = v_pattern_lower + start;
	if (prefix && suffix)
	{
		for (size_t index = 0; index + core_length <= name_length; ++index)
		{
			if (std::strncmp(v_name_lower + index, core, core_length) == 0)
			{
				return true;
			}
		}
		return false;
	}
	if (prefix)
	{
		return std::strncmp(v_name_lower, core, core_length) == 0;
	}
	if (suffix)
	{
		return name_length >= core_length
			   && std::strncmp(v_name_lower + name_length - core_length, core,
							   core_length)
					  == 0;
	}
	return name_length == core_length
		   && std::strncmp(v_name_lower, core, core_length) == 0;
}

/// 命中的产品名（UTF-8）；未命中返回 nullptr。
const char *
matched_product_ascii(const char *v_name_lower)
{
	for (const OverlayRule &rule : kOverlayRules)
	{
		if (ascii_pattern_matches(v_name_lower, rule.m_pattern))
		{
			return rule.m_product;
		}
	}
	return nullptr;
}

/// 注入者进程命中的产品名（UTF-8）；未命中返回 nullptr。
const char *
matched_process_product_ascii(const char *v_name_lower)
{
	for (const ProcessRule &rule : kProcessRules)
	{
		if (ascii_pattern_matches(v_name_lower, rule.m_pattern))
		{
			return rule.m_product;
		}
	}
	return nullptr;
}

/// 把异常码格式化为报告用的 UTF-8 说明；写入固定缓冲（不分配内存）。
void
write_exception_code_text(ReportWriter &v_writer, DWORD v_code)
{
	const char *description = nullptr;
	switch (v_code)
	{
		case 0xC0000005u:
			description = "访问冲突（ACCESS_VIOLATION）";
			break;
		case 0xC0000409u:
			description = "栈缓冲溢出 / 快速失败（STACK_BUFFER_OVERRUN）";
			break;
		case 0xC000001Du:
			description = "非法指令（ILLEGAL_INSTRUCTION）";
			break;
		case 0xC0000094u:
			description = "整数除零（INTEGER_DIVIDE_BY_ZERO）";
			break;
		case 0xC00000FDu:
			description = "栈溢出（STACK_OVERFLOW）";
			break;
		case 0xC0000135u:
			description = "DLL 未找到（DLL_NOT_FOUND）";
			break;
		case 0xC0000142u:
			description = "DLL 初始化失败（DLL_INIT_FAILED）";
			break;
		case 0x80000003u:
			description = "断点（BREAKPOINT）";
			break;
		case 0xE06D7363u:
			description = "未捕获的 C++ 异常（MSVC EH）";
			break;
		case 0xE0434352u:
			description = "未捕获的 .NET 异常";
			break;
		default:
			break;
	}
	if (description != nullptr)
	{
		v_writer.write(description);
	}
	else
	{
		v_writer.write(
			"未知异常码（可用十六进制码对照 Windows/NTSTATUS 文档）");
	}
}

/// 解析崩溃地址所属模块；成功时回填路径与模块基址，便于换算模块内偏移。
bool
resolve_crashing_module(quintptr v_address, wchar_t *v_path_out,
						DWORD v_path_capacity, quintptr *v_base_out)
{
	if (v_path_out == nullptr || v_path_capacity == 0)
	{
		return false;
	}
	const HANDLE snapshot = CreateToolhelp32Snapshot(
		TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
	if (snapshot == INVALID_HANDLE_VALUE)
	{
		return false;
	}
	MODULEENTRY32W entry{};
	entry.dwSize = static_cast<DWORD>(sizeof(entry));
	bool found = false;
	if (Module32FirstW(snapshot, &entry) != FALSE)
	{
		do
		{
			const quintptr base = reinterpret_cast<quintptr>(entry.modBaseAddr);
			const quintptr size = static_cast<quintptr>(entry.modBaseSize);
			if (v_address >= base && v_address < base + size)
			{
				std::wcsncpy(v_path_out, entry.szExePath, v_path_capacity - 1);
				v_path_out[v_path_capacity - 1] = L'\0';
				if (v_base_out != nullptr)
				{
					*v_base_out = base;
				}
				found = true;
				break;
			}
		} while (Module32NextW(snapshot, &entry) != FALSE);
	}
	(void)CloseHandle(snapshot);
	return found;
}

/// 已加载模块清单：每行一个 UTF-8 路径，命中已知注入时追加产品标注，
/// 崩溃模块额外标注 "<-- 崩溃模块"；末尾给出命中摘要（供 "崩溃时是否存在
/// GPP 相关模块" 的判定）。
void
write_loaded_module_section(ReportWriter &v_writer, bool v_has_crash_module,
							quintptr v_crash_base)
{
	v_writer.write_line(
		"----- 已加载模块清单（[已知注入] 为命中本机取证表的第三方 overlay）-----");
	const HANDLE snapshot = CreateToolhelp32Snapshot(
		TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
	if (snapshot == INVALID_HANDLE_VALUE)
	{
		v_writer.write_line("（模块快照创建失败，无法枚举已加载模块）");
		return;
	}
	DWORD count = 0;
	DWORD injection_count = 0;
	char injection_summary[512] = {};
	size_t injection_summary_length = 0;
	MODULEENTRY32W entry{};
	entry.dwSize = static_cast<DWORD>(sizeof(entry));
	if (Module32FirstW(snapshot, &entry) != FALSE)
	{
		do
		{
			if (count >= kMaxModulesInReport)
			{
				v_writer.writef("（已达 %lu 条模块上限，其余省略）\r\n",
								kMaxModulesInReport);
				break;
			}
			char name_ascii[kModuleNameAsciiCapacity];
			const bool has_name = module_file_name_ascii_lower(
				entry.szModule, name_ascii, kModuleNameAsciiCapacity);
			const char *product
				= has_name ? matched_product_ascii(name_ascii) : nullptr;
			v_writer.write("  ");
			write_utf16_text(v_writer, entry.szExePath);
			if (product != nullptr)
			{
				v_writer.write("  [已知注入：");
				v_writer.write(product);
				v_writer.write("]");
				++injection_count;
				if (injection_summary_length < sizeof(injection_summary) - 1)
				{
					const int room = static_cast<int>(
						sizeof(injection_summary) - injection_summary_length);
					const int written = std::snprintf(
						injection_summary + injection_summary_length,
						static_cast<size_t>(room), "%s%s（%s）",
						injection_summary_length > 0 ? "、" : "", name_ascii,
						product);
					if (written > 0)
					{
						injection_summary_length
							+= written < room ? static_cast<size_t>(written)
											  : static_cast<size_t>(room - 1);
					}
				}
			}
			if (v_has_crash_module
				&& reinterpret_cast<quintptr>(entry.modBaseAddr)
					   == v_crash_base)
			{
				v_writer.write("  <-- 崩溃模块");
			}
			v_writer.write_line("");
			++count;
		} while (Module32NextW(snapshot, &entry) != FALSE);
	}
	(void)CloseHandle(snapshot);
	v_writer.writef("已加载模块总数：%lu（其中命中已知第三方注入：%lu）\r\n",
					count, injection_count);
	if (injection_count > 0)
	{
		v_writer.writef("命中已知注入模块：%s\r\n", injection_summary);
	}
	else
	{
		v_writer.write_line(
			"命中已知注入模块：无（崩溃瞬间未见 GPP64.dll 等 overlay）");
	}
}

/// 崩溃时刻已知注入者进程快照（Toolhelp32 进程枚举）。
/// 2026-11-28 补充取证表明 GPPPlatform.exe 会对已运行进程追溯注入，所以
/// "崩溃时 GPP 相关进程是否在运行"是定位注入链的关键信息。
void
write_related_process_section(ReportWriter &v_writer)
{
	v_writer.write_line(
		"----- 崩溃时刻已知第三方注入者进程（Toolhelp32 进程快照）-----");
	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot == INVALID_HANDLE_VALUE)
	{
		v_writer.write_line("（进程快照创建失败，无法枚举进程）");
		return;
	}
	DWORD scanned = 0;
	DWORD matched = 0;
	PROCESSENTRY32W entry{};
	entry.dwSize = static_cast<DWORD>(sizeof(entry));
	if (Process32FirstW(snapshot, &entry) != FALSE)
	{
		do
		{
			++scanned;
			char name_ascii[kModuleNameAsciiCapacity];
			if (!module_file_name_ascii_lower(entry.szExeFile, name_ascii,
											  kModuleNameAsciiCapacity))
			{
				continue;
			}
			const char *product = matched_process_product_ascii(name_ascii);
			if (product == nullptr)
			{
				continue;
			}
			v_writer.write("  ");
			write_utf16_text(v_writer, entry.szExeFile);
			v_writer.writef("（PID %lu，产品：%s）\r\n",
							static_cast<unsigned long>(entry.th32ProcessID),
							product);
			++matched;
		} while (Process32NextW(snapshot, &entry) != FALSE);
	}
	(void)CloseHandle(snapshot);
	if (matched > 0)
	{
		v_writer.writef("命中已知注入者进程：%lu 个（共扫描 %lu 个进程）\r\n",
						matched, scanned);
	}
	else
	{
		v_writer.write_line(
			"命中已知注入者进程：无（GPPPlatform/GamePP 等注入者当前未运行）");
	}
	v_writer.write_line(
		"注意：实测 GPPPlatform.exe 会对已运行进程追溯注入（约 3s 内崩溃），"
		"不是只注入新进程。");
}

/// 写入崩溃前已落盘的日志尾部（默认 logs/real-esrguisoft.log 末 8KB）。
/// 说明：日志缓冲可能尚未刷盘，报告只能反映崩溃瞬间已落盘的部分。
void
write_recent_log_tail(ReportWriter &v_writer)
{
	v_writer.write_line(
		"----- 最近日志尾部（logs/real-esrguisoft.log 末 8KB）-----");
	wchar_t directory[kMaxPathChars];
	if (!application_directory(directory, kMaxPathChars))
	{
		v_writer.write_line("（无法定位程序目录，跳过日志尾部）");
		return;
	}
	wchar_t log_path[kMaxPathChars * 2];
	const int path_length
		= std::swprintf(log_path, sizeof(log_path) / sizeof(log_path[0]),
						L"%ls\\logs\\%hs.log", directory, kLogBaseName);
	if (path_length < 0)
	{
		v_writer.write_line("（日志路径拼接失败，跳过日志尾部）");
		return;
	}
	const HANDLE log_file
		= CreateFileW(log_path, GENERIC_READ,
					  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
					  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (log_file == INVALID_HANDLE_VALUE)
	{
		v_writer.write_line(
			"（无法打开 logs/real-esrguisoft.log：可能尚未生成或被独占打开）");
		return;
	}
	LARGE_INTEGER file_size{};
	if (GetFileSizeEx(log_file, &file_size) == FALSE || file_size.QuadPart <= 0)
	{
		v_writer.write_line("（日志文件为空或读取大小失败）");
		(void)CloseHandle(log_file);
		return;
	}
	LARGE_INTEGER offset{};
	offset.QuadPart = file_size.QuadPart > kLogTailBytes
						  ? file_size.QuadPart - kLogTailBytes
						  : 0;
	(void)SetFilePointerEx(log_file, offset, nullptr, FILE_BEGIN);
	static char tail_buffer[kLogTailBytes + 1];
	DWORD read_bytes = 0;
	const BOOL read_ok
		= ReadFile(log_file, tail_buffer, kLogTailBytes, &read_bytes, nullptr);
	(void)CloseHandle(log_file);
	if (read_ok == FALSE || read_bytes == 0)
	{
		v_writer.write_line("（读取日志尾部失败）");
		return;
	}
	tail_buffer[read_bytes] = '\0';
	v_writer.write_raw(tail_buffer, read_bytes);
	if (tail_buffer[read_bytes - 1] != '\n')
	{
		v_writer.write_line("");
	}
	v_writer.write_line(
		"（以上为崩溃瞬间已落盘的日志；缓冲区未刷出的最后若干行可能缺失）");
}

/// 记录报告路径（先拷贝再置位，读侧以 acquire 语义判断）。
void
store_last_crash_log_path(const wchar_t *v_path)
{
	std::wcsncpy(g_last_crash_log_path, v_path, kMaxPathChars - 1);
	g_last_crash_log_path[kMaxPathChars - 1] = L'\0';
	g_last_crash_log_path_ready.store(true, std::memory_order_release);
}

/// 报告输入：异常（UEF）与 std::terminate 两条路径共用。
struct CrashReportInput
{
	const char *m_reason = nullptr; // UTF-8 中文原因
	bool m_has_exception = false;
	DWORD m_exception_code = 0;
	quintptr m_exception_address = 0;
	const EXCEPTION_POINTERS *m_pointers = nullptr;
};

/// 在指定 logs 目录创建崩溃日志文件；成功时回填完整路径与文件句柄。
bool
try_create_crash_log(const wchar_t *v_logs_directory, const SYSTEMTIME &v_now,
					 wchar_t *v_path_out, DWORD v_capacity, HANDLE *v_file_out)
{
	const int length = std::swprintf(
		v_path_out, v_capacity, L"%ls\\crash-%04u%02u%02u-%02u%02u%02u.log",
		v_logs_directory, v_now.wYear, v_now.wMonth, v_now.wDay, v_now.wHour,
		v_now.wMinute, v_now.wSecond);
	if (length < 0)
	{
		return false;
	}
	const HANDLE file
		= CreateFileW(v_path_out, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
					  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE)
	{
		return false;
	}
	*v_file_out = file;
	return true;
}

/// 写 <程序目录>/logs/crash-yyyyMMdd-HHmmss.log；程序目录不可写（如安装到
/// Program Files 且非管理员）时回退到 %LOCALAPPDATA%\RealESRGuiSoft\logs，
/// 保证崩溃日志在进程终止后仍可由外部读取。失败时静默返回（不得在崩溃路径
/// 里抛异常或弹框）。文件为 UTF-8（带 BOM，方便 Windows 记事本直接打开）。
void
write_crash_report(const CrashReportInput &v_input)
{
	SYSTEMTIME now{};
	GetLocalTime(&now);
	wchar_t log_path[kMaxPathChars * 2] = {};
	HANDLE log_file = INVALID_HANDLE_VALUE;

	// 首选：与 logger 相同的 <程序目录>/logs。
	wchar_t directory[kMaxPathChars];
	if (application_directory(directory, kMaxPathChars))
	{
		wchar_t logs_directory[kMaxPathChars * 2];
		const int logs_length = std::swprintf(
			logs_directory, sizeof(logs_directory) / sizeof(logs_directory[0]),
			L"%ls\\logs", directory);
		if (logs_length >= 0)
		{
			(void)CreateDirectoryW(logs_directory, nullptr);
			(void)try_create_crash_log(logs_directory, now, log_path,
									   sizeof(log_path) / sizeof(log_path[0]),
									   &log_file);
		}
	}
	// 回退：%LOCALAPPDATA%\RealESRGuiSoft\logs（用户目录通常可写）。
	if (log_file == INVALID_HANDLE_VALUE)
	{
		wchar_t local_app_data[kMaxPathChars];
		const DWORD env_length = GetEnvironmentVariableW(
			L"LOCALAPPDATA", local_app_data, kMaxPathChars);
		if (env_length > 0 && env_length < kMaxPathChars)
		{
			wchar_t base_directory[kMaxPathChars * 2];
			if (std::swprintf(base_directory,
							  sizeof(base_directory)
								  / sizeof(base_directory[0]),
							  L"%ls\\RealESRGuiSoft", local_app_data)
				>= 0)
			{
				(void)CreateDirectoryW(base_directory, nullptr);
				wchar_t logs_directory[kMaxPathChars * 2];
				if (std::swprintf(logs_directory,
								  sizeof(logs_directory)
									  / sizeof(logs_directory[0]),
								  L"%ls\\logs", base_directory)
					>= 0)
				{
					(void)CreateDirectoryW(logs_directory, nullptr);
					(void)try_create_crash_log(
						logs_directory, now, log_path,
						sizeof(log_path) / sizeof(log_path[0]), &log_file);
				}
			}
		}
	}
	if (log_file == INVALID_HANDLE_VALUE)
	{
		return;
	}

	ReportWriter writer;
	writer.m_file = log_file;

	// UTF-8 BOM：让 Windows 记事本等按 UTF-8 打开中文报告。
	writer.write_raw("\xEF\xBB\xBF", 3);
	writer.write_line(
		"==================== real-esrguisoft 崩溃诊断报告 ====================");
	writer.write("生成时间：");
	writer.writef("%04u-%02u-%02u %02u:%02u:%02u.%03u\r\n", now.wYear,
				  now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
				  now.wMilliseconds);
	writer.write("触发原因：");
	writer.write(v_input.m_reason != nullptr ? v_input.m_reason : "未知");
	writer.write_line("");

	wchar_t exe_path[kMaxPathChars * 2];
	const DWORD exe_length
		= GetModuleFileNameW(nullptr, exe_path, kMaxPathChars * 2);
	writer.write("程序：");
	if (exe_length > 0 && exe_length < kMaxPathChars * 2)
	{
		exe_path[exe_length] = L'\0';
		write_utf16_text(writer, exe_path);
	}
	else
	{
		writer.write("<获取失败>");
	}
	writer.write_line("");
	writer.write("崩溃日志：");
	write_utf16_text(writer, log_path);
	writer.write_line("");
	writer.writef("进程 ID：%lu    崩溃线程 ID：%lu\r\n",
				  static_cast<unsigned long>(GetCurrentProcessId()),
				  static_cast<unsigned long>(GetCurrentThreadId()));

	quintptr crash_base = 0;
	bool has_crash_address = false;
	if (v_input.m_has_exception)
	{
		writer.writef("异常代码：0x%08lX（",
					  static_cast<unsigned long>(v_input.m_exception_code));
		write_exception_code_text(writer, v_input.m_exception_code);
		writer.write_line("）");
		writer.writef("异常地址：0x%llX\r\n", static_cast<unsigned long long>(
												  v_input.m_exception_address));
		has_crash_address = true;

		const EXCEPTION_RECORD *record
			= v_input.m_pointers != nullptr
				  ? v_input.m_pointers->ExceptionRecord
				  : nullptr;
		if (record != nullptr)
		{
			writer.writef("异常标志：0x%08lX\r\n",
						  static_cast<unsigned long>(record->ExceptionFlags));
			// 访问冲突的 ExceptionInformation[0]=操作类型、[1]=目标地址，
			// 这是"读/写/执行了哪块内存"的关键线索（WER 只给模块+偏移）。
			if (record->ExceptionCode == kAccessViolation
				&& record->NumberParameters >= 2)
			{
				const ULONG_PTR operation = record->ExceptionInformation[0];
				const ULONG_PTR target = record->ExceptionInformation[1];
				writer.write("访问类型：");
				switch (static_cast<DWORD>(operation))
				{
					case 0:
						writer.write("读取");
						break;
					case 1:
						writer.write("写入");
						break;
					case 8:
						writer.write("执行");
						break;
					default:
						writer.write("未知");
						break;
				}
				writer.writef("\r\n访问目标地址：0x%llX\r\n",
							  static_cast<unsigned long long>(target));
			}
		}

		wchar_t crashing_module[kMaxPathChars * 2];
		if (resolve_crashing_module(v_input.m_exception_address,
									crashing_module, kMaxPathChars * 2,
									&crash_base))
		{
			writer.write("崩溃模块：");
			write_utf16_text(writer, crashing_module);
			writer.writef("（基址 0x%llX，偏移 0x%llX）\r\n",
						  static_cast<unsigned long long>(crash_base),
						  static_cast<unsigned long long>(
							  v_input.m_exception_address - crash_base));
		}
		else
		{
			writer.write_line(
				"崩溃模块：无法定位（异常地址不在任何已加载模块范围内）");
		}
	}
	else
	{
		writer.write_line(
			"异常代码：无（std::terminate 路径，通常由未捕获的 C++ 异常触发）");
	}

	writer.write_line("");
	write_related_process_section(writer);
	writer.write_line("");
	write_loaded_module_section(writer, has_crash_address, crash_base);
	writer.write_line("");
	write_recent_log_tail(writer);
	writer.write_line("");
	writer.write_line(
		"----- 处置提示 -------------------------------------------------------");
	writer.write_line(
		"1) 【强制要求】使用本软件前必须完全退出 GamePP（游戏加加），包括其注入"
		"平台 GPPPlatform.exe；GamePP 运行期间本软件会崩溃（约 2-3 秒后 "
		"0xC0000005），不支持共存。请退出 GamePP 主程序并在任务管理器确认无 "
		"GPPPlatform.exe / GamePP.exe 残留后重启本软件；");
	writer.write_line(
		"2) 软件无法阻止第三方 DLL 在自身进程内访问违例；本报告用于确认"
		"\"崩溃发生在哪个模块/哪些注入者进程在运行\"，而不是产品缺陷证据；");
	writer.write_line("3) 反复崩溃请保留本文件（logs/crash-*.log）反馈；"
					  "详细说明见 docs/design/crash-diagnostics.md。");
	writer.write_line("==================== 报告结束 ====================");

	(void)CloseHandle(writer.m_file);
	writer.m_file = INVALID_HANDLE_VALUE;
	store_last_crash_log_path(log_path);
}

/// 未处理结构化异常过滤器：写报告后交回系统终止进程（保留原异常码给 WER）。
LONG WINAPI
on_unhandled_exception(EXCEPTION_POINTERS *v_exception_pointers)
{
	// 防重入：崩溃处理中再次崩溃（或其它线程同时崩溃）直接交给系统终止，
	// 避免两段报告互相覆盖/死锁。
	static volatile LONG s_handler_active = 0;
	if (InterlockedCompareExchange(&s_handler_active, 1, 0) != 0)
	{
		return EXCEPTION_EXECUTE_HANDLER;
	}

	CrashReportInput input;
	input.m_reason = "未处理的结构化异常（SetUnhandledExceptionFilter）";
	// 验收钩子标记：让报告能区分"真实崩溃"与"lead 验收模拟"（见
	// docs/design/crash-diagnostics.md 的验收步骤）。
	wchar_t simulation_marker[4] = {};
	if (GetEnvironmentVariableW(L"RESR_CRASH_DIAG_SIMULATE_CRASH",
								simulation_marker, 4)
			> 0
		&& (simulation_marker[0] == L'1' || simulation_marker[0] == L't'
			|| simulation_marker[0] == L'T'))
	{
		input.m_reason
			= "未处理的结构化异常（RESR_CRASH_DIAG_SIMULATE_CRASH 验收模拟）";
	}
	if (v_exception_pointers != nullptr
		&& v_exception_pointers->ExceptionRecord != nullptr)
	{
		input.m_has_exception = true;
		input.m_exception_code
			= v_exception_pointers->ExceptionRecord->ExceptionCode;
		input.m_exception_address = reinterpret_cast<quintptr>(
			v_exception_pointers->ExceptionRecord->ExceptionAddress);
		input.m_pointers = v_exception_pointers;
	}
	write_crash_report(input);

	// 返回 EXECUTE_HANDLER：系统按未处理异常终止进程（WER 仍记录原异常码）。
	return EXCEPTION_EXECUTE_HANDLER;
}

/// std::terminate 兜底（未捕获 C++ 异常 / 显式 terminate）。
void
on_terminate()
{
	CrashReportInput input;
	input.m_reason = "std::terminate（未捕获的 C++ 异常或显式终止）";
	write_crash_report(input);
	std::_Exit(EXIT_FAILURE);
}

#else // !Q_OS_WIN

/// 非 Windows 平台的终止兜底：只往 stderr 写一行（不做文件/分配，避免二次
/// 崩溃），完整崩溃诊断仅在 Windows 提供。
void
on_terminate_fallback()
{
	std::fputs("[crashdiagnostics] std::terminate 被调用（未捕获异常）；"
			   "本平台未生成崩溃诊断日志。\n",
			   stderr);
	std::_Exit(EXIT_FAILURE);
}

#endif // Q_OS_WIN

} // namespace

QStringList
known_third_party_overlay_modules()
{
	QStringList patterns;
	for (const OverlayRule &rule : kOverlayRules)
	{
		patterns << QString::fromLatin1(rule.m_pattern);
	}
	return patterns;
}

QStringList
known_third_party_overlay_processes()
{
	QStringList patterns;
	for (const ProcessRule &rule : kProcessRules)
	{
		patterns << QString::fromLatin1(rule.m_pattern);
	}
	return patterns;
}

bool
module_name_matches_pattern(const QString &v_file_name,
							const QString &v_pattern)
{
	const QString file_name = file_name_part(v_file_name).toLower();
	const QString pattern = v_pattern.trimmed().toLower();
	return matches_lower_name(file_name, pattern);
}

QStringList
detect_known_processes(const QStringList &v_running_process_names)
{
	const QStringList known_patterns = known_third_party_overlay_processes();
	QStringList detected;
	QStringList seen_lower;
	for (const QString &process_path : v_running_process_names)
	{
		const QString process_name = file_name_part(process_path);
		if (process_name.isEmpty())
		{
			continue;
		}
		const QString process_name_lower = process_name.toLower();
		// 同名进程（理论上 PID 不同但同名）只报一次，避免提示重复。
		if (seen_lower.contains(process_name_lower))
		{
			continue;
		}
		for (const QString &pattern : known_patterns)
		{
			if (!module_name_matches_pattern(process_name_lower, pattern))
			{
				continue;
			}
			detected << process_name;
			seen_lower << process_name_lower;
			break;
		}
	}
	return detected;
}

QStringList
detect_known_injections(const QStringList &v_loaded_module_paths)
{
	const QStringList known_patterns = known_third_party_overlay_modules();
	QStringList detected;
	QStringList seen_lower;
	for (const QString &module_path : v_loaded_module_paths)
	{
		const QString file_name = file_name_part(module_path);
		if (file_name.isEmpty())
		{
			continue;
		}
		const QString file_name_lower = file_name.toLower();
		// 同名模块（不同目录/不同大小写）只报一次，避免提示里重复。
		if (seen_lower.contains(file_name_lower))
		{
			continue;
		}
		for (const QString &pattern : known_patterns)
		{
			if (!module_name_matches_pattern(file_name_lower, pattern))
			{
				continue;
			}
			detected << file_name;
			seen_lower << file_name_lower;
			break;
		}
	}
	return detected;
}

QString
injection_product_name(const QString &v_module_path)
{
	const QString file_name = file_name_part(v_module_path).toLower();
	if (file_name.isEmpty())
	{
		return QString();
	}
	for (const OverlayRule &rule : kOverlayRules)
	{
		if (matches_lower_name(file_name, QString::fromLatin1(rule.m_pattern)))
		{
			return QString::fromUtf8(rule.m_product);
		}
	}
	return QString();
}

QString
process_product_name(const QString &v_process_name)
{
	const QString file_name = file_name_part(v_process_name).toLower();
	if (file_name.isEmpty())
	{
		return QString();
	}
	for (const ProcessRule &rule : kProcessRules)
	{
		if (matches_lower_name(file_name, QString::fromLatin1(rule.m_pattern)))
		{
			return QString::fromUtf8(rule.m_product);
		}
	}
	return QString();
}

QString
injection_guidance(const QStringList &v_detected_modules)
{
	return injection_guidance(v_detected_modules, QStringList());
}

QString
injection_guidance(const QStringList &v_detected_modules,
				   const QStringList &v_detected_processes)
{
	// 模块/进程名去重（大小写不敏感）+ 按产品聚合，避免同一产品的多个 DLL /
	// 进程重复建议。
	QStringList module_file_names;
	QStringList process_file_names;
	QStringList products;
	QStringList unknown_modules;
	for (const QString &module : v_detected_modules)
	{
		const QString file_name = file_name_part(module);
		if (file_name.isEmpty()
			|| module_file_names.contains(file_name, Qt::CaseInsensitive))
		{
			continue;
		}
		module_file_names << file_name;
		const QString product = injection_product_name(file_name);
		if (product.isEmpty())
		{
			unknown_modules << file_name;
		}
		else if (!products.contains(product))
		{
			products << product;
		}
	}
	for (const QString &process : v_detected_processes)
	{
		const QString process_name = file_name_part(process);
		if (process_name.isEmpty()
			|| process_file_names.contains(process_name, Qt::CaseInsensitive))
		{
			continue;
		}
		process_file_names << process_name;
		const QString product = process_product_name(process_name);
		if (!product.isEmpty() && !products.contains(product))
		{
			products << product;
		}
	}

	if (module_file_names.isEmpty() && process_file_names.isEmpty())
	{
		return QString();
	}

	QStringList lines;
	lines << QStringLiteral("检测到第三方软件正在运行或已注入本程序进程：");
	if (!module_file_names.isEmpty())
	{
		lines << QStringLiteral("  已注入模块：%1")
					 .arg(module_file_names.join(QStringLiteral("、")));
	}
	if (!process_file_names.isEmpty())
	{
		lines << QStringLiteral("  正在运行的注入者进程：%1")
					 .arg(process_file_names.join(QStringLiteral("、")));
	}
	lines << QStringLiteral(
		"这类模块在本软件进程内运行；若其自身访问违例，本软件无法拦截"
		"（2026-11-28 实测 GPP64.dll 3.7.63.725 导致启动约 2s 后 0xC0000005"
		"崩溃，注入者为 GamePP 的 GPPPlatform.exe）。");
	lines << QStringLiteral("处置建议：");
	int index = 1;
	if (products.contains(QString::fromUtf8(kGameppProduct)))
	{
		// 用户决定（2026-11-28）：不再考虑与 GamePP 共存，用户指引强制要求退出。
		lines << QStringLiteral("%1) %2").arg(index++).arg(
			QString::fromUtf8(kGameppMandatoryNotice));
		lines << QStringLiteral("%1) %2").arg(index++).arg(
			QString::fromUtf8(kGameppCloseSteps));
	}
	for (const QString &product : products)
	{
		if (product == QString::fromUtf8(kGameppProduct))
		{
			continue; // 已在上方展开强制要求与关闭步骤
		}
		lines << QStringLiteral("%1) %2：%3。")
					 .arg(index++)
					 .arg(product, advice_for_product(product));
	}
	if (!unknown_modules.isEmpty())
	{
		lines << QStringLiteral("%1) 其余模块（%2）：%3。")
					 .arg(index++)
					 .arg(unknown_modules.join(QStringLiteral("、")),
						  QString::fromUtf8(kUnknownProductAdvice));
	}
	lines << QStringLiteral(
		"若退出或卸载后仍反复崩溃，请保留 logs 目录下的 crash-*.log 反馈"
		"（崩溃日志包含崩溃模块、注入模块清单、崩溃时 GPP 相关进程快照与最近"
		"日志尾部）。");
	return lines.join(QLatin1Char('\n'));
}

QStringList
loaded_module_paths()
{
#ifdef Q_OS_WIN
	QStringList result;
	const HANDLE snapshot = CreateToolhelp32Snapshot(
		TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
	if (snapshot == INVALID_HANDLE_VALUE)
	{
		return result;
	}
	MODULEENTRY32W entry{};
	entry.dwSize = static_cast<DWORD>(sizeof(entry));
	if (Module32FirstW(snapshot, &entry) != FALSE)
	{
		do
		{
			result << QString::fromWCharArray(entry.szExePath);
		} while (Module32NextW(snapshot, &entry) != FALSE);
	}
	(void)CloseHandle(snapshot);
	return result;
#else
	// 非 Windows 平台不枚举（完整崩溃诊断目前只在 Windows 提供）。
	return QStringList();
#endif
}

QStringList
running_process_names()
{
#ifdef Q_OS_WIN
	QStringList result;
	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot == INVALID_HANDLE_VALUE)
	{
		return result;
	}
	PROCESSENTRY32W entry{};
	entry.dwSize = static_cast<DWORD>(sizeof(entry));
	if (Process32FirstW(snapshot, &entry) != FALSE)
	{
		do
		{
			result << QString::fromWCharArray(entry.szExeFile);
		} while (Process32NextW(snapshot, &entry) != FALSE);
	}
	(void)CloseHandle(snapshot);
	return result;
#else
	// 非 Windows 平台不枚举进程（完整崩溃诊断目前只在 Windows 提供）。
	return QStringList();
#endif
}

QString
crash_log_file_name(const QDateTime &v_when)
{
	if (!v_when.isValid())
	{
		return QString();
	}
	return QStringLiteral("crash-%1.log")
		.arg(v_when.toString(QStringLiteral("yyyyMMdd-HHmmss")));
}

QString
exception_code_description(quint32 v_code)
{
	switch (v_code)
	{
		case 0xC0000005u:
			return QStringLiteral("访问冲突（ACCESS_VIOLATION）");
		case 0xC0000409u:
			return QStringLiteral(
				"栈缓冲溢出 / 快速失败（STACK_BUFFER_OVERRUN）");
		case 0xC000001Du:
			return QStringLiteral("非法指令（ILLEGAL_INSTRUCTION）");
		case 0xC0000094u:
			return QStringLiteral("整数除零（INTEGER_DIVIDE_BY_ZERO）");
		case 0xC00000FDu:
			return QStringLiteral("栈溢出（STACK_OVERFLOW）");
		case 0xC0000135u:
			return QStringLiteral("DLL 未找到（DLL_NOT_FOUND）");
		case 0xC0000142u:
			return QStringLiteral("DLL 初始化失败（DLL_INIT_FAILED）");
		case 0x80000003u:
			return QStringLiteral("断点（BREAKPOINT）");
		case 0xE06D7363u:
			return QStringLiteral("未捕获的 C++ 异常（MSVC EH）");
		case 0xE0434352u:
			return QStringLiteral("未捕获的 .NET 异常");
		default:
			break;
	}
	const QString hex = QString::number(v_code, 16)
							.toUpper()
							.rightJustified(8, QLatin1Char('0'));
	return QStringLiteral("未知异常码（0x%1）").arg(hex);
}

void
install_crash_handlers()
{
	// 幂等：重复调用只安装一次（主程序可能被多个初始化路径调用）。
	static std::atomic<bool> s_installed{ false };
	if (s_installed.exchange(true))
	{
		return;
	}
#ifdef Q_OS_WIN
	(void)SetUnhandledExceptionFilter(&on_unhandled_exception);
	std::set_terminate(&on_terminate);
#else
	std::set_terminate(&on_terminate_fallback);
#endif
}

QString
last_crash_log_path()
{
#ifdef Q_OS_WIN
	if (!g_last_crash_log_path_ready.load(std::memory_order_acquire))
	{
		return QString();
	}
	return QString::fromWCharArray(g_last_crash_log_path);
#else
	return QString();
#endif
}

} // namespace CrashDiagnostics

# GPU（NVIDIA 显示设备）挂死恢复脚本
#
# 背景：本机（ThinkPad/RTX 5070 Ti Laptop）存在 NVIDIA 驱动挂死历史：GPU 挂起后
# TDR 无法自愈（TdrDelay=10 + 独显直连），表现为 nvidia-smi 永久挂起、引擎进程
# 崩溃/卡死、文件系统与网络同步变慢，最终只能强制重启整机。
#
# 本脚本用于在「命令还能执行、但 GPU 已不响应」的窗口期做软件级恢复：
#   1) 记录现场（nvlddmkm 153 计数、nvidia-smi 探活、残留引擎进程）
#   2) 结束残留引擎进程（realesrgan/rife/realcugan/waifu2x/realsr）
#   3) 尝试 nvidia-smi --gpu-reset（消费级卡通常不支持，失败可忽略）
#   4) 用 pnputil /restart-device 重启 NVIDIA 显示设备（等价于重启显卡驱动）
#   5) 兜底 Disable/Enable-PnpDevice，并重启 NVDisplay 容器服务
#   6) 复验：nvidia-smi 是否恢复响应、153 计数是否停止增长
#
# 用法：
#   powershell -ExecutionPolicy Bypass -File tools/gpu-recovery.ps1 -StatusOnly
#   powershell -ExecutionPolicy Bypass -File tools/gpu-recovery.ps1            # 执行恢复
#   powershell -ExecutionPolicy Bypass -File tools/gpu-recovery.ps1 -Watch -WatchTimeoutSeconds 120
#
# 注意：
#   - 重启显示设备需要管理员权限；普通权限会给出提示并只做可做的步骤。
#   - 屏幕会短暂闪烁/黑屏 1-3 秒，不要恐慌，也不要断电。
#   - 本脚本不会重启电脑；只有恢复失败时才建议人工重启。

[CmdletBinding()]
param(
	[switch]$StatusOnly,
	[switch]$Watch,
	[int]$WatchTimeoutSeconds = 120,
	[switch]$Elevate,
	[string]$LogPath = ''
)

$ErrorActionPreference = 'Stop'
$engineProcessNames = @(
	'realesrgan-ncnn-vulkan',
	'rife-ncnn-vulkan',
	'realcugan-ncnn-vulkan',
	'waifu2x-ncnn-vulkan',
	'realsr-ncnn-vulkan'
)

function Write-Log([string]$message)
{
	$line = "[{0}] {1}" -f (Get-Date -Format 'HH:mm:ss'), $message
	Write-Host $line
	if ($LogPath)
	{
		Add-Content -LiteralPath $LogPath -Value $line -Encoding utf8 -ErrorAction SilentlyContinue
	}
}

function Get-Nvlddmkm153Count
{
	try
	{
		$events = Get-WinEvent -FilterHashtable @{
			LogName   = 'System'
			StartTime = [datetime]::Today
			ProviderName = 'nvlddmkm'
		} -ErrorAction SilentlyContinue | Where-Object { $_.Id -eq 153 }
		return @($events).Count
	}
	catch
	{
		return -1
	}
}

function Test-NvidiaSmiHealthy([int]$timeoutSeconds = 10)
{
	# nvidia-smi 在驱动挂死时会永久阻塞：用独立进程 + 超时判定。
	$tempOut = Join-Path ([System.IO.Path]::GetTempPath()) 'gpu-recovery-smi.txt'
	Remove-Item $tempOut -Force -ErrorAction SilentlyContinue
	$process = Start-Process -FilePath 'nvidia-smi.exe' `
		-ArgumentList '--query-gpu=name,temperature.gpu,memory.used', '--format=csv,noheader' `
		-PassThru -NoNewWindow -RedirectStandardOutput $tempOut -RedirectStandardError "$tempOut.err"
	$deadline = (Get-Date).AddSeconds($timeoutSeconds)
	while (-not $process.HasExited -and (Get-Date) -lt $deadline)
	{
		Start-Sleep -Milliseconds 250
	}
	if (-not $process.HasExited)
	{
		try { $process.Kill() } catch { }
		return @{ Healthy = $false; Detail = "nvidia-smi 超过 ${timeoutSeconds}s 无响应（判定驱动挂死）" }
	}
	$detail = ''
	$errText = ''
	if (Test-Path $tempOut) { $detail = (Get-Content $tempOut -Raw -ErrorAction SilentlyContinue) }
	if (Test-Path "$tempOut.err") { $errText = (Get-Content "$tempOut.err" -Raw -ErrorAction SilentlyContinue) }
	$detail = (($detail + ' ' + $errText).Trim() -replace "`r?`n", ' ')
	$exitCode = $null
	try
	{
		$process.WaitForExit()
		$process.Refresh()
		$exitCode = $process.ExitCode
	}
	catch { }
	# 严格判定（2026-11-28 修正）：NVML 初始化失败 / 权限不足 / 无 GPU 信息都视为不健康。
	# 旧实现只看"输出非空"，曾把 "Failed to initialize NVML" 当成健康，导致设备停在 Code 43。
	if ("$exitCode" -match '^\d+$' -and [int]$exitCode -ne 0)
	{
		return @{ Healthy = $false; Detail = ("nvidia-smi 退出码 {0}：{1}" -f $exitCode, $detail) }
	}
	if ([string]::IsNullOrWhiteSpace($detail) -or $detail -notmatch 'NVIDIA')
	{
		return @{ Healthy = $false; Detail = ("nvidia-smi 无有效 GPU 信息：{0}" -f $detail) }
	}
	if ($detail -match '(?i)failed|not found|not supported|insufficient|unable to')
	{
		return @{ Healthy = $false; Detail = ("nvidia-smi 报告错误：{0}" -f $detail) }
	}
	return @{ Healthy = $true; Detail = $detail.Trim() }
}

function Get-StuckEngineProcesses
{
	$names = $engineProcessNames -join ','
	try
	{
		return @(Get-Process -Name $engineProcessNames -ErrorAction SilentlyContinue)
	}
	catch
	{
		return @()
	}
}

function Test-IsAdmin
{
	$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
	$principal = New-Object Security.Principal.WindowsPrincipal($identity)
	return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Get-NvidiaDisplayDevices
{
	try
	{
		return @(Get-PnpDevice -Class Display -ErrorAction SilentlyContinue |
			Where-Object { $_.InstanceId -like 'PCI\VEN_10DE*' })
	}
	catch
	{
		return @()
	}
}

function Show-Status
{
	$smi = Test-NvidiaSmiHealthy
	$count153 = Get-Nvlddmkm153Count
	$stuck = Get-StuckEngineProcesses
	$devices = Get-NvidiaDisplayDevices

	Write-Log ("GPU 健康: {0}  ({1})" -f $(if ($smi.Healthy) { '正常' } else { '异常' }), $smi.Detail)
	Write-Log ("nvlddmkm 153 今日累计: {0}" -f $count153)
	Write-Log ("残留引擎进程: {0}" -f $(if ($stuck.Count -eq 0) { '无' } else { ($stuck | ForEach-Object { "$($_.ProcessName)(PID $($_.Id))" }) -join ', ' }))
	foreach ($device in $devices)
	{
		Write-Log ("显示设备: {0}  状态={1}  InstanceId={2}" -f $device.FriendlyName, $device.Status, $device.InstanceId)
	}
	if (-not $devices)
	{
		Write-Log '警告: 未找到 NVIDIA 显示设备（PCI\VEN_10DE*），无法执行设备重启'
	}
	return @{ Healthy = $smi.Healthy; Count153 = $count153; Devices = $devices; Stuck = $stuck }
}

function Restart-NvidiaDisplayDevice
{
	$devices = Get-NvidiaDisplayDevices
	if (-not $devices)
	{
		Write-Log '失败: 没有可重启的 NVIDIA 显示设备'
		return $false
	}

	foreach ($device in $devices)
	{
		$instanceId = $device.InstanceId
		Write-Log ("重启显示设备: {0}" -f $instanceId)
		# 首选 pnputil（Win10 1903+），失败再退回 Disable/Enable。
		$pnputilOk = $false
		try
		{
			$output = & pnputil /restart-device "$instanceId" 2>&1
			Write-Log ("pnputil: {0}" -f (($output | Out-String).Trim() -replace "`r?`n", ' | '))
			$pnputilOk = ($LASTEXITCODE -eq 0)
		}
		catch
		{
			Write-Log ("pnputil 调用失败: {0}" -f $_.Exception.Message)
		}

		if (-not $pnputilOk)
		{
			Write-Log 'pnputil 未成功，改用 Disable-PnpDevice / Enable-PnpDevice 兜底'
			try
			{
				Disable-PnpDevice -InstanceId $instanceId -Confirm:$false -ErrorAction Stop
				Start-Sleep -Seconds 2
				Enable-PnpDevice -InstanceId $instanceId -Confirm:$false -ErrorAction Stop
				Start-Sleep -Seconds 2
				$pnputilOk = $true
			}
			catch
			{
				Write-Log ("设备 Disable/Enable 失败: {0}" -f $_.Exception.Message)
			}
		}

		if (-not $pnputilOk)
		{
			return $false
		}
	}
	return $true
}

function Restart-NvidiaServices
{
	foreach ($serviceName in @('NVDisplay.ContainerLocalSystem', 'NVHostService'))
	{
		$service = Get-Service -Name $serviceName -ErrorAction SilentlyContinue
		if (-not $service)
		{
			continue
		}
		try
		{
			Write-Log ("重启服务: {0}" -f $serviceName)
			Restart-Service -Name $serviceName -Force -ErrorAction Stop
		}
		catch
		{
			Write-Log ("服务 {0} 重启失败（可忽略）: {1}" -f $serviceName, $_.Exception.Message)
		}
	}
}

# ---------------- 主流程 ----------------

if ($LogPath)
{
	New-Item -ItemType Directory -Force -Path (Split-Path -Parent $LogPath) | Out-Null
	Write-Log '=== gpu-recovery 开始 ==='
}

$initial = Show-Status
$isAdmin = Test-IsAdmin
if (-not $isAdmin)
{
	Write-Log '提示: 当前非管理员权限，只能做进程清理与状态检查；恢复显卡设备需要管理员'
}

if ($StatusOnly)
{
	Write-Log '仅状态检查（-StatusOnly），不执行恢复'
	if ($initial.Healthy) { exit 0 } else { exit 2 }
}

if ($Watch)
{
	Write-Log ("看门狗模式：每 5s 检查一次，持续 {0}s；发现 153 增长或 nvidia-smi 挂起即尝试恢复" -f $WatchTimeoutSeconds)
	$start = Get-Date
	$baseline153 = $initial.Count153
	$needRecovery = $false
	while (((Get-Date) - $start).TotalSeconds -lt $WatchTimeoutSeconds)
	{
		Start-Sleep -Seconds 5
		$count153 = Get-Nvlddmkm153Count
		if ($count153 -gt $baseline153)
		{
			Write-Log ("检测到 nvlddmkm 153 新增 {0} 条（基线 {1} → 当前 {2}）" -f ($count153 - $baseline153), $baseline153, $count153)
			$needRecovery = $true
			break
		}
		if (-not (Test-NvidiaSmiHealthy -timeoutSeconds 5).Healthy)
		{
			Write-Log '检测到 nvidia-smi 无响应，判定 GPU 挂死'
			$needRecovery = $true
			break
		}
	}
	if (-not $needRecovery)
	{
		Write-Log '看门狗结束：未发现 GPU 异常'
		exit 0
	}
	Show-Status | Out-Null
}

Write-Log '--- 开始恢复 ---'

# 1) 先杀残留引擎进程，避免设备重启后又被卡住的调用拖死。
$stuck = Get-StuckEngineProcesses
if ($stuck.Count -gt 0)
{
	foreach ($process in $stuck)
	{
		try
		{
			Write-Log ("结束引擎进程: {0} (PID {1})" -f $process.ProcessName, $process.Id)
			Stop-Process -Id $process.Id -Force -ErrorAction Stop
		}
		catch
		{
			Write-Log ("结束进程 {0} 失败: {1}" -f $process.Id, $_.Exception.Message)
		}
	}
	Start-Sleep -Seconds 1
}
else
{
	Write-Log '没有残留引擎进程'
}

# 2) 尝试 nvidia-smi --gpu-reset（消费级卡通常不支持，仅作为一次机会）。
try
{
	$smreset = & nvidia-smi --gpu-reset 2>&1
	Write-Log ("nvidia-smi --gpu-reset: {0}" -f (($smreset | Out-String).Trim() -replace "`r?`n", ' | '))
}
catch
{
	Write-Log 'nvidia-smi --gpu-reset 不可用（消费级卡通常不支持）'
}

# 3) 重启显示设备（核心步骤）。
if ($isAdmin)
{
	if (Restart-NvidiaDisplayDevice)
	{
		Write-Log '显示设备重启命令已下发'
	}
	else
	{
		Write-Log '设备重启失败'
	}
}
else
{
	Write-Log '无管理员权限，跳过设备重启；请以管理员身份重新运行本脚本'
}

# 4) 兜底重启 NVIDIA 服务。
Restart-NvidiaServices

# 5) 复验。
Start-Sleep -Seconds 3
$final = Show-Status
if ($final.Healthy)
{
	Write-Log '恢复成功：nvidia-smi 已响应，GPU 可继续使用'
	exit 0
}
Write-Log '恢复失败：GPU 仍无响应。建议：1) 再等 30s 重试本脚本；2) 结束 VM/GamePP 等占用；3) 仍失败再人工重启'
exit 3




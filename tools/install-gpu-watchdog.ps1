# 显卡驱动看门狗安装器（把 tools\gpu-watchdog.ps1 注册为 SYSTEM 计划任务）
#
# 目标：常驻看护 GPU；驱动挂死后 15s 二次确认 → 自动恢复驱动（重启显示设备），
# 避免整机卡死到只能硬重启。注册后的计划任务等价于 Windows 服务：
#   - 以 SYSTEM 身份、最高权限运行；
#   - 开机自启、无执行时限、异常退出自动重启（1 分钟）；
#   - 隐藏窗口，独立于用户登录会话。
#
# 用法（**安装需要管理员**，脚本会自动请求提权）：
#   pwsh -File tools\install-gpu-watchdog.ps1                 # 安装/更新（默认）
#   pwsh -File tools\install-gpu-watchdog.ps1 -Action Status  # 查看任务与看门狗状态（无需管理员）
#   pwsh -File tools\install-gpu-watchdog.ps1 -Action Uninstall
#   pwsh -File tools\install-gpu-watchdog.ps1 -Action Preview # 只打印安装计划（无需管理员）
#   pwsh -File tools\install-gpu-watchdog.ps1 -Action RunOnce # 立即前台单次自检（无需管理员）
#
# 安装位置（SYSTEM 可写）：C:\ProgramData\RealESRGuiSoft\watchdog\
# 日志：C:\ProgramData\RealESRGuiSoft\logs\gpu-watchdog.log
# 状态：C:\ProgramData\RealESRGuiSoft\logs\gpu-watchdog-status.json
# 安装日志：C:\ProgramData\RealESRGuiSoft\logs\install.log（提权后子进程也写这里，便于排障）

[CmdletBinding()]
param(
	[ValidateSet('Install', 'Uninstall', 'Status', 'Preview', 'RunOnce')]
	[string]$Action = 'Install',
	[string]$TaskName = 'GpuDriverWatchdog',
	[string]$TaskPath = '\RealESRGuiSoft\',
	[string]$InstallDir = '',
	[int]$IntervalSeconds = 5,
	[int]$HangConfirmSeconds = 15,
	[switch]$Elevate,
	[switch]$Force
)

$ErrorActionPreference = 'Stop'
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$watchdogSource = Join-Path $scriptDir 'gpu-watchdog.ps1'
if (-not (Test-Path $watchdogSource))
{
	Write-Host "错误：找不到 $watchdogSource" -ForegroundColor Red
	exit 1
}
if (-not $InstallDir)
{
	$InstallDir = Join-Path $env:ProgramData 'RealESRGuiSoft\watchdog'
}
$logDir = Join-Path $env:ProgramData 'RealESRGuiSoft\logs'
$logPath = Join-Path $logDir 'gpu-watchdog.log'
$statusPath = Join-Path $logDir 'gpu-watchdog-status.json'
$installLog = Join-Path $logDir 'install.log'
$targetScript = Join-Path $InstallDir 'gpu-watchdog.ps1'
$TaskPath = $TaskPath.TrimEnd('\')
if (-not $TaskPath) { $TaskPath = '\RealESRGuiSoft' }
if (-not $TaskPath.StartsWith('\')) { $TaskPath = '\' + $TaskPath }
$TaskPathFull = $TaskPath + '\'

function Write-InstallLog([string]$message)
{
	$line = "[{0}] {1}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $message
	Write-Host $line
	try
	{
		New-Item -ItemType Directory -Force -Path $logDir | Out-Null
		Add-Content -LiteralPath $installLog -Value $line -Encoding utf8 -ErrorAction SilentlyContinue
	}
	catch { }
}

function Test-IsAdmin
{
	$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
	$principal = New-Object Security.Principal.WindowsPrincipal($identity)
	return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Get-TaskShellPath
{
	# 计划任务运行在 SYSTEM 会话：优先 System32 的 Windows PowerShell（路径最稳），
	# 其次 PowerShell 7 安装目录。两者都能运行 gpu-watchdog.ps1（已做 5.1 兼容）。
	$legacy = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
	if (Test-Path $legacy) { return $legacy }
	$modern = Join-Path $PSHOME 'pwsh.exe'
	if (Test-Path $modern) { return $modern }
	return (Get-Command pwsh).Source
}

function Invoke-ElevatedSelf
{
	$shell = Get-TaskShellPath
	$arguments = @(
		'-NoProfile', '-ExecutionPolicy', 'Bypass',
		'-File', "`"$PSCommandPath`"",
		'-Action', $Action,
		'-TaskName', $TaskName,
		'-TaskPath', $TaskPath,
		'-IntervalSeconds', $IntervalSeconds.ToString(),
		'-HangConfirmSeconds', $HangConfirmSeconds.ToString(),
		'-Force'
	)
	Write-Host '需要管理员权限，正在请求提权（请在 UAC 窗口点「是」）…' -ForegroundColor Yellow
	try
	{
		$process = Start-Process -FilePath $shell -ArgumentList $arguments -Verb RunAs -Wait -PassThru
		return $process.ExitCode
	}
	catch
	{
		Write-Host ("提权失败或被取消：{0}" -f $_.Exception.Message) -ForegroundColor Red
		return 1
	}
}

function Get-TaskState
{
	$task = Get-ScheduledTask -TaskName $TaskName -TaskPath $TaskPathFull -ErrorAction SilentlyContinue
	if (-not $task)
	{
		return $null
	}
	$info = Get-ScheduledTaskInfo -TaskName $TaskName -TaskPath $TaskPathFull -ErrorAction SilentlyContinue
	return [pscustomobject]@{
		State = $task.State
		LastRunTime = $info.LastRunTime
		LastTaskResult = $info.LastTaskResult
		NumberOfMissedRuns = $info.NumberOfMissedRuns
	}
}

function Show-Status
{
	Write-Host ("=== 看门狗任务：{0}{1} ===" -f $TaskPathFull, $TaskName)
	$info = Get-TaskState
	if (-not $info)
	{
		if (Test-IsAdmin)
		{
			Write-Host '  未安装（运行 -Action Install 安装）' -ForegroundColor Yellow
		}
		else
		{
			Write-Host '  任务信息不可读：看门狗任务在 \RealESRGuiSoft\ 文件夹下（SYSTEM 注册，ACL 限制非管理员查询）。' -ForegroundColor Yellow
			Write-Host '  以下状态文件/日志仍可判断看门狗是否存活；要查看任务详情请用管理员运行本命令。' -ForegroundColor Yellow
		}
	}
	else
	{
		Write-Host ("  状态: {0}   上次运行: {1}   上次结果: 0x{2:X}   错过次数: {3}" -f
			$info.State, $info.LastRunTime, [int]$info.LastTaskResult, $info.NumberOfMissedRuns)
	}

	Write-Host ''
	Write-Host "=== 看门狗状态文件：$statusPath ==="
	if (Test-Path $statusPath)
	{
		try
		{
			$status = Get-Content $statusPath -Raw | ConvertFrom-Json
			Write-Host ("  状态: {0}   详情: {1}" -f $status.state, $status.detail)
			Write-Host ("  更新时间: {0}   恢复尝试: {1}   上次恢复: {2}" -f
				$status.updated_at, $status.recovery_attempts, $status.last_recovery_ok)
			$age = ((Get-Date) - [datetime]$status.updated_at).TotalSeconds
			if ($age -gt 120)
			{
				Write-Host ("  ⚠ 状态已 {0:N0}s 未更新，看门狗可能未运行" -f $age) -ForegroundColor Yellow
			}
		}
		catch
		{
			Write-Host "  状态文件解析失败: $($_.Exception.Message)" -ForegroundColor Yellow
		}
	}
	else
	{
		Write-Host '  无状态文件（看门狗尚未运行过）'
	}

	Write-Host ''
	Write-Host "=== 最近日志：$logPath ==="
	if (Test-Path $logPath)
	{
		Get-Content $logPath -Tail 12 | ForEach-Object { "  $_" }
	}
	else
	{
		Write-Host '  无日志文件'
	}
}

function Show-Preview
{
	Write-Host '=== 安装计划（Preview，不做任何更改）==='
	Write-Host ("  计划任务   : {0}{1}" -f $TaskPathFull, $TaskName)
	Write-Host '  运行身份   : SYSTEM（最高权限，开机自启，异常自动重启）'
	Write-Host ("  安装目录   : {0}" -f $InstallDir)
	Write-Host ("  日志       : {0}" -f $logPath)
	Write-Host ("  状态文件   : {0}" -f $statusPath)
	Write-Host ("  命令       : {0} -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"{1}`" -LogPath `"{2}`" -IntervalSeconds {3} -HangConfirmSeconds {4}" -f
		(Get-TaskShellPath), $targetScript, $logPath, $IntervalSeconds, $HangConfirmSeconds)
	Write-Host ''
	Write-Host '  行为：每 5s 探活 → 失败后等 15s 二次确认 → 仍失败则结束残留引擎进程、'
	Write-Host '        重启 NVIDIA 显示设备（pnputil /restart-device）并复验；失败按指数退避重试。'
	Write-Host '  需要管理员权限才能安装与重启显示设备。'
}

# ---------------- 主流程 ----------------

if ($Action -eq 'Preview')
{
	Show-Preview
	exit 0
}

if ($Action -eq 'Status')
{
	Show-Status
	exit 0
}

if ($Action -eq 'RunOnce')
{
	$shell = Get-TaskShellPath
	& $shell -NoProfile -ExecutionPolicy Bypass -File $watchdogSource -Once -LogPath (Join-Path $env:TEMP 'gpu-watchdog-runonce.log')
	exit $LASTEXITCODE
}

if (-not (Test-IsAdmin))
{
	if (-not $Elevate -and -not $Force)
	{
		Write-Host '当前不是管理员权限。' -ForegroundColor Yellow
	}
	$exitCode = Invoke-ElevatedSelf
	exit $exitCode
}

# 以下需要管理员权限
try
{
	Write-InstallLog ("=== Install 开始（admin=$true, task={0}{1}）===" -f $TaskPathFull, $TaskName)

	if ($Action -eq 'Uninstall')
	{
		$task = Get-ScheduledTask -TaskName $TaskName -TaskPath $TaskPathFull -ErrorAction SilentlyContinue
		if ($task)
		{
			Stop-ScheduledTask -TaskName $TaskName -TaskPath $TaskPathFull -ErrorAction SilentlyContinue
			Unregister-ScheduledTask -TaskName $TaskName -TaskPath $TaskPathFull -Confirm:$false
			Write-InstallLog "已卸载计划任务: $TaskPathFull$TaskName"
		}
		else
		{
			Write-InstallLog "计划任务不存在: $TaskPathFull$TaskName"
		}
		exit 0
	}

	New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
	New-Item -ItemType Directory -Force -Path $logDir | Out-Null
	Copy-Item -LiteralPath $watchdogSource -Destination $targetScript -Force
	Write-InstallLog "已复制看门狗脚本: $targetScript"

	$shell = Get-TaskShellPath
	$argument = '-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "{0}" -LogPath "{1}" -IntervalSeconds {2} -HangConfirmSeconds {3}' -f
		$targetScript, $logPath, $IntervalSeconds, $HangConfirmSeconds

	$taskAction = New-ScheduledTaskAction -Execute $shell -Argument $argument -WorkingDirectory $InstallDir
	$taskTrigger = New-ScheduledTaskTrigger -AtStartup
	$taskPrincipal = New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount -RunLevel Highest
	$taskSettings = New-ScheduledTaskSettingsSet `
		-AllowStartIfOnBatteries `
		-DontStopIfGoingOnBatteries `
		-StartWhenAvailable `
		-ExecutionTimeLimit ([TimeSpan]::Zero) `
		-RestartCount 999 `
		-RestartInterval (New-TimeSpan -Minutes 1) `
		-MultipleInstances IgnoreNew

	Register-ScheduledTask -TaskName $TaskName -TaskPath $TaskPathFull -Action $taskAction -Trigger $taskTrigger `
		-Principal $taskPrincipal -Settings $taskSettings -Force | Out-Null
	Write-InstallLog "已注册计划任务: $TaskPathFull$TaskName"

	$existing = Get-ScheduledTask -TaskName $TaskName -TaskPath $TaskPathFull -ErrorAction SilentlyContinue
	if ($existing -and $existing.State -eq 'Running')
	{
		Stop-ScheduledTask -TaskName $TaskName -TaskPath $TaskPathFull -ErrorAction SilentlyContinue
		Start-Sleep -Seconds 2
		Write-InstallLog '已停止旧看门狗进程，准备以新脚本重启'
	}
	Start-ScheduledTask -TaskName $TaskName -TaskPath $TaskPathFull
	Write-InstallLog '已启动看门狗任务'

	Start-Sleep -Seconds 3
	Show-Status
	exit 0
}
catch
{
	Write-InstallLog ("ERROR: {0}" -f $_.Exception.Message)
	try
	{
		Write-InstallLog ("细节: {0}" -f ($_ | Out-String))
	}
	catch { }
	exit 1
}



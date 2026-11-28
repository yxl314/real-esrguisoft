# 显卡驱动看门狗安装器（把 tools\gpu-watchdog.ps1 注册为 SYSTEM 计划任务）
#
# 目标：常驻看护 GPU；驱动挂死后 15s 二次确认 → 自动恢复驱动（重启显示设备），
# 避免整机卡死到只能硬重启。注册后的计划任务等价于 Windows 服务：
#   - 以 SYSTEM 身份、最高权限运行；
#   - 开机自启、无执行时限、异常退出自动重启（1 分钟）；
#   - 隐藏窗口，独立于用户登录会话。
#
# 用法（**需要管理员**，脚本会自动请求提权）：
#   pwsh -File tools\install-gpu-watchdog.ps1                 # 安装/更新（默认）
#   pwsh -File tools\install-gpu-watchdog.ps1 -Action Status  # 查看任务与看门狗状态（无需管理员）
#   pwsh -File tools\install-gpu-watchdog.ps1 -Action Uninstall
#   pwsh -File tools\install-gpu-watchdog.ps1 -Action Preview # 只打印安装计划（无需管理员）
#   pwsh -File tools\install-gpu-watchdog.ps1 -Action RunOnce # 立即前台单次自检（无需管理员）
#
# 安装位置（SYSTEM 可写）：C:\ProgramData\RealESRGuiSoft\watchdog\
# 日志：C:\ProgramData\RealESRGuiSoft\logs\gpu-watchdog.log
# 状态：C:\ProgramData\RealESRGuiSoft\logs\gpu-watchdog-status.json

[CmdletBinding()]
param(
	[ValidateSet('Install', 'Uninstall', 'Status', 'Preview', 'RunOnce')]
	[string]$Action = 'Install',
	[string]$TaskName = 'RealESRGuiSoft\GpuDriverWatchdog',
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
$targetScript = Join-Path $InstallDir 'gpu-watchdog.ps1'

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
function Test-IsAdmin
{
	$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
	$principal = New-Object Security.Principal.WindowsPrincipal($identity)
	return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Invoke-ElevatedInstall
{
	$pwshPath = Join-Path $PSHOME 'pwsh.exe'
if (-not (Test-Path $pwshPath)) { $pwshPath = (Get-Command pwsh).Source }
	$arguments = @(
		'-NoProfile', '-ExecutionPolicy', 'Bypass',
		'-File', "`"$PSCommandPath`"",
		'-Action', $Action,
		'-IntervalSeconds', $IntervalSeconds.ToString(),
		'-HangConfirmSeconds', $HangConfirmSeconds.ToString()
	)
	Write-Host '需要管理员权限，正在请求提权（请在 UAC 窗口点「是」）…' -ForegroundColor Yellow
	$process = Start-Process -FilePath $pwshPath -ArgumentList $arguments -Verb RunAs -Wait -PassThru
	return $process.ExitCode
}

function Get-TaskInfo
{
	$task = Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
	if (-not $task)
	{
		return $null
	}
	$info = Get-ScheduledTaskInfo -TaskName $TaskName -ErrorAction SilentlyContinue
	return [pscustomobject]@{
		State = $task.State
		LastRunTime = $info.LastRunTime
		LastTaskResult = $info.LastTaskResult
		NumberOfMissedRuns = $info.NumberOfMissedRuns
	}
}

function Show-Status
{
	Write-Host "=== 看门狗任务：$TaskName ==="
	$info = Get-TaskInfo
	if (-not $info)
	{
		Write-Host '  未安装（运行 -Action Install 安装，需要管理员）' -ForegroundColor Yellow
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
	Write-Host ("  计划任务名 : {0}" -f $TaskName)
	Write-Host ("  运行身份   : SYSTEM（最高权限，开机自启，异常自动重启）")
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
	$pwshPath = Join-Path $PSHOME 'pwsh.exe'
if (-not (Test-Path $pwshPath)) { $pwshPath = (Get-Command pwsh).Source }
	& $pwshPath -NoProfile -ExecutionPolicy Bypass -File $watchdogSource -Once -DryRun -LogPath (Join-Path $env:TEMP 'gpu-watchdog-runonce.log')
	exit $LASTEXITCODE
}

if (-not (Test-IsAdmin))
{
	if (-not $Elevate -and -not $Force)
	{
		Write-Host '当前不是管理员权限。' -ForegroundColor Yellow
		Write-Host "将自动请求提权后再执行 -Action $Action（在 UAC 窗口点「是」）。" -ForegroundColor Yellow
	}
	$exitCode = Invoke-ElevatedInstall
	exit $exitCode
}

# 后续步骤需要管理员权限
if ($Action -eq 'Uninstall')
{
	$task = Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
	if ($task)
	{
		Stop-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
		Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false
		Write-Host "已卸载计划任务: $TaskName" -ForegroundColor Green
	}
	else
	{
		Write-Host "计划任务不存在: $TaskName"
	}
	Write-Host "（保留安装目录与日志：$InstallDir / $logDir）"
	exit 0
}

# Install
New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
Copy-Item -LiteralPath $watchdogSource -Destination $targetScript -Force

$taskShell = Get-TaskShellPath
$pwshPath = $taskShell
$argument = '-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "{0}" -LogPath "{1}" -IntervalSeconds {2} -HangConfirmSeconds {3}' -f
	$targetScript, $logPath, $IntervalSeconds, $HangConfirmSeconds

$action = New-ScheduledTaskAction -Execute $pwshPath -Argument $argument -WorkingDirectory $InstallDir
$trigger = New-ScheduledTaskTrigger -AtStartup
$principal = New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount -RunLevel Highest
$settings = New-ScheduledTaskSettingsSet `
	-AllowStartIfOnBatteries `
	-DontStopIfGoingOnBatteries `
	-StartWhenAvailable `
	-ExecutionTimeLimit ([TimeSpan]::Zero) `
	-RestartCount 999 `
	-RestartInterval (New-TimeSpan -Minutes 1) `
	-MultipleInstances IgnoreNew

Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Principal $principal -Settings $settings -Force | Out-Null
Start-ScheduledTask -TaskName $TaskName

Write-Host "已安装看门狗计划任务: $TaskName" -ForegroundColor Green
Write-Host ("  脚本: {0}" -f $targetScript)
Write-Host ("  日志: {0}" -f $logPath)
Write-Host ("  状态: {0}" -f $statusPath)
Write-Host ''
Start-Sleep -Seconds 3
Show-Status
exit 0




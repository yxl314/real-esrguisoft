# 显卡驱动看门狗（常驻守护）
#
# 背景：本机（RTX 5070 Ti Laptop）存在 NVIDIA 驱动挂死历史：GPU 挂起后系统不会
# 自动恢复（TdrDelay=10 + 独显直连），表现为 nvidia-smi 永久挂起、引擎进程卡死、
# 文件系统/网络同步变慢，最后只能强制重启整机。2026-11-28 再次发生并导致硬重启。
#
# 本脚本是**常驻看门狗**（由 tools\install-gpu-watchdog.ps1 注册为 SYSTEM 计划任务，
# 开机自启、崩溃自动重启，等价于系统服务）：
#   1. 每 IntervalSeconds 秒探活一次（nvidia-smi，带超时）；
#   2. 探活失败 → 等 HangConfirmSeconds（默认 15s）再确认一次；
#      15s 内自行恢复则仅记录，不干预；
#   3. 确认挂死 → 接管恢复：结束残留引擎进程 → nvidia-smi --gpu-reset（尽力）→
#      pnputil /restart-device 重启 NVIDIA 显示设备 → 兜底 Disable/Enable + 重启
#      NVIDIA 服务 → 复验；
#   4. 恢复失败按指数退避重试（最多 10 分钟一次），持续写日志/状态文件；
#   5. 同时监控 nvlddmkm 153 事件增量：只告警（此时 GPU 可能仍可用），不自动重启。
#
# 用法（安装后由计划任务自动运行，无需人工）：
#   pwsh -File tools\gpu-watchdog.ps1                 # 常驻（需管理员才能恢复设备）
#   pwsh -File tools\gpu-watchdog.ps1 -Once           # 单次检查（测试用）
#   pwsh -File tools\gpu-watchdog.ps1 -DryRun -Once -SimulateHang  # 演练恢复流程但不真重启设备
#
# 注意：
#   - 重启显示设备需要管理员权限；非管理员仍会持续监测并记录，但不会执行设备重启。
#   - 屏幕会短暂闪烁/黑屏 1-3 秒属正常现象。
#   - 若整机内核已卡死到无法调度本进程，任何看门狗都无法挽救；这是最后一道防线。

[CmdletBinding()]
param(
	[int]$IntervalSeconds = 5,
	[int]$HangConfirmSeconds = 15,
	[int]$RecoveryCooldownSeconds = 180,
	[int]$Event153WindowSeconds = 90,
	[int]$Event153Threshold = 12,
	[switch]$NoProactiveRecovery,
	[switch]$SimulateEvent153Burst,
	[int]$MaxIterations = 0,
	[int]$DegradedEscalationSeconds = 600,
	[string]$LogPath = '',
	[string]$StatusPath = '',
	[switch]$DryRun,
	[switch]$Once,
	[switch]$SimulateHang,
	[switch]$VerboseOutput
)

$ErrorActionPreference = 'Continue'
$script:RecoveryAttempts = 0
$script:SimulatedRecovered = $false
$script:LastEvent153 = -1
$script:LastHeartbeat = Get-Date
$script:Event153Burst = New-Object System.Collections.ArrayList
$script:Event153Rate = 0
$script:Degraded = $false
$script:DegradedSince = $null
$script:LastProactiveRecoveryAt = [datetime]::MinValue
$script:LastCooldownWarnAt = [datetime]::MinValue
$script:Iteration = 0
$script:SimulatedBurstPerIteration = if ($SimulateEvent153Burst) { 3 } else { 0 }

function Get-DefaultDataDir
{
	# 计划任务以 SYSTEM 运行：ProgramData 可写；普通用户回退到 LOCALAPPDATA。
	$candidates = @(
		(Join-Path $env:ProgramData 'RealESRGuiSoft'),
		(Join-Path $env:LOCALAPPDATA 'RealESRGuiSoft')
	)
	foreach ($dir in $candidates)
	{
		try
		{
			New-Item -ItemType Directory -Force -Path (Join-Path $dir 'logs') | Out-Null
			return $dir
		}
		catch { }
	}
	return $env:TEMP
}

if (-not $LogPath)
{
	$LogPath = Join-Path (Get-DefaultDataDir) 'logs\gpu-watchdog.log'
}
if (-not $StatusPath)
{
	$StatusPath = Join-Path (Split-Path -Parent $LogPath) 'gpu-watchdog-status.json'
}
try
{
	New-Item -ItemType Directory -Force -Path (Split-Path -Parent $LogPath) | Out-Null
}
catch { }

function Write-Log([string]$level, [string]$message)
{
	$line = "[{0}] [{1}] {2}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $level, $message
	Write-Host $line
	try
	{
		# 简单轮转：超过 5MB 移走旧日志
		if ((Test-Path $LogPath) -and ((Get-Item $LogPath).Length -gt 5MB))
		{
			Move-Item $LogPath ($LogPath + '.1') -Force -ErrorAction SilentlyContinue
		}
		Add-Content -LiteralPath $LogPath -Value $line -Encoding utf8 -ErrorAction SilentlyContinue
	}
	catch { }
}

function Write-Status([string]$state, [string]$detail)
{
	$status = [ordered]@{
		state = $state
		detail = $detail
		updated_at = (Get-Date).ToString('o')
		pid = $PID
		recovery_attempts = $script:RecoveryAttempts
		last_recovery_ok = $script:LastRecoveryOk
		last_recovery_at = $script:LastRecoveryAt
		event153_total = $script:LastEvent153
		event153_rate = $script:Event153Rate
		degraded = [bool]$script:Degraded
		dry_run = [bool]$DryRun
	}
	try
	{
		$status | ConvertTo-Json -Compress | Set-Content -LiteralPath $StatusPath -Encoding utf8 -ErrorAction SilentlyContinue
	}
	catch { }
}

function Test-IsAdmin
{
	$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
	$principal = New-Object Security.Principal.WindowsPrincipal($identity)
	return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Test-GpuHealthy([int]$timeoutSeconds = 8)
{
	if ($SimulateHang -and -not $script:SimulatedRecovered)
	{
		return @{ Healthy = $false; Detail = '模拟挂死（-SimulateHang）' }
	}
	# nvidia-smi 在驱动挂死时会永久阻塞：独立进程 + 超时判定。
	$tempOut = Join-Path $env:TEMP ("gpu-watchdog-smi-{0}.txt" -f $PID)
	Remove-Item $tempOut -Force -ErrorAction SilentlyContinue
	try
	{
		$process = Start-Process -FilePath 'nvidia-smi.exe' `
			-ArgumentList '--query-gpu=name,temperature.gpu,memory.used', '--format=csv,noheader' `
			-PassThru -NoNewWindow -RedirectStandardOutput $tempOut -RedirectStandardError "$tempOut.err" -ErrorAction Stop
	}
	catch
	{
		return @{ Healthy = $false; Detail = "无法启动 nvidia-smi: $($_.Exception.Message)" }
	}
	$deadline = (Get-Date).AddSeconds($timeoutSeconds)
	while (-not $process.HasExited -and (Get-Date) -lt $deadline)
	{
		Start-Sleep -Milliseconds 200
	}
	if (-not $process.HasExited)
	{
		try { $process.Kill() } catch { }
		return @{ Healthy = $false; Detail = "nvidia-smi 超过 ${timeoutSeconds}s 无响应（疑似驱动挂死）" }
	}
	$detail = ''
	try
	{
		$outText = ''
		if (Test-Path $tempOut) { $outText = (Get-Content $tempOut -Raw -ErrorAction SilentlyContinue) }
		$errText = ''
		if (Test-Path "$tempOut.err") { $errText = (Get-Content "$tempOut.err" -Raw -ErrorAction SilentlyContinue) }
		$detail = (($outText + ' ' + $errText).Trim() -replace "`r?`n", ' ')
	}
	catch { }
	$exitCode = $process.ExitCode
	# 严格判定：nvidia-smi 必须返回真实 GPU 信息；NVML 初始化失败 / 权限不足 / 未找到设备
	# 都视为「不健康」。2026-11-28 实测：旧实现把 "Failed to initialize NVML" 当成健康，
	# 导致主动恢复后误报成功、显示设备停留在 Code 43。
	if ($exitCode -ne 0)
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

function Get-Event153Count
{
	try
	{
		$events = Get-WinEvent -FilterHashtable @{
			LogName = 'System'
			StartTime = (Get-Date).Date
			ProviderName = 'nvlddmkm'
		} -ErrorAction SilentlyContinue | Where-Object { $_.Id -eq 153 }
		return @($events).Count
	}
	catch
	{
		return -1
	}
}

function Get-EngineProcesses
{
	return @(Get-Process -Name 'realesrgan-ncnn-vulkan', 'rife-ncnn-vulkan', 'realcugan-ncnn-vulkan', 'waifu2x-ncnn-vulkan', 'realsr-ncnn-vulkan' -ErrorAction SilentlyContinue)
}

function Stop-EngineProcesses
{
	$killed = 0
	foreach ($process in (Get-EngineProcesses))
	{
		try
		{
			Write-Log 'WARN' ("结束残留引擎进程: {0} (PID {1})" -f $process.ProcessName, $process.Id)
			Stop-Process -Id $process.Id -Force -ErrorAction Stop
			$killed++
		}
		catch
		{
			Write-Log 'WARN' ("结束进程 {0} 失败: {1}" -f $process.Id, $_.Exception.Message)
		}
	}
	return $killed
}

function Restart-NvidiaDisplayDevice
{
	$devices = @(Get-PnpDevice -Class Display -ErrorAction SilentlyContinue |
		Where-Object { $_.InstanceId -like 'PCI\VEN_10DE*' })
	if (-not $devices)
	{
		Write-Log 'ERROR' '未找到 NVIDIA 显示设备（PCI\VEN_10DE*），无法重启驱动'
		return $false
	}
	$allOk = $true
	foreach ($device in $devices)
	{
		$instanceId = $device.InstanceId
		Write-Log 'INFO' ("重启显示设备: {0}" -f $instanceId)
		$ok = $false
		try
		{
			$output = & pnputil /restart-device "$instanceId" 2>&1
			Write-Log 'INFO' ("pnputil: {0}" -f (($output | Out-String).Trim() -replace "`r?`n", ' | '))
			$ok = ($LASTEXITCODE -eq 0)
		}
		catch
		{
			Write-Log 'WARN' ("pnputil 失败: {0}" -f $_.Exception.Message)
		}
		if (-not $ok)
		{
			try
			{
				Disable-PnpDevice -InstanceId $instanceId -Confirm:$false -ErrorAction Stop
				Start-Sleep -Seconds 2
				Enable-PnpDevice -InstanceId $instanceId -Confirm:$false -ErrorAction Stop
				Start-Sleep -Seconds 2
				$ok = $true
			}
			catch
			{
				Write-Log 'ERROR' ("Disable/Enable 设备失败: {0}" -f $_.Exception.Message)
			}
		}
		if (-not $ok)
		{
			$allOk = $false
		}
	}
	return $allOk
}

function Restart-NvidiaServices
{
	foreach ($serviceName in @('NVDisplay.ContainerLocalSystem', 'NVHostService'))
	{
		if (-not (Get-Service -Name $serviceName -ErrorAction SilentlyContinue))
		{
			continue
		}
		try
		{
			Write-Log 'INFO' ("重启服务: {0}" -f $serviceName)
			Restart-Service -Name $serviceName -Force -ErrorAction Stop
		}
		catch
		{
			Write-Log 'WARN' ("服务 {0} 重启失败（可忽略）: {1}" -f $serviceName, $_.Exception.Message)
		}
	}
}

function Invoke-GpuRecovery
{
	$script:RecoveryAttempts++
	$script:LastRecoveryAt = (Get-Date).ToString('o')
	Write-Log 'WARN' ("=== 开始驱动恢复（第 {0} 次，DryRun={1}）===" -f $script:RecoveryAttempts, [bool]$DryRun)

	Stop-EngineProcesses | Out-Null

	if ($DryRun)
	{
		Write-Log 'INFO' '[DryRun] 跳过 nvidia-smi --gpu-reset / 显示设备重启 / 服务重启'
		if ($SimulateHang)
		{
			# 演练模式：恢复动作已跳过，模拟"恢复成功"以便验证完整状态机。
			$script:SimulatedRecovered = $true
		}
	}
	else
	{
		try
		{
			$reset = & nvidia-smi --gpu-reset 2>&1
			Write-Log 'INFO' ("nvidia-smi --gpu-reset: {0}" -f (($reset | Out-String).Trim() -replace "`r?`n", ' | '))
		}
		catch
		{
			Write-Log 'INFO' 'nvidia-smi --gpu-reset 不可用（消费级卡通常不支持）'
		}
		Restart-NvidiaDisplayDevice | Out-Null
		Restart-NvidiaServices
	}

	Start-Sleep -Seconds 3
	$verify = Test-GpuHealthy -timeoutSeconds 10
	$ok = $verify.Healthy
	$script:LastRecoveryOk = $ok
	$script:LastRecoveryAt = (Get-Date).ToString('o')

	if ($ok)
	{
		Write-Log 'OK' ("驱动已恢复：{0}" -f $verify.Detail)
		$script:RecoveryAttempts = 0
		if ($SimulateHang)
		{
			$script:SimulatedRecovered = $true
		}
	}
	else
	{
		Write-Log 'ERROR' ("恢复失败：{0}；将按退避重试（建议同时结束 GamePP/VMware 等 GPU 占用，仍失败请人工重启）" -f $verify.Detail)
	}
	return $ok
}

function Get-RecoveryBackoffSeconds
{
	# 连续失败时指数退避：3 分钟、6 分钟、10 分钟封顶，避免把系统拖死。
	$base = [Math]::Max(60, $RecoveryCooldownSeconds)
	$exponent = [Math]::Min(3, $script:RecoveryAttempts)
	return [Math]::Min(600, $base * [Math]::Pow(2, $exponent))
}

# ---------------------------------------------------------------------------
# 单次模式（测试/自检）：-Once
# ---------------------------------------------------------------------------
Write-Log 'INFO' ("看门狗启动 (PID={0}, admin={1}, interval={2}s, confirm={3}s, dryrun={4}, once={5}, simulate={6})" -f
	$PID, (Test-IsAdmin), $IntervalSeconds, $HangConfirmSeconds, [bool]$DryRun, [bool]$Once, [bool]$SimulateHang)
$script:LastEvent153 = Get-Event153Count
$script:LastRecoveryOk = $null
$script:LastRecoveryAt = ''

if ($Once)
{
	$health = Test-GpuHealthy
	Write-Log 'INFO' ("单次检查：healthy={0} detail={1}" -f $health.Healthy, $health.Detail)
	Write-Status $(if ($health.Healthy) { 'healthy' } else { 'unhealthy' }) $health.Detail
	if ($health.Healthy) { exit 0 }
	if ($DryRun -and $SimulateHang)
	{
		Write-Log 'WARN' ("等待 {0}s 后二次确认…" -f $HangConfirmSeconds)
		Start-Sleep -Seconds $HangConfirmSeconds
		$confirm = Test-GpuHealthy
		Write-Log 'WARN' ("二次确认：healthy={0} detail={1}" -f $confirm.Healthy, $confirm.Detail)
		if ($confirm.Healthy)
		{
			Write-Log 'OK' '二次确认时已恢复，不干预'
			exit 0
		}
		$recovered = Invoke-GpuRecovery
		Write-Status $(if ($recovered) { 'recovered' } else { 'recovery_failed' }) 'DryRun+SimulateHang 演练'
		if ($recovered) { exit 0 } else { exit 3 }
	}
	Write-Status 'unhealthy' $health.Detail
	exit 2
}

# ---------------------------------------------------------------------------
# 常驻循环
# ---------------------------------------------------------------------------
$exitRequested = $false
$script:Event153Rate = 0
while (-not $exitRequested)
{
		$script:Iteration++
		if ($MaxIterations -gt 0 -and $script:Iteration -gt $MaxIterations)
		{
			Write-Log 'INFO' ("达到 -MaxIterations={0}，测试模式退出" -f $MaxIterations)
			break
		}
	try
	{
		$health = Test-GpuHealthy
		$now = Get-Date

		# ---- nvlddmkm 153 前兆速率（滑动窗口）：本机两次事故都在硬挂前出现 153 风暴 ----
		$event153 = Get-Event153Count
		$delta153 = 0
		if ($event153 -ge 0 -and $script:LastEvent153 -ge 0)
		{
			$delta153 = [Math]::Max(0, $event153 - $script:LastEvent153)
		}
		if ($delta153 -gt 0)
		{
			for ($i = 0; $i -lt [Math]::Min($delta153, 200); $i++)
			{
				[void]$script:Event153Burst.Add($now)
			}
		}
		if ($event153 -ne $script:LastEvent153) { $script:LastEvent153 = $event153 }
		if ($script:SimulatedBurstPerIteration -gt 0)
		{
			for ($i = 0; $i -lt $script:SimulatedBurstPerIteration; $i++)
			{
				[void]$script:Event153Burst.Add($now)
			}
		}
		while ($script:Event153Burst.Count -gt 0 -and ($now - $script:Event153Burst[0]).TotalSeconds -gt $Event153WindowSeconds)
		{
			$script:Event153Burst.RemoveAt(0)
		}
		$script:Event153Rate = $script:Event153Burst.Count

		# ---- 前兆阶段主动降载 / 恢复（早于 nvidia-smi 探活失败，抢在整机被拖死之前）----
		if (-not $NoProactiveRecovery -and $script:Event153Rate -ge $Event153Threshold)
		{
			if (-not $script:Degraded)
			{
				$script:Degraded = $true
				$script:DegradedSince = $now
				Write-Log 'ERROR' ("驱动不稳定前兆：{0}s 内 nvlddmkm 153 新增 {1} 条（阈值 {2}）→ 立即结束残留引擎负载" -f
					$Event153WindowSeconds, $script:Event153Rate, $Event153Threshold)
				$killed = Stop-EngineProcesses
				Write-Log 'WARN' ("已结束残留引擎进程 {0} 个；观察 {1}s 是否回落" -f $killed, $HangConfirmSeconds)
				Write-Status 'degraded' ("153 前兆 {0}/{1}s，已降载" -f $script:Event153Rate, $Event153WindowSeconds)
			}
			elseif ($health.Healthy -and $script:DegradedSince)
			{
				$degradedSeconds = ($now - $script:DegradedSince).TotalSeconds
				$rateStillHigh = $script:Event153Rate -ge $Event153Threshold
				if ($degradedSeconds -ge $DegradedEscalationSeconds -and $rateStillHigh -and
					($now - $script:LastProactiveRecoveryAt).TotalSeconds -ge $RecoveryCooldownSeconds)
				{
					# 降载后前兆长时间不回落 → 才升级为重启显示设备。
					# v2.0 曾在"探活仍正常"时 15s 就重启设备，实测可能把显卡留在 Code 43；
					# v2.1 规则：探活正常时只降载观察，不轻易重置设备。
					Write-Log 'ERROR' ("153 前兆持续 {0:N0}s 未回落，升级为重启 NVIDIA 显示设备" -f $degradedSeconds)
					$script:LastProactiveRecoveryAt = $now
					Write-Status 'recovering' '153 前兆持续，升级恢复'
					$proactiveOk = Invoke-GpuRecovery
					$script:Event153Burst.Clear()
					$script:Event153Rate = 0
					Write-Status $(if ($proactiveOk) { 'recovered' } else { 'recovery_failed' }) '前兆阶段升级恢复'
				}
				elseif (((Get-Date) - $script:LastCooldownWarnAt).TotalSeconds -ge 60)
				{
					Write-Log 'WARN' ("驱动前兆持续（{0:N0}s，速率 {1}）：已降载观察中，探活仍正常，暂不重启显示设备" -f $degradedSeconds, $script:Event153Rate)
					$script:LastCooldownWarnAt = Get-Date
					Write-Status 'degraded' ("153 前兆持续（{0:N0}s），已降载观察" -f $degradedSeconds)
				}
			}
		}
		elseif ($script:Degraded -and $script:Event153Rate -lt [Math]::Max(1, [int]($Event153Threshold / 2)))
		{
			Write-Log 'OK' ("驱动前兆已回落（{0}s 内 {1} 条）" -f $Event153WindowSeconds, $script:Event153Rate)
			$script:Degraded = $false
			$script:DegradedSince = $null
		}

		if ($health.Healthy)
		{
			Write-Status $(if ($script:Degraded) { 'degraded' } else { 'healthy' }) $health.Detail
			if (((Get-Date) - $script:LastHeartbeat).TotalSeconds -ge 60)
			{
				Write-Log 'INFO' ("心跳：{0}" -f $health.Detail)
				$script:LastHeartbeat = Get-Date
			}
			Start-Sleep -Seconds $IntervalSeconds
			continue
		}

		# ---- 探活失败 → 15s 二次确认 → 仍失败则恢复 ----
		Write-Log 'WARN' ("探活失败：{0}；等待 {1}s 后二次确认" -f $health.Detail, $HangConfirmSeconds)
		Write-Status 'suspected' $health.Detail
		Start-Sleep -Seconds $HangConfirmSeconds
		$confirm = Test-GpuHealthy
		if ($confirm.Healthy)
		{
			Write-Log 'OK' ("二次确认已恢复（自发恢复）：{0}" -f $confirm.Detail)
			Write-Status 'healthy' $confirm.Detail
			Start-Sleep -Seconds $IntervalSeconds
			continue
		}

		Write-Log 'ERROR' ("确认 GPU 挂死：{0}" -f $confirm.Detail)
		Write-Status 'recovering' $confirm.Detail
		$recovered = Invoke-GpuRecovery
		if ($recovered)
		{
			$script:Event153Burst.Clear()
			Write-Status 'recovered' '恢复成功'
		}
		else
		{
			$backoff = Get-RecoveryBackoffSeconds
			Write-Status 'recovery_failed' ("恢复失败，{0}s 后重试" -f $backoff)
			Write-Log 'WARN' ("{0}s 后再次尝试恢复" -f $backoff)
			Start-Sleep -Seconds $backoff
		}
	}
	catch
	{
		# 看门狗自身绝不能退出：记录后继续。
		Write-Log 'ERROR' ("看门狗循环异常: {0}" -f $_.Exception.Message)
		Start-Sleep -Seconds 10
	}
}


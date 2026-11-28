#Requires -Version 5.1
<#
.SYNOPSIS
    下载多引擎（RIFE / Real-CUGAN / waifu2x / RealSR）到 bin/<family>/。

.DESCRIPTION
    本项目除 Real-ESRGAN（已随仓库入库）外，其余引擎体积大、不入库，由本脚本
    按需下载到 bin/<family>/：

        bin/rife/       rife-ncnn-vulkan(.exe)       rife-v4.6/ ...
        bin/realcugan/  realcugan-ncnn-vulkan(.exe)  models-se/ models-pro/ ...
        bin/waifu2x/    waifu2x-ncnn-vulkan(.exe)    models-cunet/ ...
        bin/realsr/     realsr-ncnn-vulkan(.exe)     models-DF2K/ ...

    行为约定：
      - 幂等：目标布局（可执行文件 + 应用实际用到的关键模型权重）完整时跳过；
        -Force 强制重新下载（目标是 junction / 符号链接时拒绝覆盖）。
      - 通过 GitHub API 解析 release 资产名（不硬编码版本号，资产改名不会失效）；
        -Tag 可锁定版本；GITHUB_TOKEN 可缓解 API 限流。
      - 下载后在临时目录解压，复制“可执行文件所在目录”的全部内容，再做布局校验；
        校验失败会列出缺失文件，便于排查损坏 / 被墙的下载。
      - 离线 / 镜像：
          $env:RESR_ENGINE_ARCHIVE_DIR  本地压缩包目录（设置后不联网，直接解压安装）
          $env:RESR_ENGINE_MIRROR       下载 URL 前缀（例如 https://ghproxy.com/）
      - 不下载 realesrgan（已入库）。

.PARAMETER Destination
    目标 bin 目录（默认 <仓库根>/bin）。

.PARAMETER Engine
    要安装的引擎名，可多个；默认全部四个（rife / realcugan / waifu2x / realsr）。

.PARAMETER Tag
    Release tag（默认 latest）。

.PARAMETER Force
    布局已完整也重新下载安装（junction / 符号链接目标仍然拒绝覆盖）。

.PARAMETER CheckOnly
    只检查已安装布局（不联网、不写文件）；有缺失时退出码 1。

.EXAMPLE
    tools/fetch-engines.ps1

.EXAMPLE
    tools/fetch-engines.ps1 -Engine rife,waifu2x -CheckOnly

.EXAMPLE
    $env:RESR_ENGINE_ARCHIVE_DIR = 'D:\offline-engines'
    tools/fetch-engines.ps1 -Force
#>
[CmdletBinding()]
param(
    [string]$Destination = '',
    [string[]]$Engine = @('rife', 'realcugan', 'waifu2x', 'realsr'),
    [string]$Tag = 'latest',
    [switch]$Force,
    [switch]$CheckOnly
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

# GitHub 自 2022 起只接受 TLS 1.2+；Windows PowerShell 5.1 需要显式启用。
try
{
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
}
catch
{
    # PowerShell 7 默认已是安全协议，忽略即可
}

$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrEmpty($Destination))
{
    $Destination = Join-Path $RepoRoot 'bin'
}
$Destination = [System.IO.Path]::GetFullPath($Destination)

# 按宿主平台选择 release 资产与可执行文件名（.ps1 主要面向 Windows，但 pwsh
# 在 Linux/macOS 上也能工作）。
$IsWindowsHost = $true
if (Get-Variable -Name IsWindows -ErrorAction SilentlyContinue)
{
    $IsWindowsHost = $IsWindows
}
if ($IsWindowsHost)
{
    $AssetPlatform = 'windows'
    $ExeSuffix = '.exe'
}
elseif ($IsLinux)
{
    $AssetPlatform = 'ubuntu'
    $ExeSuffix = ''
}
else
{
    $AssetPlatform = 'macos'
    $ExeSuffix = ''
}

# 引擎定义：repo 用于解析 release；Required 是相对 bin/<family>/ 的布局校验清单
# （可执行文件 + 应用实际用到的默认模型权重；不要求必须存在的其它模型目录
#   缺了只会让 UI 少展示对应模型，不会阻止安装）。
$EngineDefinitions = @(
    [pscustomobject]@{
        Name     = 'rife'
        Repo     = 'nihui/rife-ncnn-vulkan'
        Required = @(
            "rife-ncnn-vulkan$ExeSuffix"
            'rife-v4.6/flownet.param'
            'rife-v4.6/flownet.bin'
        )
    }
    [pscustomobject]@{
        Name     = 'realcugan'
        Repo     = 'nihui/realcugan-ncnn-vulkan'
        Required = @(
            "realcugan-ncnn-vulkan$ExeSuffix"
            'models-se/up2x-no-denoise.param'
            'models-se/up2x-no-denoise.bin'
            'models-pro/up2x-no-denoise.param'
            'models-pro/up2x-no-denoise.bin'
        )
    }
    [pscustomobject]@{
        Name     = 'waifu2x'
        Repo     = 'nihui/waifu2x-ncnn-vulkan'
        Required = @(
            "waifu2x-ncnn-vulkan$ExeSuffix"
            'models-cunet/noise0_scale2.0x_model.param'
            'models-cunet/noise0_scale2.0x_model.bin'
        )
    }
    [pscustomobject]@{
        Name     = 'realsr'
        Repo     = 'nihui/realsr-ncnn-vulkan'
        Required = @(
            "realsr-ncnn-vulkan$ExeSuffix"
            'models-DF2K/x4.param'
            'models-DF2K/x4.bin'
        )
    }
)

# 返回目录下缺失的必需文件相对路径列表（空 = 布局完整）。
function Get-MissingLayoutFiles
{
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [Parameter(Mandatory = $true)][object]$Definition
    )

    $missing = @()
    foreach ($relative in $Definition.Required)
    {
        $path = Join-Path $Root $relative
        if (-not (Test-Path -LiteralPath $path -PathType Leaf))
        {
            $missing += $relative
        }
    }
    return $missing
}

# 目标是 junction / 符号链接时拒绝覆盖：开发机的 bin/<family> 常是指向真实
# 引擎目录的 junction，复制进去会污染用户的原目录。
function Test-IsReparsePoint
{
    param([Parameter(Mandatory = $true)][string]$Path)

    if (-not (Test-Path -LiteralPath $Path))
    {
        return $false
    }
    $item = Get-Item -LiteralPath $Path -Force
    return [bool]($item.Attributes -band [System.IO.FileAttributes]::ReparsePoint)
}

# 通过 GitHub API 找到匹配资产名的下载地址（不硬编码版本号）。
function Resolve-ReleaseAssetUrl
{
    param(
        [Parameter(Mandatory = $true)][string]$Repo,
        [Parameter(Mandatory = $true)][string]$ReleaseTag,
        [Parameter(Mandatory = $true)][string]$AssetPattern
    )

    $headers = @{
        'User-Agent' = 'resr-fetch-engines'
        'Accept'     = 'application/vnd.github+json'
    }
    $token = $env:GITHUB_TOKEN
    if (-not [string]::IsNullOrEmpty($token))
    {
        $headers['Authorization'] = "Bearer $token"
    }

    if ($ReleaseTag -eq 'latest')
    {
        $apiUrl = "https://api.github.com/repos/$Repo/releases/latest"
    }
    else
    {
        $apiUrl = "https://api.github.com/repos/$Repo/releases/tags/$ReleaseTag"
    }

    Write-Host "  查询 release: $apiUrl"
    $release = Invoke-RestMethod -Uri $apiUrl -Headers $headers

    $available = @()
    foreach ($asset in $release.assets)
    {
        $available += $asset.name
        if ($asset.name -match $AssetPattern)
        {
            return $asset.browser_download_url
        }
    }
    throw "release '$($release.tag_name)' 中没有匹配 '$AssetPattern' 的资产。" +
        "可用资产: $($available -join ', ')"
}

# 在解压目录中定位引擎可执行文件，返回其所在目录（空 = 压缩包布局异常）。
function Get-EnginePayloadDirectory
{
    param(
        [Parameter(Mandatory = $true)][string]$ExtractedRoot,
        [Parameter(Mandatory = $true)][string]$ExecutableName
    )

    $executable = Get-ChildItem -LiteralPath $ExtractedRoot -Recurse -File -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -eq $ExecutableName } |
        Select-Object -First 1
    if ($null -eq $executable)
    {
        return $null
    }
    return $executable.Directory.FullName
}

# 单个引擎的安装流程；失败抛出带可读原因的异常，由主循环聚合。
function Install-Engine
{
    param(
        [Parameter(Mandatory = $true)][object]$Definition,
        [Parameter(Mandatory = $true)][string]$TargetDirectory,
        [Parameter(Mandatory = $true)][string]$WorkDirectory
    )

    $assetPattern = "^$([regex]::Escape($Definition.Name))-ncnn-vulkan-.+-$AssetPlatform\.zip$"
    $zipPath = Join-Path $WorkDirectory "$($Definition.Name).zip"
    $staging = Join-Path $WorkDirectory "$($Definition.Name)-extract"

    # 1) 取压缩包：优先本地离线目录，否则解析 GitHub release 并下载
    $archiveDirectory = $env:RESR_ENGINE_ARCHIVE_DIR
    if (-not [string]::IsNullOrEmpty($archiveDirectory))
    {
        if (-not (Test-Path -LiteralPath $archiveDirectory -PathType Container))
        {
            throw "RESR_ENGINE_ARCHIVE_DIR 不是目录: $archiveDirectory"
        }
        $localArchive = Get-ChildItem -LiteralPath $archiveDirectory -File |
            Where-Object { $_.Name -match $assetPattern } |
            Select-Object -First 1
        if ($null -eq $localArchive)
        {
            throw "本地压缩包目录中没有匹配 '$assetPattern' 的文件: " +
                $archiveDirectory
        }
        Write-Host "  使用本地压缩包: $($localArchive.FullName)"
        Copy-Item -LiteralPath $localArchive.FullName -Destination $zipPath -Force
    }
    else
    {
        $url = Resolve-ReleaseAssetUrl -Repo $Definition.Repo -ReleaseTag $Tag `
            -AssetPattern $assetPattern
        $mirror = $env:RESR_ENGINE_MIRROR
        if (-not [string]::IsNullOrEmpty($mirror))
        {
            $url = $mirror.TrimEnd('/') + '/' + $url
        }
        Write-Host "  下载: $url"
        Invoke-WebRequest -Uri $url -OutFile $zipPath -UseBasicParsing
    }

    # 2) 解压到临时目录并定位“可执行文件所在目录”（zip 通常带一层版本目录）
    Expand-Archive -LiteralPath $zipPath -DestinationPath $staging -Force
    $payload = Get-EnginePayloadDirectory -ExtractedRoot $staging `
        -ExecutableName $Definition.Required[0]
    if ([string]::IsNullOrEmpty($payload))
    {
        throw "压缩包布局异常：未找到 $($Definition.Required[0])"
    }

    # 3) 复制到目标目录（已确认不是 junction / 符号链接）并做布局校验
    New-Item -ItemType Directory -Path $TargetDirectory -Force | Out-Null
    Get-ChildItem -LiteralPath $payload -Force | ForEach-Object {
        Copy-Item -LiteralPath $_.FullName -Destination $TargetDirectory -Recurse -Force
    }
    $missing = @(Get-MissingLayoutFiles -Root $TargetDirectory -Definition $Definition |
        Where-Object { -not [string]::IsNullOrEmpty($_) })
    if ($missing.Count -gt 0)
    {
        throw "安装后布局校验失败，缺少: $($missing -join ', ')"
    }
    Write-Host "  已安装 $($Definition.Name) -> $TargetDirectory"
}

# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------
$definitionsByName = @{}
foreach ($definition in $EngineDefinitions)
{
    $definitionsByName[$definition.Name] = $definition
}

$failures = @()
$requested = @()
# 兼容 `pwsh -File ... -Engine waifu2x,realsr`（-File 模式不会把逗号拆成数组，
# 会整体作为一个字符串传入）与正常 PowerShell 调用的数组两种写法。
$engineNames = @()
foreach ($entry in $Engine)
{
    foreach ($single in ($entry -split ','))
    {
        $trimmed = $single.Trim()
        if (-not [string]::IsNullOrEmpty($trimmed))
        {
            $engineNames += $trimmed
        }
    }
}
foreach ($name in $engineNames)
{
    if ($name -eq 'realesrgan')
    {
        $failures += "realesrgan 已随仓库入库（bin/realesrgan），无需下载"
        continue
    }
    if (-not $definitionsByName.ContainsKey($name))
    {
        $supportedNames = ($definitionsByName.Keys | Sort-Object) -join ', '
        $failures += "未知引擎 '$name'（支持: $supportedNames）"
        continue
    }
    $requested += $name
}

Write-Host "引擎安装目标: $Destination"
$workDirectory = Join-Path ([System.IO.Path]::GetTempPath()) `
    ("resr-fetch-engines-" + ([guid]::NewGuid()).ToString('N'))
New-Item -ItemType Directory -Path $workDirectory -Force | Out-Null

try
{
    foreach ($name in $requested)
    {
        $definition = $definitionsByName[$name]
        $target = Join-Path $Destination $name
        Write-Host "[$name] $target"

        $missing = @()
        if (Test-Path -LiteralPath $target)
        {
            $missing = @(Get-MissingLayoutFiles -Root $target -Definition $definition |
                Where-Object { -not [string]::IsNullOrEmpty($_) })
        }
        else
        {
            $missing = @($definition.Required)
        }

        if ($missing.Count -eq 0 -and -not $Force)
        {
            Write-Host "  布局已完整，跳过（如需重装: -Force）"
            continue
        }
        if ($CheckOnly)
        {
            $reason = if ($missing.Count -gt 0)
            {
                "缺少: $($missing -join ', ')"
            }
            else
            {
                "布局完整（建议 -Force 验证安装流程）"
            }
            $failures += "$name -> $target ${reason}"
            continue
        }
        if (Test-IsReparsePoint -Path $target)
        {
            $failures += "$name -> $target 是 junction / 符号链接，拒绝覆盖。" +
                "请手动删除链接（保留真实目录）后重试"
            continue
        }

        try
        {
            Install-Engine -Definition $definition -TargetDirectory $target `
                -WorkDirectory $workDirectory
        }
        catch
        {
            $failures += "$name 安装失败: $($_.Exception.Message)"
        }
    }
}
finally
{
    Remove-Item -LiteralPath $workDirectory -Recurse -Force -ErrorAction SilentlyContinue
}

if ($failures.Count -gt 0)
{
    Write-Host ''
    Write-Host '安装结果:' -ForegroundColor Yellow
    foreach ($failure in $failures)
    {
        Write-Host "  - $failure" -ForegroundColor Yellow
    }
    exit 1
}

if ($CheckOnly)
{
    Write-Host ''
    Write-Host '全部引擎布局完整。' -ForegroundColor Green
}
else
{
    Write-Host ''
    Write-Host '完成。可用 `ctest -R resr_engine_tests` 验证引擎可用性探测。' -ForegroundColor Green
}
exit 0

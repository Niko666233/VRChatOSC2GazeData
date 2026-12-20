<#
  OSC2Gaze OpenXR API 层注册表维护（Windows）

    powershell -NoProfile -ExecutionPolicy Bypass -File layer_registry.ps1 -Action register
    powershell -NoProfile -ExecutionPolicy Bypass -File layer_registry.ps1 -Action unregister
    powershell -NoProfile -ExecutionPolicy Bypass -File layer_registry.ps1 -Action list

  为什么要动 HKLM 和顺序（实测 + Khronos loader 源码）：
    1. loader 读 Implicit 层时先枚举 HKLM，再枚举 HKCU；但进程处于高完整性
       （管理员运行的应用 / 以管理员启动的运行时）时只读 HKLM，完全不看 HKCU。
    2. 同一个键里的枚举顺序 = 值写入的先后顺序，不是字母序（实测），
       而 loader 把先找到的层放在链的最上面（离应用最近）。
       需要眼追数据的层（例如 Quad-Views-Foveated）只有排在我们下面，
       调用 xrGetSystemProperties / xrLocateSpace 时才会先经过本层、看到我们注入的数据。
    3. 所以注册时把自己放到 HKLM 的第 0 位，其余层保持原来的相对顺序。

  为什么还要复制到 Program Files：
    DLL 放在用户目录时，沙盒化的 MS Store 应用（如 OpenXR Tools for Windows Mixed
    Reality）可能加载不到它，API 层管理器也会给出警告。register 会把清单和 DLL
    复制到 -InstallDir（默认 C:\Program Files\OSC2Gaze\openxr_layer）再注册那个路径。
    重新编译 DLL 之后要再跑一次 register 才会更新 Program Files 里的副本。
#>
param(
    [ValidateSet('register', 'unregister', 'list')]
    [string]$Action = 'register',
    [string]$Manifest = '',
    [string]$InstallDir = 'C:\Program Files\OSC2Gaze\openxr_layer',
    [string]$Key = 'SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit',
    [ValidateSet('LocalMachine', 'CurrentUser')]
    [string]$Hive = 'LocalMachine',
    [switch]$NoElevate,
    [switch]$NoCopy
)

$ErrorActionPreference = 'Stop'

if (-not $Manifest) {
    $here = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Path }
    $Manifest = Join-Path $here 'openxr_layer.json'
}

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $p = New-Object Security.Principal.WindowsPrincipal($id)
    return $p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Get-Layers([string]$hiveName, [string]$keyPath) {
    $root = if ($hiveName -eq 'LocalMachine') { [Microsoft.Win32.Registry]::LocalMachine } else { [Microsoft.Win32.Registry]::CurrentUser }
    $out = @()
    $k = $null
    try {
        $k = $root.OpenSubKey($keyPath, $false)
        if ($null -eq $k) { return $out }
        foreach ($name in $k.GetValueNames()) {
            $out += [pscustomobject]@{ Name = $name; Value = [int]$k.GetValue($name) }
        }
    } finally {
        if ($k) { $k.Close() }
    }
    return $out
}

function Set-Layers([string]$hiveName, [string]$keyPath, $layers) {
    $root = if ($hiveName -eq 'LocalMachine') { [Microsoft.Win32.Registry]::LocalMachine } else { [Microsoft.Win32.Registry]::CurrentUser }
    $k = $root.CreateSubKey($keyPath)
    try {
        foreach ($n in @($k.GetValueNames())) { $k.DeleteValue($n, $false) }
        foreach ($layer in $layers) {
            $k.SetValue($layer.Name, [int]$layer.Value, [Microsoft.Win32.RegistryValueKind]::DWord)
        }
    } finally {
        if ($k) { $k.Close() }
    }
}

function Same-Path([string]$a, [string]$b) {
    return [string]::Equals($a, $b, [StringComparison]::OrdinalIgnoreCase)
}

if ($Action -eq 'list') {
    foreach ($h in 'LocalMachine', 'CurrentUser') {
        $layers = @(Get-Layers $h $Key)
        Write-Host ("--- {0} ({1}) ---" -f $h, $layers.Count)
        for ($i = 0; $i -lt $layers.Count; $i++) {
            $state = if ($layers[$i].Value -eq 0) { 'enabled ' } else { 'disabled' }
            Write-Host ("  [{0}] {1} {2}" -f $i, $state, $layers[$i].Name)
            if ($layers[$i].Name -like '*osc2gaze*') { Write-Host ("      ^ ours: {0}" -f $layers[$i].Name) }
        }
    }
    exit 0
}

# 注册 / 注销 LocalMachine 需要管理员：自己提权重跑一次
if (-not $NoElevate -and $Hive -eq 'LocalMachine' -and -not (Test-Admin)) {
    $me = if ($PSCommandPath) { $PSCommandPath } else { $MyInvocation.MyCommand.Path }
    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $me + '"'),
                 '-Action', $Action, '-Manifest', ('"' + $Manifest + '"'),
                 '-Key', ('"' + $Key + '"'), '-Hive', $Hive)
    if (-not $NoCopy) { $argList += @('-InstallDir', ('"' + $InstallDir + '"')) } else { $argList += '-NoCopy' }
    $p = Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList $argList -PassThru -Wait
    exit $p.ExitCode
}

$target = $Hive
$other = if ($Hive -eq 'LocalMachine') { 'CurrentUser' } else { 'LocalMachine' }
$tLayers = @(Get-Layers $target $Key)
$oLayerList = @(Get-Layers $other $Key)

if ($Action -eq 'register') {
    if (-not (Test-Path -LiteralPath $Manifest)) {
        Write-Host ("[错误] 找不到清单文件：{0}" -f $Manifest)
        exit 1
    }
    $srcDir = Split-Path -Parent $Manifest
    $srcDll = Join-Path $srcDir 'bin\OSC2GazeLayer.dll'
    if (-not (Test-Path -LiteralPath $srcDll)) {
        Write-Host ("[警告] 还没编译出 DLL：{0}（先跑 build.bat）" -f $srcDll)
    }

    $targetJson = $Manifest
    if (-not $NoCopy) {
        try {
            New-Item -ItemType Directory -Force -Path $InstallDir, (Join-Path $InstallDir 'bin') | Out-Null
            $targetJson = Join-Path $InstallDir 'openxr_layer.json'
            Copy-Item -LiteralPath $Manifest -Destination $targetJson -Force
            $dstDll = Join-Path $InstallDir 'bin\OSC2GazeLayer.dll'
            try {
                Copy-Item -LiteralPath $srcDll -Destination $dstDll -Force
            } catch {
                if (Test-Path -LiteralPath $dstDll) {
                    Write-Host ("[警告] 没能覆盖 {0}（可能被占用），沿用已有副本；关掉 OpenXR 应用后再跑一次可更新。" -f $dstDll)
                } else {
                    throw
                }
            }
            Write-Host ("[复制] 已安装到 {0}" -f $InstallDir)
        } catch {
            Write-Host ("[警告] 复制到 {0} 失败：{1}；继续用当前目录注册（沙盒应用可能读不到）" -f $InstallDir, $_.Exception.Message)
            $targetJson = $Manifest
        }
    }

    # 两个配置单元里所有指向本层的值都清掉（旧路径 / 旧位置），再把目标路径插到第 0 位
    $cleanTarget = @($tLayers | Where-Object { $_.Name -notlike '*osc2gaze*' })
    $cleanOther = @($oLayerList | Where-Object { $_.Name -notlike '*osc2gaze*' })
    $disabled = @($cleanTarget | Where-Object { $_.Value -ne 0 })
    $new = @([pscustomobject]@{ Name = $targetJson; Value = 0 }) + $cleanTarget

    Set-Layers $target $Key $new
    if ($cleanOther.Count -ne $oLayerList.Count) {
        try {
            Set-Layers $other $Key $cleanOther
            Write-Host ("[清理] 已移除 {0} 里的旧 OSC2Gaze 条目" -f $other)
        } catch {
            Write-Host ("[提示] {0} 里还有旧条目但改不动（需要管理员）：{1}" -f $other, $_.Exception.Message)
        }
    }

    Write-Host ("[完成] 已写入 {0}，并放在层链最上面（索引 0）：" -f $target)
    for ($i = 0; $i -lt $new.Count; $i++) {
        $tag = if ($i -eq 0) { '  <== OSC2Gaze' } else { '' }
        Write-Host ("  [{0}] {1}{2}" -f $i, $new[$i].Name, $tag)
    }
    if ($disabled.Count -gt 0) {
        Write-Host ("[注意] 下面这些层处于禁用状态（值=1），保持原样：")
        foreach ($d in $disabled) { Write-Host ("  {0}" -f $d.Name) }
    }
    Write-Host '重新启动 OpenXR 应用后生效。临时禁用本层：设环境变量 DISABLE_XR_API_LAYER_OSC2GAZE=1'
    exit 0
}

if ($Action -eq 'unregister') {
    $found = $false
    foreach ($pair in @(@($target, $tLayers), @($other, $oLayerList))) {
        $hiveName = $pair[0]
        $layers = @($pair[1])
        if (@($layers | Where-Object { $_.Name -like '*osc2gaze*' }).Count -gt 0) {
            $left = @($layers | Where-Object { $_.Name -notlike '*osc2gaze*' })
            Set-Layers $hiveName $Key $left
            Write-Host ("[完成] 已从 {0} 移除 OSC2Gaze 层" -f $hiveName)
            $found = $true
        }
    }
    if (-not $found) { Write-Host '[跳过] 两个配置单元里都没有 OSC2Gaze 层' }
    if (-not $NoCopy -and (Test-Path -LiteralPath $InstallDir)) {
        try {
            Remove-Item -LiteralPath $InstallDir -Recurse -Force
            Write-Host ("[清理] 已删除 {0}" -f $InstallDir)
        } catch {
            Write-Host ("[提示] 没能删除 {0}（DLL 可能被占用）" -f $InstallDir)
        }
    }
    exit 0
}

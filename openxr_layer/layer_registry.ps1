<#
  OSC2Gaze OpenXR API 层注册表维护（Windows，64 位 + 32 位）

    powershell -NoProfile -ExecutionPolicy Bypass -File layer_registry.ps1 -Action register
    powershell -NoProfile -ExecutionPolicy Bypass -File layer_registry.ps1 -Action unregister
    powershell -NoProfile -ExecutionPolicy Bypass -File layer_registry.ps1 -Action list

  几个实测/查源码得来的规则：
    1. loader 读 HKLM 的 Implicit 层；但 32 位进程看到的是 WOW6432Node 视图
       （HKLM\SOFTWARE\WOW6432Node\Khronos\OpenXR\1\ApiLayers\Implicit），
       所以 64 位层写 HKLM\SOFTWARE\...，32 位层写 WOW6432Node 那份，指向 x86 DLL。
       提权进程只读 HKLM，所以 HKCU 里残留的条目一律清掉。
    2. 同一个键里的枚举顺序 = 注册表值写入顺序；列表靠前的层更靠近应用。
    3. 我们提供 XR_EXT_eye_gaze_interaction，消费它的层（Quad-Views-Foveated、
       OpenXR-Toolkit）必须排在我们上面才能调用到我们的实现 —— 所以本层注册到
       **最后一位**（最靠近运行时），而不是最前面。层管理器（OpenXR-API-Layers-GUI）
       的规则就是 "quad_views_foveated must be above 提供 eye_gaze 的层"。
    4. DLL 放在用户目录时沙盒化的 MS Store 应用可能加载不到；register 会把
       清单和两个架构的 DLL 复制到 -InstallDir（默认 C:\Program Files\OSC2Gaze\openxr_layer）
       再注册那个路径。重新编译 DLL 之后要再跑一次 register 才会更新副本。
#>
param(
    [ValidateSet('register', 'unregister', 'list')]
    [string]$Action = 'register',
    [string]$Manifest = '',
    [string]$InstallDir = 'C:\Program Files\OSC2Gaze\openxr_layer',
    [string]$Key = '',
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
$Manifest32 = Join-Path (Split-Path -Parent $Manifest) 'openxr_layer_x86.json'

$Key64 = 'SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit'
$Key32 = 'SOFTWARE\WOW6432Node\Khronos\OpenXR\1\ApiLayers\Implicit'

# 测试模式：-Key 指定单个键（HKCU 里随便建一个，不需要管理员）
$testMode = [bool]$Key
if ($testMode) { $Key64 = $Key; $Key32 = $Key }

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

function Show-Key([string]$label, [string]$hiveName, [string]$keyPath) {
    $layers = @(Get-Layers $hiveName $keyPath)
    Write-Host ("--- {0} ({1}) ---" -f $label, $layers.Count)
    for ($i = 0; $i -lt $layers.Count; $i++) {
        $state = if ($layers[$i].Value -eq 0) { 'enabled ' } else { 'disabled' }
        $tag = if ($layers[$i].Name -like '*osc2gaze*') { '  <== ours' } else { '' }
        Write-Host ("  [{0}] {1} {2}{3}" -f $i, $state, $layers[$i].Name, $tag)
    }
}

if ($Action -eq 'list') {
    Show-Key 'HKLM 64-bit' 'LocalMachine' $Key64
    if (-not $testMode) { Show-Key 'HKLM 32-bit (WOW6432Node)' 'LocalMachine' $Key32 }
    if (-not $testMode) { Show-Key 'HKCU (should be empty)' 'CurrentUser' $Key64 }
    exit 0
}

# 写 LocalMachine 需要管理员：自己提权重跑一次
if (-not $NoElevate -and -not $testMode -and $Hive -eq 'LocalMachine' -and -not (Test-Admin)) {
    $me = if ($PSCommandPath) { $PSCommandPath } else { $MyInvocation.MyCommand.Path }
    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $me + '"'),
                 '-Action', $Action, '-Manifest', ('"' + $Manifest + '"'))
    if (-not $NoCopy) { $argList += @('-InstallDir', ('"' + $InstallDir + '"')) } else { $argList += '-NoCopy' }
    $p = Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList $argList -PassThru -Wait
    exit $p.ExitCode
}

if ($Action -eq 'register') {
    if (-not (Test-Path -LiteralPath $Manifest)) {
        Write-Host ("[错误] 找不到清单文件：{0}" -f $Manifest)
        exit 1
    }
    $srcDir = Split-Path -Parent $Manifest
    $srcDll64 = Join-Path $srcDir 'bin\OSC2GazeLayer.dll'
    $srcDll32 = Join-Path $srcDir 'bin\win32\OSC2GazeLayer.dll'
    foreach ($p in @($srcDll64, $srcDll32)) {
        if (-not (Test-Path -LiteralPath $p)) { Write-Host ("[警告] 还没编译出 {0}（先跑 build.bat）" -f $p) }
    }

    $json64 = $Manifest
    $json32 = $Manifest32
    if (-not $NoCopy) {
        try {
            New-Item -ItemType Directory -Force -Path $InstallDir, (Join-Path $InstallDir 'bin'), (Join-Path $InstallDir 'bin\win32') | Out-Null
            $json64 = Join-Path $InstallDir 'openxr_layer.json'
            $json32 = Join-Path $InstallDir 'openxr_layer_x86.json'
            Copy-Item -LiteralPath $Manifest -Destination $json64 -Force
            if (Test-Path -LiteralPath $Manifest32) { Copy-Item -LiteralPath $Manifest32 -Destination $json32 -Force }
            foreach ($pair in @(@($srcDll64, (Join-Path $InstallDir 'bin\OSC2GazeLayer.dll')),
                                @($srcDll32, (Join-Path $InstallDir 'bin\win32\OSC2GazeLayer.dll')))) {
                $src = $pair[0]; $dst = $pair[1]
                if (-not (Test-Path -LiteralPath $src)) { continue }
                try {
                    Copy-Item -LiteralPath $src -Destination $dst -Force
                } catch {
                    if (Test-Path -LiteralPath $dst) {
                        Write-Host ("[警告] 没能覆盖 {0}（可能被占用），沿用已有副本" -f $dst)
                    } else { throw }
                }
            }
            Write-Host ("[复制] 已安装到 {0}" -f $InstallDir)
        } catch {
            Write-Host ("[警告] 复制到 {0} 失败：{1}；继续用当前目录注册" -f $InstallDir, $_.Exception.Message)
            $json64 = $Manifest
        }
    }

    $hv = if ($testMode) { $Hive } else { 'LocalMachine' }
    $targets = @(@{ Label = '64-bit'; Key = $Key64; Json = $json64 })
    if (-not $testMode) { $targets += @{ Label = '32-bit'; Key = $Key32; Json = $json32 } }

    foreach ($t in $targets) {
        $cur = @(Get-Layers $hv $t.Key)
        $clean = @($cur | Where-Object { $_.Name -notlike '*osc2gaze*' })
        $new = $clean + @([pscustomobject]@{ Name = $t.Json; Value = 0 })   # 追加到末尾 = 最靠近运行时
        Set-Layers $hv $t.Key $new
        Write-Host ("[完成] {0}：已写入并排在第 {1}/{2} 位（最后一位）" -f $t.Label, $new.Count, $new.Count)
        for ($i = 0; $i -lt $new.Count; $i++) {
            $tag = if ($i -eq ($new.Count - 1)) { '  <== OSC2Gaze' } else { '' }
            Write-Host ("  [{0}] {1}{2}" -f $i, $new[$i].Name, $tag)
        }
    }

    if (-not $testMode) {
        $u = @(Get-Layers 'CurrentUser' $Key64)
        $uClean = @($u | Where-Object { $_.Name -notlike '*osc2gaze*' })
        if ($uClean.Count -ne $u.Count) {
            Set-Layers 'CurrentUser' $Key64 $uClean
            Write-Host '[清理] 已移除 HKCU 里的旧 OSC2Gaze 条目'
        }
    }
    Write-Host '重新启动 OpenXR 应用后生效。临时禁用本层：设环境变量 DISABLE_XR_API_LAYER_OSC2GAZE=1'
    exit 0
}

if ($Action -eq 'unregister') {
    $found = $false
    $hv = if ($testMode) { $Hive } else { 'LocalMachine' }
    $targets = @(@{ Label = '64-bit'; Key = $Key64 })
    if (-not $testMode) { $targets += @{ Label = '32-bit'; Key = $Key32 }; $targets += @{ Label = 'HKCU'; Key = $Key64; Hive = 'CurrentUser' } }
    foreach ($t in $targets) {
        $h = if ($t.ContainsKey('Hive')) { $t.Hive } else { $hv }
        $layers = @(Get-Layers $h $t.Key)
        if (@($layers | Where-Object { $_.Name -like '*osc2gaze*' }).Count -gt 0) {
            $left = @($layers | Where-Object { $_.Name -notlike '*osc2gaze*' })
            Set-Layers $h $t.Key $left
            Write-Host ("[完成] {0}：已移除 OSC2Gaze 层" -f $t.Label)
            $found = $true
        }
    }
    if (-not $found) { Write-Host '[跳过] 没有任何 OSC2Gaze 层注册' }
    if (-not $testMode -and -not $NoCopy -and (Test-Path -LiteralPath $InstallDir)) {
        try { Remove-Item -LiteralPath $InstallDir -Recurse -Force; Write-Host ("[清理] 已删除 {0}" -f $InstallDir) }
        catch { Write-Host ("[提示] 没能删除 {0}（DLL 可能被占用）" -f $InstallDir) }
    }
    exit 0
}

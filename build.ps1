param(
    [switch]$Check,
    [switch]$ReferenceTests,
    [switch]$NativeOnly,
    [string]$Toolchain = 'C:\msys64\ucrt64',
    [string]$Rom = (Join-Path $PSScriptRoot '..\Steam_DLC\rom'),
    [string]$BuildDirectory = '',
    [string]$Shaderc = '',
    [ValidateRange(1,64)][int]$Jobs = 8,
    [string]$InstallDirectory = '',
    [switch]$Offline,
    [string]$ArchiveDirectory = (Join-Path $PSScriptRoot 'deps')
)
$ErrorActionPreference = 'Stop'
$originalPath=$env:Path
# 外部命令以退出码报告失败。配置、编译或测试失败时不覆盖已安装的播放器。
function Assert-AnyDivaExit([string] $Step) {
    if ($LASTEXITCODE -ne 0) { throw "$Step failed ($LASTEXITCODE)" }
}
Push-Location -LiteralPath $PSScriptRoot
try {
    if (!(Test-Path -LiteralPath "$Toolchain\bin\g++.exe")) { throw 'Please install MSYS2 UCRT64 gcc and zlib, or set -Toolchain.' }
    $tools = Join-Path $PSScriptRoot 'build-tmp\tooling'
    $env:Path = "$tools\cmake\data\bin;$tools\bin;$Toolchain\bin;$env:Path"
    if (!(Get-Command cmake.exe -ErrorAction SilentlyContinue) -or !(Get-Command ninja.exe -ErrorAction SilentlyContinue)) {
        if ($Offline) { throw 'Offline builds require CMake and Ninja to be installed.' }
        python -m pip install --disable-pip-version-check --target $tools --no-deps cmake==3.31.6 ninja==1.11.1.4
        Assert-AnyDivaExit 'Install CMake and Ninja'
    }
    $build = if ($BuildDirectory) { $BuildDirectory } elseif ($NativeOnly) { 'build-native' } else { 'build' }
    if ($Shaderc) { $Shaderc = (Resolve-Path -LiteralPath $Shaderc).Path }
    # 不同版本可安装到独立目录，保留现有版本、偏好和本地成绩。相对路径以项目根目录为准。
    $dest = if ($InstallDirectory) { $InstallDirectory } elseif ($NativeOnly) { 'win-x64-native' } else { 'win-x64' }
    $dest = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($dest)
    $checkRom = if ($Check -or $ReferenceTests) { 'ON' } else { 'OFF' }
    $checkReferences = if ($ReferenceTests) { 'ON' } else { 'OFF' }

    cmake -S . -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DZLIB_ROOT=$Toolchain" `
        -DANYDIVA_DESKTOP=ON -DANYDIVA_DESKTOP_PROBE_ONLY=OFF -DBUILD_TESTING=ON `
        "-DANYDIVA_ARCHIVE_DIR=$ArchiveDirectory" "-DANYDIVA_OFFLINE=$($Offline.IsPresent)" `
        "-DANYDIVA_ROM=$Rom" "-DANYDIVA_ROM_TESTS=$checkRom" `
        "-DANYDIVA_REFERENCE_TESTS=$checkReferences" "-DANYDIVA_SHADERC=$Shaderc"
    Assert-AnyDivaExit 'Configure'
    cmake --build $build --parallel $Jobs
    Assert-AnyDivaExit 'Compile'
    if ($Check -or $ReferenceTests) {
        ctest --test-dir $build --output-on-failure
        Assert-AnyDivaExit 'Tests'
    }
    cmake --install $build --prefix $dest
    Assert-AnyDivaExit 'Install'
    Write-Host "AnyDIVA -> $(Join-Path $dest 'AnyDIVA.exe')"
} finally {
    Pop-Location
    $env:Path=$originalPath
}

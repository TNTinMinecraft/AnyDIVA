# For the Windows desktop build. Cached source trees make subsequent builds offline.
$ErrorActionPreference = 'Stop'
$deps = Join-Path $PSScriptRoot 'deps'
[void][IO.Directory]::CreateDirectory($deps)
$engine = Join-Path $deps 'engine'
if (!(Test-Path -LiteralPath (Join-Path $engine 'CMakeLists.txt'))) {
    git init --quiet $engine
    if ($LASTEXITCODE -ne 0) { throw 'git init failed' }
    git -C $engine fetch --depth 1 https://github.com/bkaradzic/bgfx.cmake.git bde764cb5c705241fb9cb1bab22cc9e7327e61cb
    if ($LASTEXITCODE -ne 0) { throw 'Cannot fetch bgfx.cmake' }
    git -C $engine checkout --detach FETCH_HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Cannot check out bgfx.cmake' }
}
function Get-AnyDivaSource([string] $Name,[string] $Repo,[string] $Revision,[string] $Digest,[string] $Check) {
    $target = Join-Path $deps $Name
    if (Test-Path -LiteralPath (Join-Path $target $Check)) { return }
    $archive = "$target.tar.gz"
    if (!(Test-Path -LiteralPath $archive) -or (Get-FileHash -LiteralPath $archive).Hash -ne $Digest) {
        curl.exe -fL --retry 3 "https://codeload.github.com/$Repo/tar.gz/$Revision" -o $archive
        if ($LASTEXITCODE -ne 0) { throw "Download failed for $Name" }
    }
    if ((Get-FileHash -LiteralPath $archive).Hash -ne $Digest) { throw "Archive hash mismatch for $Name" }
    [void][IO.Directory]::CreateDirectory($target)
    tar.exe -xzf $archive -C $target --strip-components=1 --exclude '*/android-project-ant/*'
    if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath (Join-Path $target $Check))) {
        throw "Extract failed for $Name"
    }
}
Get-AnyDivaSource 'engine/bx' 'bkaradzic/bx' '48c6256c69b6e365357ff5d7c05dbafe91ad7b9a' 'C405D024C9DC11C5BBE8227C073B33F2D927FFC57927A6489283905172231E58' 'include/bx/bx.h'
Get-AnyDivaSource 'engine/bimg' 'bkaradzic/bimg' '8ac8ecf85671fb4923bf8e4ca53c1af38563298a' '9B294FC76CA5ADEF5CADB72BC3A8A1B58D333735A2DFD79EF8FF3EC29978E8D6' 'include/bimg/bimg.h'
Get-AnyDivaSource 'engine/bgfx' 'bkaradzic/bgfx' '991098b5e9bd56d09c09c8d97ed144b098557d86' 'F4151C2B454D8AA18DDF878BE7348CA713BAB38ECF87BF400E1807749A1AC9E0' 'src/bgfx.cpp'
Get-AnyDivaSource 'imgui' 'ocornut/imgui' 'v1.91.9b' '8E1BBC76C71D74FEF2FB85DB7E7CA8EBA13D6A86623C54992B60162DB554FFDB' 'imgui.cpp'
Get-AnyDivaSource 'sdl' 'libsdl-org/SDL' 'release-2.32.8' 'DD35E05644AE527848D02433BEC24DD0EA65DB59FAECF1A0E5D1880C533DAC2C' 'src/SDL.c'
Get-AnyDivaSource 'stb' 'nothings/stb' 'f0569113c93ad095470c54bf34a17b36646bbbb5' '4D05C96640AE3A8CBDAFDAD8D344B50CE610802F78AEE80154ACDB8E266282E0' 'stb_vorbis.c'
Get-AnyDivaSource 'KKdLib' 'korenkonder/KKdLib' 'af9365eb2cb29742d75ec8c6beb6115d09837676' 'B7609133E0946813B126EC2E6FA0284D12AA76C09F0C16A41696B5C5CA256F95' 'farc.hpp'
Get-AnyDivaSource 'libdeflate' 'ebiggers/libdeflate' 'v1.23' '1AB18349B9FB0CE8A0CA4116BDED725BE7DCBFA709E19F6F983D99DF1FB8B25F' 'libdeflate.h'
Get-AnyDivaSource 'xxhash' 'Cyan4973/xxHash' 'v0.8.3' 'AAE608DFE8213DFD05D909A57718EF82F30722C392344583D3F39050C7F29A80' 'xxhash.h'

# Static UCRT64 decoder. No shared library or external player is installed.
function Get-AnyDivaVerifiedFile([string]$Url,[string]$Path,[string]$Digest) {
    if ((Test-Path -LiteralPath $Path) -and (Get-FileHash -LiteralPath $Path).Hash -eq $Digest) { return }
    curl.exe -fL --retry 3 --connect-timeout 15 --max-time 180 $Url -o $Path
    if ($LASTEXITCODE -ne 0 -or (Get-FileHash -LiteralPath $Path).Hash -ne $Digest) {
        throw "Could not verify $Path"
    }
}
$vpx = Join-Path $deps 'vpx'
[void][IO.Directory]::CreateDirectory($vpx)
if (!(Test-Path -LiteralPath "$vpx/ucrt64/lib/libvpx.a") -or !(Test-Path -LiteralPath "$vpx/ucrt64/include/vpx/vpx_decoder.h")) {
    $package = Join-Path $deps 'libvpx.tar.zst'
    Get-AnyDivaVerifiedFile 'https://repo.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-libvpx-1.16.0-1-any.pkg.tar.zst' $package '6DA58830B5DC82A64E7A0B597E597F2EE47EC2D9FDA461159F2C91545B5533E8'
    Push-Location -LiteralPath $vpx
    try {
        cmake -E tar xf $package ucrt64/include/vpx ucrt64/lib/libvpx.a
        if ($LASTEXITCODE -ne 0) { throw 'Cannot extract libvpx' }
    } finally { Pop-Location }
}

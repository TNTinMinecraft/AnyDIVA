# Check the DSC contour track independently of material style and skin diffusion.
param(
    [string]$Executable = (Join-Path $PSScriptRoot '..\win-x64\AnyDIVA.exe'),
    [string]$Rom = (Join-Path $PSScriptRoot '..\..\Steam_DLC\rom'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '..\build-tmp\ft-check'),
    [ValidateSet('d3d11','d3d12','vulkan','opengl')][string[]]$Backend = @('d3d11')
)
$ErrorActionPreference = 'Stop'

function Assert-AnyDivaPass([hashtable]$Frame, [string]$Name, [int]$Width, [int]$Height) {
    $row = $Frame.Passes[$Name]
    if (!$row -or [int]$row.submits -lt 1) {
        throw "Missing or empty pass '$Name' in $($Frame.Path)"
    }
    if ([int]$row.width -ne $Width -or [int]$row.height -ne $Height) {
        throw "Expected '$Name' at ${Width}x${Height}, got $($row.width)x$($row.height) in $($Frame.Path)"
    }
}

function Test-AnyDivaStyle([string]$Path, [string]$Style, [bool]$Contour, [string]$Cast, [bool]$Compact = $false) {
    $info = Get-Content -LiteralPath "$Path.debug.txt" -Raw -Encoding UTF8
    if ($info -notmatch "(?m)^backend .+\s+style $Style\s+submits [1-9]") {
        throw "Expected style $Style with active geometry in $Path"
    }
    if ($Cast -and $info -notmatch ('(?m)^stage .*\s+cast ' + [regex]::Escape($Cast) + '\s*$')) {
        throw "Expected cast $Cast in $Path"
    }
    $passes = @{}
    foreach ($row in (Import-Csv -LiteralPath "$Path.passes.csv")) {
        if ($passes.ContainsKey($row.pass)) { throw "Duplicate pass '$($row.pass)' in $Path" }
        $passes[$row.pass] = $row
    }
    $frame = @{ Path = $Path; Passes = $passes }
    Assert-AnyDivaPass $frame 'HDR opaque + normals' 1280 720
    Assert-AnyDivaPass $frame 'Scene to backbuffer' 1280 720
    foreach ($name in 'NPR edges','NPR composite') {
        if ($Contour) { Assert-AnyDivaPass $frame $name 1280 720 }
        elseif ($passes.ContainsKey($name)) { throw "Unexpected pass '$name' in $Path" }
    }

    # Bright-pass resolution distinguishes the actual renderer paths, even if
    # the exported style label still matches the user selection.
    # MM nonsss 仍走 ESM，只有深度图缩小。遮罩始终是 512 平方。
    $size = if ($Compact) { 1024 } else { 2048 }
    foreach ($pass in 'Shadow depth and coverage','Shadow H','Shadow V') {
        Assert-AnyDivaPass $frame $pass $size $size
    }
    foreach ($pass in 'Shadow minimum','Shadow erosion') {
        Assert-AnyDivaPass $frame $pass ($size/4) ($size/4)
    }
    foreach ($pass in 'Ground mask','Ground mask box','Stage shadow') {
        Assert-AnyDivaPass $frame $pass 512 512
    }
    if (!$Compact) {
        Assert-AnyDivaPass $frame 'SSS irradiance' 1280 720
        Assert-AnyDivaPass $frame 'SSS copy' 640 360
        Assert-AnyDivaPass $frame 'SSS downsample' 320 180
        Assert-AnyDivaPass $frame 'SSS diffusion' 320 180
    } elseif ($passes.Keys -like 'SSS *') { throw "Unexpected skin diffusion in $Path" }
    if ($Style -eq 'ft') {
        Assert-AnyDivaPass $frame 'Bright pass' 256 144
        if ($Cast) {
            Assert-AnyDivaPass $frame 'Luminance samples' 8 8
            Assert-AnyDivaPass $frame 'Luminance measurement' 1 1
            Assert-AnyDivaPass $frame 'Exposure history' 32 2
        }
    } else {
        Assert-AnyDivaPass $frame 'Bright pass' 128 72
    }
    if ($Cast) {
        Assert-AnyDivaPass $frame 'Exposure average' 2 2
    } else {
        # 预热后重复同一时刻，均值应沿用前一拍，仍须有完整的 GPU 历史回读。
        $average = $passes['Exposure average']
        if (!$average -or [int]$average.submits -ne 0 -or
            [int]$average.width -ne 2 -or [int]$average.height -ne 2 -or
            @(Import-Csv -LiteralPath "$Path.history.csv").Count -ne 32) {
            throw "A repeated timestamp did not reuse the exposure average in $Path"
        }
    }
    if (!$Cast -and ($passes.ContainsKey('Exposure history') -or $passes.ContainsKey('Luminance samples'))) {
        throw "A repeated timestamp must not overwrite exposure history in $Path"
    }
    Write-Host "Passed $Path (style=$Style contour=$Contour)"
}

# PV251 normal branch, in audio seconds. TOON switches on at 15.08333,
# off at 47.33333 and on again at 66. Keep one Show alive across each seek.
$track = [ordered]@{ '15.000' = $false; '16.000' = $true; '48.000' = $false; '67.000' = $true }
$run = Join-Path $OutputDirectory (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
foreach ($api in $Backend) {
    $common = @('--rom',$Rom,'--backend',$api,'--branch','normal','--scale','1','--mute','--clean')
    foreach ($mode in 'ft','ft-no-contour','mm','mm-nonsss') {
        $style = if ($mode -like 'mm*') { 'mm' } else { 'ft' }
        $output = Join-Path $run "$api\$mode"
        $options = $common + @('--output',$output,'--pv','251','--style',$style,'--samples',($track.Keys -join ','))
        if ($mode -eq 'ft-no-contour') { $options += '--omit','Contour' }
        if ($mode -eq 'mm') { $options += '--mm-sss' }
        & $Executable @options
        if ($LASTEXITCODE) { throw "PV251 $api $mode exited with $LASTEXITCODE" }
        foreach ($t in $track.Keys) {
            $contour = $style -eq 'mm' -or ($mode -eq 'ft' -and $track[$t])
            Test-AnyDivaStyle (Join-Path $output "pv251-mv-$t") $style $contour '' ($mode -eq 'mm-nonsss')
        }
    }
    $cast = 'MIK:001,RIN:001'
    $output = Join-Path $run "$api\duet"
    # 单点抽帧会重复呈现预热帧，应沿用历史。连续推进一帧才有实际的测光写入。
    & $Executable @common --output $output --pv 41 --style ft --cast $cast --start 16.016333333333 --frames 2 --capture-fps 60 --meter-hz 0
    if ($LASTEXITCODE) { throw "PV041 $api ft exited with $LASTEXITCODE" }
    Test-AnyDivaStyle (Join-Path $output 'pv041-mv-16.033') 'ft' $false $cast
    # 旧 C# 启动器的眼部蒙皮近似与 49D477 的头骨测光点不同。此处按
    # j_kao_wj * (.055,0,.04) 独立重算固定参考，保留 1/4 像素投影偏移。
    # 两个世界点分别为 (-.381535,1.329811,.738743)、(.374443,1.284899,-1.305234)。
    # 相机纵向视角 .244728 rad，无滚转，OpenGL 读回时翻转 Y。
    $meter = Import-Csv (Join-Path $output 'pv041-mv-16.033.meter.csv')
    $faceX = @(0.389665,0.893735)
    $faceY = @(0.431040,0.486996)
    $faceDy = @(0.056594,0.028920)
    if ($meter.Count -ne 4) { throw "Expected four metering slots on $api" }
    for ($i = 0; $i -lt 2; ++$i) {
        $x = [double]$meter[$i].x
        $y = [double]$meter[$i].y
        if ($api -eq 'opengl') { $y = 1.0 - $y }
        if ([Math]::Abs($x-$faceX[$i]) -gt 0.0001 -or [Math]::Abs($y-$faceY[$i]) -gt 0.0001 -or
            [Math]::Abs([double]$meter[$i].dy-$faceDy[$i]) -gt 0.0001 -or
            [double]$meter[$i].weight -lt 1.25) { throw "Misplaced face meter on $api, actor $i" }
    }
    $effective = [double]$meter[0].effective
    if (!($effective -gt 0.76 -and $effective -lt 0.88)) { throw "Incorrect GPU exposure $effective on $api" }
    Write-Host "PV041 $api measured exposure $effective, both face meters aligned"
    # Compare a shot rendered alone with the same shot followed by a different luminance.
    # A blit submitted a frame late reports the second shot's meter for both files.
    $output = Join-Path $run "$api\meter"
    & $Executable @common --output $output --pv 44 --style ft --samples '58.400,63.767'
    if ($LASTEXITCODE) { throw "PV044 $api meter comparison failed" }
    $history = @(Import-Csv (Join-Path $output 'pv044-mv-58.400.history.csv'))
    if ($history.Count -ne 32 -or @($history | Where-Object { [Math]::Abs([double]$_.seconds - 58.400) -gt 1e-6 }).Count) {
        throw "PV044 $api invalid seeded timestamps"
    }
    $first = [double](Import-Csv (Join-Path $output 'pv044-mv-58.400.meter.csv'))[0].meter
    $last = [double](Import-Csv (Join-Path $output 'pv044-mv-63.767.meter.csv'))[0].meter
    $single = Join-Path $run "$api\meter-single"
    & $Executable @common --output $single --pv 44 --style ft --samples '58.400'
    if ($LASTEXITCODE) { throw "PV044 $api standalone meter failed" }
    $solo = [double](Import-Csv (Join-Path $single 'pv044-mv-58.400.meter.csv'))[0].meter
    if ([Math]::Abs($first-$solo) -gt .001 -or [Math]::Abs($first-$last) -lt .05) {
        throw "PV044 $api meter mixed frames ($first, $last, standalone $solo)"
    }
    Write-Host "PV044 $api shots metered independently ($first, $last, standalone $solo)"
}

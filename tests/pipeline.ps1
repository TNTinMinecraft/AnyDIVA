# Compare the same shot with and without actors, using the per-capture bgfx pass log.
param(
    [string]$Rom = (Join-Path $PSScriptRoot '..\..\Steam_DLC\rom'),
    [string]$Executable = (Join-Path $PSScriptRoot '..\win-x64\AnyDIVA.exe'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '..\build-tmp\pipeline-check'),
    [ValidateSet('d3d11','d3d12','vulkan','opengl')][string[]]$Backend = @('d3d11'),
    [switch]$CompareEffects
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

# 原版 MM 录帧先从不透明几何取轮廓，再将墨色叠回主颜色，最后绘制透明材质和天气等特效。
# 只核对依赖次序和采样倍率，视图编号可随其他通道增加而改变。
function Assert-AnyDivaMmContour([object[]]$Rows, [string]$Path) {
    $passes = @{}
    foreach ($row in $Rows) { $passes[$row.pass] = $row }
    if (!$passes.ContainsKey('NPR edges') -and !$passes.ContainsKey('NPR composite')) { return }
    $opaque = $passes['HDR opaque + normals']
    $mask = $passes['NPR edges']
    $ink = $passes['NPR composite']
    if (!$opaque -or !$mask -or !$ink -or [int]$opaque.view -ge [int]$mask.view -or
        [int]$mask.view -ge [int]$ink.view -or [int]$mask.msaa -ne 1 -or [int]$ink.msaa -ne [int]$opaque.msaa) {
        throw "Invalid MM contour view order or sample count in $Path"
    }
    foreach ($name in 'HDR transparent','Weather','Water splash','Particles') {
        $pass = $passes[$name]
        if ($pass -and ([int]$pass.view -le [int]$ink.view -or [int]$pass.msaa -ne [int]$opaque.msaa)) {
            throw "$name must share the scene sample count and follow the MM contour in $Path"
        }
    }
}

function Read-AnyDivaPipeline([string]$Path, [int]$Pv, [bool]$Actors, [string]$Style) {
    $draws = @{}
    $rows = Import-Csv -LiteralPath "$Path.passes.csv"
    if ($Style -eq 'mm') { Assert-AnyDivaMmContour $rows $Path }
    foreach ($row in $rows) {
        if ($draws.ContainsKey($row.pass)) { throw "Duplicate pass $($row.pass) in $Path" }
        $draws[$row.pass] = [int]$row.submits
    }
    $required = @('HDR opaque + normals','Tone mapping','MLAA edges','MLAA weights','MLAA resolve','Scene to backbuffer')
    $shadow = @('Shadow depth and coverage','Shadow H','Shadow V','Shadow minimum','Shadow erosion',
                'Ground mask','Ground mask box','Stage shadow')
    $skin = @('SSS irradiance','SSS downsample','SSS diffusion')
    $mm = @('NPR edges','NPR composite','Planar reflection','Reflection blur')
    if ($Pv -eq 728) {
        $required += 'DOF tiles','DOF downsample','DOF disk','DOF composite'
        if ([double]$rows[0].dofRatio -le 0 -or [double]$rows[0].dofDistance -le 0) { throw "Inactive DOF in $Path" }
    }
    if ($Actors) {
        $required += $shadow + 'HDR transparent'
        if ($Pv -eq 728) { $required += $mm } else { $required += $skin }
    } elseif ($Pv -eq 728 -and $draws.ContainsKey('Planar reflection')) {
        # The stage includes pre-mirrored geometry independent of the cast.
        $required += 'Planar reflection','Reflection blur'
    }
    foreach ($name in $required) {
        if ($draws[$name] -lt 1) { throw "Missing or empty pass $name in $Path" }
    }
    foreach ($name in ($shadow + $mm + $skin)) {
        if ($name -notin $required -and $draws.ContainsKey($name)) { throw "Unexpected pass $name in $Path" }
    }

    $samples = Read-AnyDivaPixels $Path
    return @{ Draws = $draws; Pixels = $samples.Pixels; Mean = $samples.Mean }
}

function Read-AnyDivaPixels([string]$Path) {
    $image = [System.Drawing.Bitmap]::new("$Path.png")
    try {
        if ($image.Width -ne 1280 -or $image.Height -ne 720) { throw "Unexpected viewport in $Path" }
        $rgb = [System.Collections.Generic.List[int]]::new()
        # Sample above the playback controls so a HUD change cannot satisfy the difference test.
        for ($y = 25; $y -lt 585; $y += 10) {
            for ($x = 5; $x -lt 1280; $x += 10) {
                $c = $image.GetPixel($x,$y)
                $rgb.Add($c.R)
                $rgb.Add($c.G)
                $rgb.Add($c.B)
            }
        }
    } finally { $image.Dispose() }
    $stats = $rgb | Measure-Object -Average -Minimum -Maximum
    if ($stats.Average -lt 3 -or $stats.Average -gt 252 -or $stats.Maximum - $stats.Minimum -lt 50) {
        throw "Blank or low-contrast capture in $Path"
    }
    return @{ Pixels = $rgb.ToArray(); Mean = $stats.Average }
}

$run = Join-Path $OutputDirectory (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
foreach ($api in $Backend) {
    foreach ($pv in 728,45) {
        $style = if ($pv -eq 728) { 'mm' } else { 'ft' }
        $frames = @{}
        foreach ($mode in 'full','stage') {
            $output = Join-Path $run "$api\$mode"
            $options = @('--rom',$Rom,'--pv',$pv,'--samples','10','--style',$style,'--backend',$api,'--mute','--output',$output)
            if ($mode -eq 'stage') { $options += '--no-actors' }
            & $Executable @options
            if ($LASTEXITCODE) { throw "PV$pv $api $mode exited with $LASTEXITCODE" }
            $path = Join-Path $output ('pv{0:D3}-mv-10.000' -f $pv)
            $frames[$mode] = Read-AnyDivaPipeline $path $pv ($mode -eq 'full') $style
        }
        $a = $frames.full
        $b = $frames.stage
        $actors = $a.Draws['HDR opaque + normals'] - $b.Draws['HDR opaque + normals']
        $prepass = if ($pv -eq 728) { 'Planar reflection' } else { 'SSS irradiance' }
        # 两组样本的发片与睫毛在两种画风下都会投射。
        $casters = $actors + $a.Draws['HDR transparent'] - [int]$b.Draws['HDR transparent']
        if ($casters -ne $a.Draws['Shadow depth and coverage'] -or $actors -ne ($a.Draws[$prepass]-[int]$b.Draws[$prepass])) {
            throw "Inconsistent opaque actor submit counts for PV$pv on $api"
        }
        [long]$delta = 0
        for ($i = 0; $i -lt $a.Pixels.Length; ++$i) { $delta += [Math]::Abs($a.Pixels[$i] - $b.Pixels[$i]) }
        $mean = $delta / $a.Pixels.Length
        Write-Host ("{0} PV{1:D3} actor draws {2}, full/stage brightness {3:F1}/{4:F1}, RGB difference {5:F2}" -f $api,$pv,$actors,$a.Mean,$b.Mean,$mean)
        if ($mean -lt 0.5) { throw "Actors made no visible difference for PV$pv on $api. Inspect $run" }
    }

    if (!$CompareEffects) { continue }
    # A populated framebuffer may still have no effect if a filter or sampler is broken.
    # Omit one pass at a time without changing the chart, cast, lighting or camera.
    foreach ($shot in '45 10.000','728 10.000','832 19.100','832 1.283','247 74.500','67 10.000','233 10.000') {
        $number,$seconds=$shot.Split(' ')
        $pv=[int]$number
        $style = if ($pv -eq 45) { 'ft' } else { 'mm' }
        $name = 'pv{0:D3}-mv-{1}' -f $pv,$seconds
        $effects = switch ($pv) {
            45  { 'Skin','Shadows','Ibl' }
            728 { 'Dof','Contour','MLAA' }
            247 { 'Particles' }
            67  { 'Weather' }
            233 { 'Weather','Water' }
            832 { if ($seconds -eq '1.283') { 'Lens' } else { 'Reflection','Bloom','Exposure','Detail' } }
        }
        $argsCommon = @('--rom',$Rom,'--pv',$pv,'--samples',$seconds,'--style',$style,'--backend',$api,'--mute')
        $original = Join-Path $run "$api\full"
        if ($pv -notin 45,728) {
            & $Executable @argsCommon --output $original
            if ($LASTEXITCODE) { throw "Baseline capture failed for $pv" }
        }
        $reference = (Read-AnyDivaPixels (Join-Path $original $name)).Pixels
        $passes = Import-Csv (Join-Path $original "$name.passes.csv")
        if ($style -eq 'mm') { Assert-AnyDivaMmContour $passes $name }
        foreach ($effect in $effects) {
            $output = Join-Path $run "$api\omit-$effect"
            & $Executable @argsCommon --omit $effect --output $output
            if ($LASTEXITCODE) { throw "Test capture failed for $effect" }
            $image = (Read-AnyDivaPixels (Join-Path $output $name)).Pixels
            if ($effect -in 'Water','Particles','Weather') {
                $passName = if ($effect -eq 'Water') { 'Water splash' } else { $effect }
                $pass = $passes | Where-Object pass -eq $passName
                $removed = Import-Csv (Join-Path $output "$name.passes.csv") | Where-Object pass -eq $passName
                if (!$pass -or $removed -or [int]$pass.emitted -lt 1 -or [int]$pass.submits -lt 1 -or [int]$pass.skipped -ne 0) {
                    throw "Bad pass count for $effect on $api. Inspect $run"
                }
                if ($effect -eq 'Water' -and ([int]$pass.waterSurfaces -lt 1 -or [int]$pass.contacts -lt 1)) {
                    throw "No active wet surface or foot contact on $api. Inspect $run"
                }
            }
            $changed = 0
            for ($i = 0; $i -lt $image.Length; ++$i) {
                if ([Math]::Abs($reference[$i] - $image[$i]) -ge 2) { $changed++ }
            }
            Write-Host "$api PV$pv $effect affected $changed sampled channels"
            if ($changed -lt 5) { throw "No visible $effect on $api. Inspect $run" }
        }
    }
}

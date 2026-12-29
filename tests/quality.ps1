# Desktop post-processing regression for one stable actor/stage shot.
# This script is intentionally opt-in. It invokes the supplied executable only
# when the caller runs the script.
param(
    [string]$Rom = (Join-Path $PSScriptRoot '..\..\Steam_DLC\rom'),
    [string]$Executable = (Join-Path $PSScriptRoot '..\win-x64\AnyDIVA.exe'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '..\build-tmp\quality-check')
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

function Read-Image([string]$Path) {
    $image = [System.Drawing.Bitmap]::new("$Path.png")
    try {
        if ($image.Width -ne 1280 -or $image.Height -ne 720) {
            throw "Expected a 1280x720 PNG at $Path"
        }
        $pixels = [System.Collections.Generic.List[int]]::new()
        # Keep the viewport sample away from playback controls and window edges.
        for ($y = 30; $y -lt 585; $y += 11) {
            for ($x = 8; $x -lt 1272; $x += 13) {
                $c = $image.GetPixel($x,$y)
                $pixels.Add($c.R); $pixels.Add($c.G); $pixels.Add($c.B)
            }
        }
        $stats = $pixels | Measure-Object -Average -Minimum -Maximum
        if ($stats.Maximum - $stats.Minimum -lt 45 -or
            $stats.Average -lt 2 -or $stats.Average -gt 253) {
            throw "Blank or low-contrast PNG at $Path"
        }
        return @{ Values=$pixels.ToArray(); Mean=[double]$stats.Average }
    } finally { $image.Dispose() }
}

function Read-Passes([string]$Path,[double]$scale,[string]$aa) {
    $rows = @(Import-Csv -LiteralPath "$Path.passes.csv")
    $passes = @{}
    foreach ($row in $rows) {
        if ($passes.ContainsKey($row.pass)) { throw "Duplicate pass $($row.pass) at $Path" }
        $passes[$row.pass] = $row
    }
    foreach ($name in @('Tone mapping','Scene to backbuffer')) {
        if (!$passes.ContainsKey($name) -or [int]$passes[$name].submits -lt 1) {
            throw "Missing pass $name at $Path"
        }
    }
    $tone = $passes['Tone mapping']
    $expectedInternal = switch ($scale) {
        1 { '1280x720' }; 1.5 { '1920x1080' }; 2 { '2560x1440' }
    }
    if ("$($tone.width)x$($tone.height)" -ne $expectedInternal) {
        throw "Tone mapping is $($tone.width)x$($tone.height), expected $expectedInternal"
    }
    $present=$passes['Scene to backbuffer']
    if ("$($present.width)x$($present.height)" -ne '1280x720') {
        throw "Scene to backbuffer is $($present.width)x$($present.height)"
    }
    $mlaa = @('MLAA edges','MLAA weights','MLAA resolve')
    $fxaa = @('FXAA')
    if ($aa -eq 'mlaa') {
        foreach ($name in $mlaa) {
            if (!$passes.ContainsKey($name) -or [int]$passes[$name].submits -lt 1) {
                throw "Missing MLAA pass $name at $Path"
            }
        }
        if ($passes.ContainsKey('FXAA')) { throw "FXAA unexpectedly active at $Path" }
    } elseif ($aa -eq 'fxaa') {
        if (!$passes.ContainsKey('FXAA') -or [int]$passes['FXAA'].submits -lt 1) {
            throw "Missing FXAA pass at $Path"
        }
        foreach ($name in $mlaa) {
            if ($passes.ContainsKey($name)) { throw "MLAA unexpectedly active at $Path" }
        }
    } else {
        foreach ($name in ($mlaa+$fxaa)) {
            if ($passes.ContainsKey($name)) { throw "AA pass $name unexpectedly active at $Path" }
        }
    }
    if ($scale -gt 1) {
        if (!$passes.ContainsKey('SSAA resolve') -or [int]$passes['SSAA resolve'].submits -lt 1) {
            throw "Missing SSAA resolve at $Path"
        }
        $ssaa=$passes['SSAA resolve']
        if ("$($ssaa.width)x$($ssaa.height)" -ne '1280x720') {
            throw "SSAA resolve output is $($ssaa.width)x$($ssaa.height)"
        }
    } elseif ($passes.ContainsKey('SSAA resolve')) {
        throw "SSAA resolve unexpectedly active at 1x"
    }
    return $passes
}

function Compare-Images($a,$b,[string]$label) {
    if ($a.Values.Length -ne $b.Values.Length) { throw "Unaligned PNG samples for $label" }
    [long]$sum=0
    for ($i=0; $i -lt $a.Values.Length; ++$i) {
        $sum += [Math]::Abs($a.Values[$i]-$b.Values[$i])
    }
    $mean=$sum/$a.Values.Length
    Write-Host ("{0} mean RGB difference {1:F4}" -f $label,$mean)
    # The passes must produce a non-empty comparison while remaining the same
    # 16:9 scene. A tiny difference is expected for some driver/AA pairs.
    if ($mean -le 0.001) { throw "Empty image comparison for $label" }
    if ($mean -gt 35) { throw "Images are not aligned for $label ($mean)" }
    return $mean
}

$run=Join-Path $OutputDirectory (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
$cases=@(
    @{aa='mlaa';scale=1},
    @{aa='fxaa';scale=1.5},
    @{aa='off';scale=2},
    @{aa='off';scale=1}
)
$captures=@{}
foreach ($case in $cases) {
    $key="$($case.aa)-$($case.scale)"
    $output=Join-Path $run $key
    $options=@('--rom',$Rom,'--pv','045','--samples','10','--style','ft',
        '--aa',$case.aa,'--scale',[string]$case.scale,'--mute','--clean',
        '--output',$output)
    & $Executable @options
    if ($LASTEXITCODE) { throw "AnyDIVA exited with $LASTEXITCODE for $key" }
    $path=Join-Path $output 'pv045-mv-10.000'
    $passes=Read-Passes $path ([double]$case.scale) $case.aa
    $captures[$key]=Read-Image $path
    Write-Host ("{0}: Tone {1}x{2}, Present {3}x{4}, passes {5}" -f
        $key,$passes['Tone mapping'].width,$passes['Tone mapping'].height,
        $passes['Scene to backbuffer'].width,$passes['Scene to backbuffer'].height,$passes.Count)
}
$baseline=$captures['off-1']
foreach ($key in $captures.Keys) {
    if ($key -ne 'off-1') { [void](Compare-Images $baseline $captures[$key] "off-1 vs $key") }
}
Write-Host "Quality checks passed. Captures are in $run"

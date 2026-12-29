# Exercise the same lit model, stage, textures, UI and camera on each bgfx backend.
param(
    [string]$Rom = (Join-Path $PSScriptRoot '..\..\Steam_DLC\rom'),
    [string]$Executable = (Join-Path $PSScriptRoot '..\win-x64\AnyDIVA.exe'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '..\build-tmp\renderer-check'),
    [ValidateSet('d3d11','d3d12','vulkan','opengl')]
    [string[]]$Backend = @('d3d11','d3d12','vulkan','opengl'),
    [switch]$Media
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
function Read-AnyDivaSamples([string]$File) {
    $image = [System.Drawing.Bitmap]::new($File)
    try {
        if ($image.Width -ne 1280 -or $image.Height -ne 720) { throw "Unexpected viewport in $File" }
        $data = [System.Collections.Generic.List[int]]::new()
        # Exclude the transport and song text. Check the stage and character together.
        for ($y = 5; $y -lt 595; $y += 10) {
            for ($x = 5; $x -lt 1280; $x += 10) {
                $pixel = $image.GetPixel($x,$y)
                $data.Add($pixel.R)
                $data.Add($pixel.G)
                $data.Add($pixel.B)
            }
        }
        $range = $data | Measure-Object -Minimum -Maximum
        if ($range.Maximum - $range.Minimum -lt 100) { throw "Low image contrast in $File" }
        return ,$data.ToArray()
    } finally { $image.Dispose() }
}

function Compare-AnyDivaSamples($Samples,$Baseline,[string]$Label,[double]$Limit) {
    [long]$difference = 0
    for ($i = 0; $i -lt $Samples.Length; ++$i) {
        $difference += [Math]::Abs($Samples[$i] - $Baseline[$i])
    }
    $mean = $difference / $Samples.Length
    Write-Host ("{0} mean absolute RGB error {1:F3} / 255" -f $Label,$mean)
    if ($mean -gt $Limit) { throw "Rendering differs for $Label. Inspect $OutputDirectory" }
}

$shots = @('045 10.000 ft')
if ($Media) {
    # Video-only, background video, additive foreground video with AET,
    # both AET layers without 3D, and an authored photo after a seek.
    $shots += '203 10.000 mm','268 10.000 mm','739 105.600 mm','700 1.000 mm','253 166.000 mm'
}
foreach ($shot in $shots) {
    $pv,$time,$style = $shot.Split(' ')
    $file = "pv$pv-mv-$time.png"
    $baseline = $null
    foreach ($api in $Backend) {
        $output = Join-Path $OutputDirectory $api
        $params = @('--rom',$Rom,'--pv',$pv,'--samples',$time,'--style',$style,'--backend',$api,'--mute','--clean')
        & $Executable @params --output $output
        if ($LASTEXITCODE) { throw "AnyDIVA exited with $LASTEXITCODE on $api PV$pv" }
        $samples = Read-AnyDivaSamples (Join-Path $output $file)
        if ($null -eq $baseline) {
            $baseline = $samples
            if ($pv -eq '739' -or $pv -eq '700') {
                $reference = Join-Path $output 'cpu-aet'
                & $Executable @params --output $reference --cpu-aet
                if ($LASTEXITCODE) { throw "AET reference failed on $api PV$pv" }
                $cpu = Read-AnyDivaSamples (Join-Path $reference $file)
                Compare-AnyDivaSamples $samples $cpu "PV$pv $api GPU vs CPU AET" 1.5
            }
        } else {
            # Different drivers can sample texture edges slightly differently.
            Compare-AnyDivaSamples $samples $baseline "PV$pv $api vs $($Backend[0])" 8
        }
    }
}

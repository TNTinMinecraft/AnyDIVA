# Compare actual Live operations on a paused camera using original ROM models.
# This fixture asserts the stock DSC camera and SHADOW_CAST state. Data mods can change both.
param(
    [string]$Executable = (Join-Path $PSScriptRoot '..\win-x64\AnyDIVA.exe'),
    [string]$Rom = (Join-Path $PSScriptRoot '..\..\Steam_DLC\rom'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '..\build-tmp\live-check'),
    [ValidateSet('d3d11','d3d12','vulkan','opengl')]
    [string[]]$Backend = @('d3d11'),
    [switch]$Groups
)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Drawing
$OutputDirectory = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)

# Sample all three channels on a 6-pixel grid. Crop out controls only where the two UIs differ.
function Measure-AnyDivaLiveDifference([string]$Folder,[string]$Left,[string]$Right,[int]$Top,[int]$Bottom) {
    $a=[System.Drawing.Bitmap]::new((Join-Path $Folder "$Left.png"))
    $b=[System.Drawing.Bitmap]::new((Join-Path $Folder "$Right.png"))
    try {
        if ($a.Width -ne 1280 -or $a.Height -ne 720 -or $a.Size -ne $b.Size) {
            throw "Unexpected Live viewport for $Left or $Right"
        }
        [long]$sum=0
        $samples=0
        for ($y=$Top; $y -lt $Bottom; $y+=6) {
            for ($x=4; $x -lt 1280; $x+=6) {
                $p=$a.GetPixel($x,$y)
                $q=$b.GetPixel($x,$y)
                $sum+=[Math]::Abs($p.R-$q.R)+[Math]::Abs($p.G-$q.G)+[Math]::Abs($p.B-$q.B)
                $samples+=3
            }
        }
        return $sum/$samples
    } finally { $a.Dispose();$b.Dispose() }
}

# A picture alone cannot establish whether the expected program and character count were used.
function Assert-AnyDivaLiveFrame([string]$Folder,[string]$Name,[string]$Time,[int]$Roles,[bool]$Ft) {
    $trace=Get-Content (Join-Path $Folder "$Name.debug.txt") -Raw -Encoding utf8
    $style=if ($Ft) { 'FT' } else { 'MM' }
    if (!$trace.Contains("time $Time ") -or !$trace.Contains("actors $Roles ") -or !$trace.Contains("style $style ")) {
        throw "Unexpected time, cast or style in $Folder/$Name"
    }
    $passes=Import-Csv (Join-Path $Folder "$Name.passes.csv")
    if ($passes.pass -notcontains 'Tone mapping') { throw "Missing final color pass in $Folder/$Name" }
    $bright = $passes | Where-Object pass -eq 'Bright pass'
    $width = if ($Ft) { 256 } else { 128 }
    if ($Roles -eq 1 -and ($passes.pass -notcontains 'Stage shadow' -or
                         ($passes.pass -contains 'SSS diffusion') -ne $Ft -or [int]$bright.width -ne $width)) {
        throw "Incorrect live shading path in $Folder/$Name"
    }
}

# Store a numeric summary of both required visual changes and required round trips.
function Assert-AnyDivaLivePair([string]$Folder,[string]$Pair,[bool]$Same,[int]$Top=0,[int]$Bottom=720) {
    $left,$right=$Pair.Split(' ')
    $delta=Measure-AnyDivaLiveDifference $Folder $left $right $Top $Bottom
    $rule=if ($Same) {'same'} else {'different'}
    Write-Host ("$left -> $right  RGB MAE {0:F5} ($rule)" -f $delta)
    if ($Same -and $delta -gt 0.1) { throw "$Pair drifted by $delta in $Folder" }
    if (!$Same -and $delta -lt 0.5) { throw "$Pair was not visibly different in $Folder" }
    [pscustomobject]@{left=$left;right=$right;expect=$rule;top=$Top;bottom=$Bottom;mae=$delta}
}

# Check P2 replacement and rollback separately on both six-performer stages.
function Test-AnyDivaLiveGroup([string]$Api,[int]$Pv,[string]$Time) {
    $folder=Join-Path $OutputDirectory "$Api-$Pv"
    & $Executable --rom $Rom --no-mods --backend $Api --check-live --pv $Pv --start $Time --mute --output $folder
    if ($LASTEXITCODE) { throw "Live group run failed on $Api PV$Pv" }
    foreach ($name in 'group-mm','group-ft','group-preview','group-preview-mm','group-rollback','group-actor',
                       'group-outfit','group-outfit-mm','group-outfit-return','group-restored') {
        Assert-AnyDivaLiveFrame $folder $name $Time 6 ($name -notlike '*-mm')
    }
    $summary=@(
        foreach ($pair in 'group-ft group-rollback','group-ft group-restored','group-outfit group-outfit-return') {
            Assert-AnyDivaLivePair $folder $pair $true
        }
        Assert-AnyDivaLivePair $folder 'group-preview group-actor' $true 40 555
        foreach ($pair in 'group-mm group-ft','group-ft group-actor','group-actor group-outfit',
                           'group-outfit group-outfit-mm','group-preview group-preview-mm') {
            Assert-AnyDivaLivePair $folder $pair $false 40 555
        }
    )
    $summary | Export-Csv (Join-Path $folder 'live-comparison.csv') -Encoding UTF8
}

# Check an actual character-bound stage and a wardrobe-only edit in the same Show.
function Test-AnyDivaStageVariant([string]$Api) {
    $folder=Join-Path $OutputDirectory "$Api-605"
    & $Executable --rom $Rom --no-mods --backend $Api --check-live --pv 605 --start 91 --mute --output $folder
    if ($LASTEXITCODE) { throw "Live stage variant failed on $Api" }
    $summary=@(
        Assert-AnyDivaLivePair $folder 'solo-original solo-rollback' $true
        Assert-AnyDivaLivePair $folder 'solo-original solo-restored' $true
        Assert-AnyDivaLivePair $folder 'solo-preview solo-applied' $true 40 555
        Assert-AnyDivaLivePair $folder 'solo-original solo-applied' $false 40 555
    )
    $summary | Export-Csv (Join-Path $folder 'live-comparison.csv') -Encoding UTF8
}

foreach ($api in $Backend) {
    $folder=Join-Path $OutputDirectory $api
    & $Executable --rom $Rom --no-mods --backend $api --check-live --mute --output $folder
    if ($LASTEXITCODE) { throw "Live run failed on $api" }
    foreach ($name in 'live-mm','live-ft','live-mm-return','live-preview','live-rin','live-changed',
                       'live-changed-mm','live-changed-return','live-default') {
        $ft=$name -notlike 'live-mm*' -and $name -ne 'live-changed-mm'
        Assert-AnyDivaLiveFrame $folder $name '5.767000' 1 $ft
    }
    $summary=@(
        foreach ($pair in 'live-mm live-ft','live-ft live-rin','live-rin live-changed','live-changed live-default',
                           'live-changed live-changed-mm','practice-rom practice-debug') {
            Assert-AnyDivaLivePair $folder $pair $false 40 555
        }
        Assert-AnyDivaLivePair $folder 'live-toolbar live-mm' $false 620 705
        Assert-AnyDivaLivePair $folder 'live-mm live-mm-return' $true
        Assert-AnyDivaLivePair $folder 'live-preview live-rin' $true 40 555
        Assert-AnyDivaLivePair $folder 'live-changed live-changed-return' $true
    )
    $summary | Export-Csv (Join-Path $folder 'live-comparison.csv') -Encoding UTF8
    if ($Groups) {
        Test-AnyDivaStageVariant $api
        Test-AnyDivaLiveGroup $api 268 '9.700000'
        Test-AnyDivaLiveGroup $api 739 '168.000000'
    }
}

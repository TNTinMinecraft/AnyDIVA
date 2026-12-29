# 使用普通和成功分支读取同一份本机谱面。程序内部检查判定、设备、时钟、编辑器互斥、重试与取消。
param(
    [string]$Executable = (Join-Path $PSScriptRoot '..\win-x64\AnyDIVA.exe'),
    [string]$Rom = (Join-Path $PSScriptRoot '..\..\Steam_DLC\rom'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '..\build-tmp\branch-check'),
    [ValidateSet('d3d11','d3d12','vulkan','opengl')]
    [string[]]$Backend = @('d3d11'),
    [switch]$Extended
)
$ErrorActionPreference = 'Stop'
$OutputDirectory = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
$invariant = [Globalization.CultureInfo]::InvariantCulture

# 同一曲目两路必须落在相同音频秒数。背景视频或部分舞台不随分支变化，不能要求像素必有差异。
function Read-AnyDivaBranchFrame([string]$Folder, [string]$Name, [int]$Pv, [int]$Branch) {
    $base = Join-Path $Folder "branch-$Name"
    $trace = Get-Content -Encoding utf8 -Raw -LiteralPath "$base.debug.txt"
    if ($trace -notmatch "^PV $Pv\s" -or $trace -notmatch "  branch $Branch  DSC " -or
        $trace -notmatch '  style FT  submits [1-9]' -or $trace -match '(?m)^warning [^\s]') {
        throw "Incorrect branch or failed scene in $base"
    }
    if ((Get-Item -LiteralPath "$base.png").Length -lt 256 -or
        (Import-Csv -LiteralPath "$base.passes.csv").pass -notcontains 'Tone mapping') {
        throw "Incomplete frame in $base"
    }
    if ($trace -notmatch '(?m)^time ([0-9.]+)  frame ') { throw "Missing clock in $base" }
    [double]::Parse($Matches[1],$invariant)
}

# 这些时刻位于特殊目标之后，同时覆盖混合视频、多人演出、一次和两次附加音效。
$cases=@(
    @{ pv=600; start='166'; se=1 }
    @{ pv=604; start='180.1'; se=1 }
    @{ pv=637; start='188.30242'; se=2 }
)
if ($Extended) {
    $cases += @(
        @{ pv=610; start='172.65'; se=1 }
        @{ pv=602; start='154.5'; se=2 }
        @{ pv=621; start='163.08'; se=1 }
        @{ pv=738; start='134.1'; se=2 }
        @{ pv=740; start='132.66'; se=2 }
        @{ pv=600; start='166'; se=1; cast='RIN:001' }
    )
}
$rows=foreach ($api in $Backend) {
    foreach ($sample in $cases) {
        $pv=$sample.pv
        $id="$api-$pv"
        if ($sample.cast) { $id+='-cast' }
        $folder=Join-Path $OutputDirectory $id
        New-Item -Path $folder -ItemType Directory -Force | Out-Null
        $options=@('--rom',$Rom,'--pv',$pv,'--check-branch','--branch','auto','--mute',
                   '--backend',$api,'--style','ft','--start',$sample.start,'--output',$folder)
        if ($sample.cast) { $options+=@('--cast',$sample.cast) }
        $log=Join-Path $folder 'branch.log'
        & $Executable @options *> $log
        if ($LASTEXITCODE) { Get-Content -LiteralPath $log -Tail 12; throw "Branch execution failed for $id" }
        $trace=Get-Content -Raw -Encoding utf8 -LiteralPath $log
        if ($trace -notmatch 'Automatic branch passed' -or
            $trace -notmatch "PV $pv  target ([0-9.]+)  combo (\d+)  score (\d+)  success sounds (\d+)") {
            throw "Missing branch evidence for $id"
        }
        $gate=[double]::Parse($Matches[1],$invariant)
        $combo=[int]$Matches[2]
        $score=[int]$Matches[3]
        $sounds=[int]$Matches[4]
        $success=Read-AnyDivaBranchFrame $folder 'success' $pv 2
        $normal=Read-AnyDivaBranchFrame $folder 'normal' $pv 1
        if ($normal -ne $success -or $normal -lt $gate -or $combo -lt 1 -or $score -lt 1 -or $sounds -ne $sample.se) {
            throw "Branch comparison failed for $id"
        }
        # 第一条记录对应实际预载，重试复用常驻普通分支的时间不计入该数值。
        if ($trace -notmatch 'polls (\d+)  main_ms ([0-9.eE+-]+)  peak_ms ([0-9.eE+-]+)  wall_ms ([0-9.eE+-]+)') {
            throw "No preparation timing for $id"
        }
        Write-Host "$id  combo $combo  score $score  SE $sounds  peak $($Matches[3]) ms"
        [pscustomobject]@{ backend=$api;pv=$pv;cast=$sample.cast;target=$gate;sample=$success;combo=$combo;
            score=$score;sounds=$sounds;polls=$Matches[1];main_ms=$Matches[2];peak_ms=$Matches[3];wall_ms=$Matches[4] }
    }
}
$rows | Export-Csv -NoTypeInformation -Encoding utf8 -LiteralPath (Join-Path $OutputDirectory 'branches.csv')

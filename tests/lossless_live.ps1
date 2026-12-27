# Interactive Windows test. A synthetic pattern covers the output monitor briefly.
# Run from the repository root. Optional -FrameGenDeviceId and -FrameGenName select a second adapter.
param(
    [Parameter(Mandatory)][string]$Bin,
    [string]$FrameGenName = '',
    [int]$FrameGenVendorId = 0x10de,
    [int]$FrameGenDeviceId = 0
)
$ErrorActionPreference = 'Stop'
$Bin = (Resolve-Path -LiteralPath $Bin).Path
$root = Join-Path ([IO.Path]::GetTempPath()) ("MoonSR-LS-" + [guid]::NewGuid())
$local = $env:LOCALAPPDATA
try {
    $env:LOCALAPPDATA = $root
    New-Item -ItemType Directory -Path "$root\MoonSR" -Force | Out-Null
    $ini = @"
[App]
LosslessEnabled=1
[Scaling]
Enabled=1
VSync=0
ShowCursor=0
[FrameGen]
FlowScalePercent=50
[AntiAliasing]
Enabled=1
Mode=0
[Relief]
Enabled=1
Mode=0
[Neural]
Enabled=1
Runtime=0
[Shaders]
Preset=1
[Gpu]
PerStage=1
FrameGenVendorId=$FrameGenVendorId
FrameGenDeviceId=$FrameGenDeviceId
FrameGenName=$FrameGenName
"@
    $ini | Set-Content -Encoding unicode "$root\MoonSR\settings.ini"
    $pattern = Start-Process "$Bin\moonsr_testpattern.exe" -ArgumentList '--width 960 --height 540 --fps 24 --seconds 25' -WindowStyle Hidden -PassThru
    Start-Sleep -Milliseconds 900
    foreach ($model in 1,2) {
        if ($model -eq 1) {
            $order = 'neural,aa,framegen,relief,upscaling'
            $expected = 'Frame generation > Smart parallax > Upscaling'
        } else {
            $order = 'neural,aa,upscaling,relief,framegen'
            $expected = 'Upscaling > Smart parallax > Frame generation'
        }
        $status = "$root\status-$model.txt"
        $arguments = '--test-source "MoonSR Test Pattern" --test-scaler "LS1 Balanced" --test-fg 2 --test-fg-model ' +
            $model + ' --test-order ' + $order + ' --test-autostart --test-seconds 7 --test-status-file "' + $status + '"'
        $p = Start-Process "$Bin\MoonSR.exe" -ArgumentList $arguments -WindowStyle Hidden -PassThru
        if (!$p.WaitForExit(12000) -or $p.ExitCode -ne 0) { throw "MoonSR test failed. See $root" }
        $data = @{}
        foreach ($line in Get-Content -Encoding utf8 $status) {
            $key,$value = $line -split '=',2
            $data[$key] = $value
        }
        Write-Output $data.engineOrder, $data.stageGpus, $data.frameGen, $data.scaler, $data.generatedFps
        if ($data.state -ne 'Running' -or $data.fgFallback -ne 'false' -or $data.scaler -notlike '*LS1 Balanced' -or
            $data.fgModel -ne @('', 'LSFG 4', 'LSFG 3.1')[$model] -or [double]$data.generatedFps -le 0 -or
            $data.engineOrder -ne "Neural rendering > Anti-aliasing > $expected > Shaders" -or
            ($FrameGenName -and !$data.stageGpus.Contains("Frame generation: $FrameGenName (frames copied across GPUs)"))) {
            throw "Unexpected live pipeline. See $status"
        }
    }
} finally {
    $env:LOCALAPPDATA = $local
    if ($pattern) { $null = $pattern.WaitForExit(26000) }
    Write-Output "Diagnostic files in $root"
}

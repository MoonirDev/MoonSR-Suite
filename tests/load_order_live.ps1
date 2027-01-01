# Runs the real Windows capture pipeline against the bundled pattern. The
# presentation window briefly covers the output display. Settings are isolated.
param(
    [Parameter(Mandatory)][string]$Bin,
    [string]$FrameGenName = '',
    [int]$FrameGenVendorId = 0x10de,
    [int]$FrameGenDeviceId = 0
)
$ErrorActionPreference = 'Stop'
$Bin = (Resolve-Path -LiteralPath $Bin).Path
$root = Join-Path ([IO.Path]::GetTempPath()) ("MoonSR-order-" + [guid]::NewGuid())
$saved = $env:LOCALAPPDATA
try {
    $env:LOCALAPPDATA = $root
    New-Item -ItemType Directory -Path "$root\MoonSR" | Out-Null
    $ini = @"
[Scaling]
Enabled=1
VSync=0
ShowCursor=0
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
    $pattern = Start-Process "$Bin\moonsr_testpattern.exe" -WindowStyle Hidden -PassThru -ArgumentList '--width 960 --height 540 --fps 24 --seconds 11'
    Start-Sleep -Milliseconds 800
    $status = "$root\status.txt"
    $arguments = '--test-page loadorder --test-source "MoonSR Test Pattern" --test-scaler Bilinear --test-fg 2 --test-fg-mode fixed --test-autostart --test-seconds 6 --test-status-file "' + $status + '"'
    $app = Start-Process "$Bin\MoonSR.exe" -ArgumentList $arguments -WindowStyle Hidden -PassThru
    if (!$app.WaitForExit(14000) -or $app.ExitCode -ne 0) { throw 'MoonSR did not exit cleanly' }
    $data = @{}
    foreach ($line in Get-Content -Encoding utf8 $status) {
        $key,$value = $line -split '=',2
        $data[$key] = $value
    }
    foreach ($key in 'gameFps','generatedFps','totalLatencyMs','shaderGpuMs','stage1PrepareMs','stage0Ms','stage1Ms','stage2Ms','stage3Ms','stage4Ms') {
        Write-Output "$key=$($data[$key])"
        if (!$data.ContainsKey($key) -or [double]$data[$key] -le 0) { throw "Missing measurement for $key" }
    }
    foreach ($stage in 0..4) {
        foreach ($side in 'In','Out') {
            $value = $data["stage$stage$side"]
            if ($stage -eq 1 -and $FrameGenName) {
                Write-Output $value
                if ($value -notmatch '\d+\.\d+ ms') { throw "Missing transfer time for $side" }
            } elseif ($value) { throw "Unexpected transfer for stage $stage ($side)" }
        }
    }
} finally {
    $env:LOCALAPPDATA = $saved
    if ($pattern) { $null = $pattern.WaitForExit(12000) }
    Write-Output "Diagnostics in $root"
}

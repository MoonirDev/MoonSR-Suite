# Category A capture benchmark: play a reference LR sequence, capture it with MoonSR's
# production Windows Graphics Capture path, record the presented output, and score it against
# the same ground truth used for the vendor frame exports.
#
# Example:
#   powershell -ExecutionPolicy Bypass -File tools\benchmarks\run_capture_benchmark.ps1 -Scene sponza
#   ... -Scene bistro_interior -Frames 60 -Seconds 10

param(
    [Parameter(Mandatory = $true)]
    [ValidateSet("boxes", "sponza", "bistro", "bistro_interior", "bistro_night",
                 "forest", "particles", "ui", "lab")]
    [string]$Scene,

    [string]$Root = "",
    [string]$ReferenceSet = "",
    [string]$RecordingDir = "",
    [string]$OutputSet = "",
    [string]$Tag = "",
    [string]$MoonSRExe = "",
    [string]$BenchExe = "",
    [int]$Frames = 120,
    [int]$Seconds = 20,
    [int]$PlayerFps = 30
)

$ErrorActionPreference = "Stop"

if (-not $Root) { $Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
if (-not $ReferenceSet) {
    $referenceTag = switch ($Scene) {
        "boxes" { "boxes_exp1" }
        "sponza" { "sponza_exp1" }
        "bistro" { "sr_compare_bistro_exterior_exp1" }
        "bistro_interior" { "sr_compare_bistro_interior_exp1" }
        "bistro_night" { "sr_compare_bistro_night_exp1" }
        "forest" { "sr_compare_forest_exp1" }
        "particles" { "sr_compare_particles_exp1" }
        "ui" { "sr_compare_ui_exp1" }
        "lab" { "sr_compare_lab_exp1" }
    }
    $ReferenceSet = Join-Path $Root "benchmarks\output\sr_compare\captures_$referenceTag"
}
if (-not $RecordingDir) { $RecordingDir = Join-Path $Root "benchmarks\output\moonsr_capture\${Scene}_720p_scriptcheck" }
if (-not $OutputSet) { $OutputSet = Join-Path $Root "benchmarks\output\sr_compare\captures_${Scene}_scriptcheck" }
if (-not $Tag) { $Tag = "sr_compare_${Scene}_scriptcheck" }
if (-not $MoonSRExe) { $MoonSRExe = Join-Path $Root "build\alsr-m0-verify\bin\MoonSR.exe" }
if (-not $BenchExe) { $BenchExe = Join-Path $Root "build\alsr-m0-verify\bin\moonsr_bench.exe" }

$inputDir = Join-Path $ReferenceSet "input"
$nativeDir = Join-Path $ReferenceSet "native"
$player = Join-Path $Root "tools\benchmarks\lr_player.py"
$score = Join-Path $Root "tools\benchmarks\score_capture_recording.py"
$statusFile = Join-Path $RecordingDir "status.txt"
$logDir = Join-Path $Root "build\alsr-m0-verify"
$log = Join-Path $logDir "capture_${Scene}_scriptcheck.log"

foreach ($path in @($inputDir, $nativeDir, $player, $score, $MoonSRExe, $BenchExe)) {
    if (-not (Test-Path $path)) { throw "missing required path: $path" }
}
New-Item -ItemType Directory -Force -Path $logDir, (Split-Path $RecordingDir) | Out-Null
if (Test-Path $RecordingDir) { Remove-Item $RecordingDir -Recurse -Force }

$python = (Get-Command python -ErrorAction Stop).Source
$pythonw = (Get-Command pythonw -ErrorAction SilentlyContinue).Source
if (-not $pythonw) { $pythonw = $python }

Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class CaptureBenchCursor {
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
}
"@
[CaptureBenchCursor]::SetCursorPos(0, 0) | Out-Null

$playerArgs = "`"$player`" --frames-dir `"$inputDir`" --title `"SR Compare LR Player`" --fps $PlayerFps"
$playerProcess = Start-Process -FilePath $pythonw -ArgumentList $playerArgs -PassThru
try {
    $deadline = (Get-Date).AddSeconds(15)
    $window = $null
    while (-not $window -and (Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 250
        $window = Get-Process -ErrorAction SilentlyContinue |
            Where-Object { $_.MainWindowTitle -eq "SR Compare LR Player" } |
            Select-Object -First 1
    }
    if (-not $window) { throw "the LR player window did not appear" }

    "player pid $($playerProcess.Id), window pid $($window.Id), client should be 1280x720"
    $moonArgs = @(
        "--test-source", "SR Compare LR Player",
        "--test-autostart",
        "--test-scaler", "MoonSR (experimental)",
        "--test-upscaling", "on",
        "--test-fg", "1",
        "--test-cursor", "0",
        "--test-counter", "0",
        "--test-sharpness", "0",
        "--test-record", $RecordingDir,
        "--test-record-frames", "$Frames",
        "--test-seconds", "$Seconds",
        "--test-status-file", $statusFile
    )
    & $MoonSRExe @moonArgs 2>&1 | Tee-Object -FilePath $log
    "MoonSR exit $LASTEXITCODE"
} finally {
    if ($playerProcess -and -not $playerProcess.HasExited) { Stop-Process -Id $playerProcess.Id -Force -ErrorAction SilentlyContinue }
    Get-Process -ErrorAction SilentlyContinue |
        Where-Object { $_.MainWindowTitle -eq "SR Compare LR Player" } |
        Stop-Process -Force -ErrorAction SilentlyContinue
}

$inCount = (Get-ChildItem $RecordingDir -Filter "in_*.png" -ErrorAction SilentlyContinue).Count
$outCount = (Get-ChildItem $RecordingDir -Filter "out_*_real.png" -ErrorAction SilentlyContinue).Count
if ($inCount -eq 0 -or $outCount -eq 0) { throw "recording has no paired frames ($inCount in, $outCount out)" }
if ($inCount -lt [Math]::Ceiling($Frames * 0.9) -or $outCount -lt [Math]::Ceiling($Frames * 0.9)) {
    throw "recording is incomplete: requested $Frames frames, got $inCount in / $outCount out"
}
"recorded $inCount inputs and $outCount real outputs"

& $python $score --recording $RecordingDir --reference-input $inputDir --reference-native $nativeDir --out $OutputSet
if ($LASTEXITCODE -ne 0) { throw "capture-set assembly failed" }

& $BenchExe --capture-set $OutputSet --tag $Tag
if ($LASTEXITCODE -ne 0) { throw "capture-set scoring failed" }

python (Join-Path $PSScriptRoot "score_flip.py") --capture-set $OutputSet --tag $Tag --psnr-summary
if ($LASTEXITCODE -ne 0) { throw "FLIP scoring failed" }
python (Join-Path $PSScriptRoot "score_msssim.py") --capture-set $OutputSet --tag $Tag --psnr-summary
if ($LASTEXITCODE -ne 0) { throw "MS-SSIM scoring failed" }
python (Join-Path $PSScriptRoot "score_lpips.py") --capture-set $OutputSet --tag $Tag --psnr-summary
if ($LASTEXITCODE -ne 0) { throw "LPIPS scoring failed" }
python (Join-Path $PSScriptRoot "analyze_capture_set.py") --capture-set $OutputSet --tag $Tag
if ($LASTEXITCODE -ne 0) { throw "capture-set analysis failed" }

python (Join-Path $PSScriptRoot "source_balanced_capture.py") --capture-set $OutputSet --tag $Tag
if ($LASTEXITCODE -ne 0) { throw "source-balanced scoring failed" }

$summary = Join-Path $Root "benchmarks\output\results\capture_set_${Tag}_summary.csv"
"summary: $summary"
Get-Content $summary

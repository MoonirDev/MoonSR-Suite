# Run the SR_Compare vendor matrix and score it with the shared MoonSR metrics.
# Produces TAA/FSR1/FSR2/FSR3.1.6/XeSS frame exports, then FLIP/MS-SSIM/LPIPS.
# `fsr3` is the FidelityFX SDK 2.4.0 ffx_upscale provider (FSR 3.1.6).
#
# Example:
#   powershell -ExecutionPolicy Bypass -File tools\benchmarks\run_vendor_matrix.ps1 -Scene bistro_exterior
#   ... -Scene bistro_night -Exposure 16 -CameraPath ...\bistro_exterior_24.json

param(
    [Parameter(Mandatory = $true)]
    [string]$Scene,
    [string]$Root = "",
    [string]$SrCompare = "",
    [string]$Tag = "",
    [int]$Frames = 24,
    [string]$Output = "1920x1080",
    [string]$RenderScale = "0.6667",
    [string]$Exposure = "1.0",
    [string]$CameraPath = ""
)

# SR_Compare writes progress lines to stderr; keep native stderr from aborting the run.
$ErrorActionPreference = "Continue"
if (-not $Root) { $Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
if (-not $SrCompare) { $SrCompare = Join-Path $Root "..\sr_compare\build\app\Release\sr_compare.exe" }
if (-not $Tag) { $Tag = "sr_compare_${Scene}_exp1" }

$outputRoot = Join-Path $Root "benchmarks\output\sr_compare"
$fsrDir = Join-Path $outputRoot "${Tag}_vendor_fsr"
$xessDir = Join-Path $outputRoot "${Tag}_vendor_xess"
$unjitteredDir = Join-Path $outputRoot "${Tag}_unjittered"
$captureSet = Join-Path $outputRoot "captures_${Tag}"
$bench = Join-Path $Root "build\alsr-m0-verify\bin\moonsr_bench.exe"
$makeSet = Join-Path $PSScriptRoot "make_capture_set.py"
$logDir = Join-Path $Root "build\alsr-m0-verify"
$env:SR_METRIC_STDOUT = "1"

foreach ($path in @($SrCompare, $bench, $makeSet)) {
    if (-not (Test-Path $path)) { throw "missing required path: $path" }
}
New-Item -ItemType Directory -Force -Path $logDir, $outputRoot | Out-Null
foreach ($dir in @($fsrDir, $xessDir, $unjitteredDir, $captureSet)) {
    if (Test-Path $dir) { Remove-Item $dir -Recurse -Force }
}

$common = @("--scene", $Scene, "--frames", "$Frames", "--output", $Output,
            "--render-scale", $RenderScale, "--gt-ssaa", "--exposure", $Exposure)
if ($CameraPath) { $common += @("--camera-path", $CameraPath) }

"--- FSR/TAA pass"
& $SrCompare compare @common --upscalers taa,fsr1,fsr2,fsr3 --export-frames $fsrDir 2>&1 |
    Tee-Object -FilePath (Join-Path $logDir "vendor_${Tag}_fsr.log") |
    Select-String '^compare:|frames=|error|failed'
if ($LASTEXITCODE -ne 0) { throw "FSR/TAA compare failed with exit $LASTEXITCODE" }

"--- XeSS pass"
& $SrCompare compare @common --upscalers taa,fsr1,fsr3,xess --export-frames $xessDir 2>&1 |
    Tee-Object -FilePath (Join-Path $logDir "vendor_${Tag}_xess.log") |
    Select-String '^compare:|frames=|error|failed'
if ($LASTEXITCODE -ne 0) { throw "XeSS compare failed with exit $LASTEXITCODE" }

"--- unjittered FSR1 pass (LR/GT reference)"
& $SrCompare compare @common --upscalers fsr1 --export-frames $unjitteredDir 2>&1 |
    Tee-Object -FilePath (Join-Path $logDir "vendor_${Tag}_unjittered.log") |
    Select-String '^compare:|frames=|error|failed'
if ($LASTEXITCODE -ne 0) { throw "unjittered compare failed with exit $LASTEXITCODE" }

python $makeSet --out $captureSet --gt-export $unjitteredDir --vendor-dir $fsrDir --vendor-dir $xessDir --ignore-duplicate fsr1
if ($LASTEXITCODE -ne 0) { throw "capture-set assembly failed" }

# FSR1 is a spatial plugin: use the unjittered reference column, not the jittered one.
Get-ChildItem $unjitteredDir -Filter "frame_*_FSR1.png" | ForEach-Object {
    $name = $_.Name -replace "_FSR1", ""
    Copy-Item $_.FullName (Join-Path $captureSet "fsr1\$name") -Force
}

& $bench --capture-set $captureSet --tag $Tag
if ($LASTEXITCODE -ne 0) { throw "capture-set scoring failed" }

python (Join-Path $PSScriptRoot "score_flip.py") --capture-set $captureSet --tag $Tag --psnr-summary
python (Join-Path $PSScriptRoot "score_msssim.py") --capture-set $captureSet --tag $Tag --psnr-summary
python (Join-Path $PSScriptRoot "score_lpips.py") --capture-set $captureSet --tag $Tag --psnr-summary

$summary = Join-Path $Root "benchmarks\output\results\comparison_${Tag}.csv"
"summary: $summary"
Get-Content $summary

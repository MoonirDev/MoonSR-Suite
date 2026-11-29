# Score MoonSR offline on an existing SR_Compare capture set.
#
# The vendor matrix writes native/ and input/; this script replays the recorded
# low-res frames through MoonSR's real ScalePass shaders with `moonsr_bench
# --native-frames --input-frames --save-all-frames`, copies the MoonSR and Seed
# Spatial outputs into the capture set as `moonsr/` and `seed_spatial/`, and
# re-runs the same PSNR/SSIM/FLIP/MS-SSIM/LPIPS/analysis pass as the vendor
# columns.  Everything is scored on the same 8-bit PNGs with the same code.
#
# Example:
#   powershell -ExecutionPolicy Bypass -File tools\benchmarks\run_moonsr_offline.ps1 `
#       -Scene bistro_interior
#
# Pass -DepthReject 0.2 to feed the capture set's depth/ sequence to MoonSR's
# Category B history gate and score the depth variant as a new method directory
# (-MethodName moonsr_depth -OnlyMoonSR -OutputTag <capture tag>_depth).

param(
    [Parameter(Mandatory = $true)]
    [string]$Scene,

    [int]$Frames = 24,
    [double]$Scale = 1.5,
    [string]$Tag = "",
    [string]$OutputTag = "",
    [string]$CaptureSet = "",
    [string]$MethodName = "moonsr",
    [string]$Methods = "seed spatial,seed lanczos-3,alsr",
    [string]$Root = "",
    [string]$BenchExe = "",
    [double]$DepthReject = 0.0,
    [switch]$OnlyMoonSR,
    [switch]$SkipAnalysis
)

$ErrorActionPreference = "Stop"

if (-not $Root) { $Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
if (-not $Tag) { $Tag = "sr_compare_${Scene}_exp1" }
if (-not $OutputTag) { $OutputTag = $Tag }
if (-not $BenchExe) { $BenchExe = Join-Path $Root "build\alsr-m0-verify\bin\moonsr_bench.exe" }
if (-not $CaptureSet) { $CaptureSet = Join-Path $Root "benchmarks\output\sr_compare\captures_$Tag" }
if ($OnlyMoonSR) { $Methods = "alsr" }

$captureSet = $CaptureSet
$nativeDir = Join-Path $captureSet "native"
$inputDir = Join-Path $captureSet "input"
$depthDir = Join-Path $captureSet "depth"
$offlineRoot = Join-Path $Root "benchmarks\output\moonsr_offline"
$scaleLabel = $Scale.ToString("0.0", [System.Globalization.CultureInfo]::InvariantCulture) + "x"
$scaleArg = $Scale.ToString("0.###", [System.Globalization.CultureInfo]::InvariantCulture)
$offlineSet = Join-Path $offlineRoot "captures\t_$OutputTag\native_recording_${scaleLabel}_recorded_point"
$resultsDir = Join-Path $Root "benchmarks\output\results"
$logDir = Join-Path $Root "build\alsr-m0-verify"
$depthArg = $DepthReject.ToString("0.###", [System.Globalization.CultureInfo]::InvariantCulture)
$useDepth = $DepthReject -gt 0.0 -and (Test-Path $depthDir)

foreach ($path in @($BenchExe, $nativeDir, $inputDir)) {
    if (-not (Test-Path $path)) { throw "missing required path: $path" }
}
New-Item -ItemType Directory -Force -Path $logDir, $resultsDir | Out-Null

$benchArgs = @("--native-frames", $nativeDir, "--input-frames", $inputDir, "--adapter", "5060",
               "--scales", $scaleArg, "--frames", "$Frames", "--seq-warmup", "0",
               "--methods", $Methods, "--save-all-frames",
               "--out-dir", $offlineRoot, "--tag", $OutputTag)
if ($useDepth) { $benchArgs += @("--depth-frames", $depthDir, "--depth-reject", $depthArg) }
& $BenchExe @benchArgs 2>&1 |
    Tee-Object -FilePath (Join-Path $logDir "moonsr_offline_${OutputTag}.log") |
    Select-String "PSNR|wrote .*temporal_summary|depth:"
if ($LASTEXITCODE -ne 0) { throw "moonsr_bench native-frames failed with exit $LASTEXITCODE" }
if (-not (Test-Path $offlineSet)) { throw "missing offline capture set: $offlineSet" }

$pairs = @()
$pairs += ,@("MoonSR", $MethodName)
if (-not $OnlyMoonSR) { $pairs += ,@("Seed_Spatial", "seed_spatial") }
foreach ($pair in $pairs) {
    $source = Join-Path $offlineSet $pair[0]
    if (-not (Test-Path $source)) { throw "missing offline output: $source" }
    $target = Join-Path $captureSet $pair[1]
    if (Test-Path $target) { Remove-Item $target -Recurse -Force }
    Copy-Item $source $target -Recurse
}

& $BenchExe --capture-set $captureSet --tag $OutputTag
if ($LASTEXITCODE -ne 0) { throw "capture-set scoring failed with exit $LASTEXITCODE" }

python (Join-Path $PSScriptRoot "score_flip.py") --capture-set $captureSet --tag $OutputTag --psnr-summary
if ($LASTEXITCODE -ne 0) { throw "FLIP scoring failed" }
python (Join-Path $PSScriptRoot "score_msssim.py") --capture-set $captureSet --tag $OutputTag --psnr-summary
if ($LASTEXITCODE -ne 0) { throw "MS-SSIM scoring failed" }
python (Join-Path $PSScriptRoot "score_lpips.py") --capture-set $captureSet --tag $OutputTag --psnr-summary
if ($LASTEXITCODE -ne 0) { throw "LPIPS scoring failed" }

if (-not $SkipAnalysis) {
    $analysisArgs = @("--capture-set", $captureSet, "--tag", $OutputTag)
    if ($useDepth) {
        $analysisArgs += @("--depth-reject", $depthArg)
    }
    python (Join-Path $PSScriptRoot "analyze_capture_set.py") @analysisArgs
    if ($LASTEXITCODE -ne 0) { throw "capture-set analysis failed" }
}

$summary = Join-Path $resultsDir "comparison_${OutputTag}.csv"
"summary: $summary"
Get-Content $summary

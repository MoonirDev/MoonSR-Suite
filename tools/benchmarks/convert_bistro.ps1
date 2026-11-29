# Extract the NVIDIA Bistro archive and convert the exterior FBX to glTF with Blender.
# Run after Bistro.zip has finished downloading.
#
# Example:
#   powershell -ExecutionPolicy Bypass -File tools\benchmarks\convert_bistro.ps1

param(
    [string]$Root = "",
    [string]$Zip = (Join-Path $env:TEMP "Bistro.zip"),
    [string]$Blender = "blender.exe",
    [string]$SourceDir = "",
    [string]$OutDir = "",
    [string]$Fbx = "",
    [string]$ImageFormat = "AUTO",
    [switch]$Force
)

$ErrorActionPreference = "Stop"
if (-not $Root) { $Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
if (-not $SourceDir) { $SourceDir = Join-Path $Root "..\sr_compare\assets\bistro_src" }
if (-not $OutDir) { $OutDir = Join-Path $Root "..\sr_compare\assets\bistro" }

foreach ($path in @($Zip, $Blender, (Join-Path $PSScriptRoot "convert_bistro.py"))) {
    if (-not (Test-Path $path)) { throw "missing required path: $path" }
}
$sourceFull = [System.IO.Path]::GetFullPath($SourceDir)
$outFull = [System.IO.Path]::GetFullPath($OutDir)

if ($Force -and (Test-Path $sourceFull)) { Remove-Item $sourceFull -Recurse -Force }
if (-not (Test-Path $sourceFull)) {
    New-Item -ItemType Directory -Force -Path $sourceFull | Out-Null
    "extracting $Zip -> $sourceFull"
    tar -xf $Zip -C $sourceFull
    if ($LASTEXITCODE -ne 0) { throw "extraction failed with exit $LASTEXITCODE" }
}

if (-not $Fbx) {
    $candidate = Get-ChildItem $sourceFull -Recurse -Filter "BistroExterior.fbx" |
        Select-Object -First 1 -ExpandProperty FullName
    if (-not $candidate) { throw "BistroExterior.fbx not found under $sourceFull" }
    $Fbx = $candidate
}
$fbxFull = [System.IO.Path]::GetFullPath($Fbx)
if (-not (Test-Path $fbxFull)) { throw "missing FBX: $fbxFull" }

New-Item -ItemType Directory -Force -Path $outFull | Out-Null
$target = Join-Path $outFull "BistroExterior.gltf"
$log = Join-Path $Root "build\alsr-m0-verify\convert_bistro.log"
New-Item -ItemType Directory -Force -Path (Split-Path $log) | Out-Null

"converting $fbxFull -> $target"
& $Blender --background --factory-startup --python (Join-Path $PSScriptRoot "convert_bistro.py") -- `
    --fbx $fbxFull --out $target --image-format $ImageFormat 2>&1 | Tee-Object -FilePath $log
if ($LASTEXITCODE -ne 0) { throw "Blender conversion failed with exit $LASTEXITCODE" }
if (-not (Test-Path $target)) { throw "conversion did not produce $target" }

$files = Get-ChildItem $outFull -Recurse -File | Measure-Object -Property Length -Sum
"glTF: $target"
"output: $($files.Count) files, $([math]::Round($files.Sum / 1MB, 1)) MiB"

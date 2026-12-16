$ErrorActionPreference='Stop'
$folder=Join-Path $PSScriptRoot 'data'
New-Item -ItemType Directory -Path $folder -Force | Out-Null
$client='MoonNR-local-quality-research/1.0'
$records=foreach ($id in 'fabric_pattern_07','rock_boulder_dry','wood_table_001','rusty_metal_02','red_brick_03','concrete_wall_006') {
    $asset=Invoke-RestMethod -Uri "https://api.polyhaven.com/files/$id" -UserAgent $client -TimeoutSec 25
    $key=if($id -eq 'fabric_pattern_07'){'col_1'}else{'Diffuse'}
    $spec=$asset.$key.'4k'.jpg
    if (!$spec -or $spec.url -notmatch '^https://dl\.polyhaven\.org/file/ph-assets/Textures/jpg/4k/[a-zA-Z0-9_/-]+\.jpg$' -or $spec.size -gt 44000000) {throw "Unexpected map for $id $key $($spec.url) $($asset.PSObject.Properties.Name)"}
    $name=[System.IO.Path]::GetFileName($spec.url)
    if (!$name.StartsWith($id)) {throw "Unexpected file $name"}
    $dest=Join-Path $folder $name
    if (!(Test-Path -LiteralPath $dest)) {
        Invoke-WebRequest -Uri $spec.url -OutFile $dest -UserAgent $client -TimeoutSec 90 -MaximumRetryCount 2
    }
    if((Get-Item -LiteralPath $dest).Length -ne $spec.size -or (Get-FileHash -LiteralPath $dest -Algorithm MD5).Hash -ne $spec.md5) {throw "Integrity check failed for $name"}
    $role=if($id -eq 'red_brick_03'){'selection'}elseif($id -eq 'concrete_wall_006'){'reserve'}else{'train'}
    Write-Host $name $role $spec.size
    [PSCustomObject]@{name=$name;usage=$role;map=$key;url=$spec.url;page="https://polyhaven.com/a/$id";license='CC0';bytes=$spec.size;sha256=(Get-FileHash -LiteralPath $dest -Algorithm SHA256).Hash}
}
$records | Export-Csv -LiteralPath (Join-Path $folder 'sources.csv') -Encoding utf8

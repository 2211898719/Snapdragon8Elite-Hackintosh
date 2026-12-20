[CmdletBinding()]
param(
    [ValidateSet('120hz', '60hz')]
    [string]$Profile = '120hz',

    [string]$Release = 'v13.18',

    [string]$ImagePath = '',

    [Parameter(Mandatory = $true)]
    [string]$Serial,

    [string]$ExpectedSha256 = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path

if ([string]::IsNullOrWhiteSpace($ImagePath)) {
    $releaseDir = Join-Path $repoRoot "out\releases\$Release"
    if (-not (Test-Path -LiteralPath $releaseDir)) {
        throw "Release directory not found: $releaseDir"
    }
    $matches = @(Get-ChildItem -LiteralPath $releaseDir -Filter "*$Profile*.img" -File | Sort-Object Name)
    if ($matches.Count -eq 0) {
        throw "No *$Profile*.img found in $releaseDir"
    }
    if ($matches.Count -gt 1) {
        $names = ($matches | ForEach-Object { $_.Name }) -join ', '
        throw "Multiple images match '*$Profile*.img' in $releaseDir ($names); pass -ImagePath explicitly."
    }
    $ImagePath = $matches[0].FullName
}

if (-not (Test-Path -LiteralPath $ImagePath)) {
    throw "Boot image not found: $ImagePath"
}

$item = Get-Item -LiteralPath $ImagePath
$sha256 = (Get-FileHash -LiteralPath $ImagePath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Output ("Image   : {0}" -f $item.FullName)
Write-Output ("Size    : {0} bytes" -f $item.Length)
Write-Output ("SHA-256 : {0}" -f $sha256)

if (-not [string]::IsNullOrWhiteSpace($ExpectedSha256)) {
    $want = $ExpectedSha256.Trim().ToLowerInvariant()
    if ($sha256 -ne $want) {
        throw "SHA-256 mismatch: expected $want, got $sha256"
    }
    Write-Output 'Hash    : VERIFIED MATCH'
}

$fb = Get-Command fastboot -ErrorAction SilentlyContinue
if (-not $fb) {
    throw 'fastboot executable not found in PATH'
}

$devices = & fastboot devices 2>&1 | Out-String
if ($LASTEXITCODE -ne 0) {
    throw "fastboot devices failed: $devices"
}
if ($devices -notmatch [regex]::Escape($Serial)) {
    throw "Fastboot device '$Serial' not detected. Current fastboot devices:`n$devices"
}

Write-Output ("Booting RAM image onto device {0} (fastboot boot ONLY, never flash)..." -f $Serial)
& fastboot -s $Serial boot $item.FullName
if ($LASTEXITCODE -ne 0) {
    throw "fastboot boot failed with exit code $LASTEXITCODE"
}

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Command,

    [string]$Port = 'COM5',

    [int]$Baud = 115200,

    [int]$TimeoutSec = 25,

    [string]$LogPath = '',

    [switch]$Raw
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Remove-AnsiSequences([string]$Text) {
    if ([string]::IsNullOrEmpty($Text)) { return '' }
    $t = $Text -replace "`r", ''
    $t = [regex]::Replace($t, '\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)', '')
    $t = [regex]::Replace($t, '\x1b\[[0-9;?]*[A-Za-z]', '')
    $t = [regex]::Replace($t, '\x1b[=>]', '')
    $t = $t -replace '\x07', ''
    return $t
}

function Write-PacedBytes($SerialPort, [string]$Payload) {
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($Payload + "`r")
    for ($i = 0; $i -lt $bytes.Length; $i += 32) {
        $len = [Math]::Min(32, $bytes.Length - $i)
        $SerialPort.Write($bytes, $i, $len)
        Start-Sleep -Milliseconds 10
    }
}

$markerId = [guid]::NewGuid().ToString('N').Substring(0, 8)
$doneToken = "__DONE_${markerId}__"
$markerRegex = "(?m)^${doneToken}$"

$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, 'None', 8, 'One'
$sp.DtrEnable = $true
$sp.RtsEnable = $true
$sp.ReadTimeout = 500
$sp.WriteTimeout = 1000
$sp.Encoding = [System.Text.Encoding]::UTF8

$timedOut = $false
$captured = ''
try {
    $sp.Open()
    Start-Sleep -Milliseconds 150
    $null = $sp.ReadExisting()

    Write-PacedBytes $sp ("{0}; printf '\n__DONE_%s__\n' {1}" -f $Command, $markerId)

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $rawBuf = ''
    while ($sw.Elapsed.TotalSeconds -lt $TimeoutSec) {
        $chunk = $sp.ReadExisting()
        if ($chunk) {
            $rawBuf += $chunk
            $clean = Remove-AnsiSequences $rawBuf
            if ($clean -match $markerRegex) {
                Start-Sleep -Milliseconds 60
                $tail = $sp.ReadExisting()
                if ($tail) { $rawBuf += $tail }
                $captured = if ($Raw) { $rawBuf } else { Remove-AnsiSequences $rawBuf }
                break
            }
        }
        Start-Sleep -Milliseconds 50
    }

    if ([string]::IsNullOrEmpty($captured) -and $sw.Elapsed.TotalSeconds -ge $TimeoutSec) {
        $timedOut = $true
        $captured = if ($Raw) { $rawBuf } else { Remove-AnsiSequences $rawBuf }
        $sp.Write([byte[]]@(3), 0, 1)
        Start-Sleep -Seconds 1
        $after = $sp.ReadExisting()
        if ($after) {
            $captured += if ($Raw) { $after } else { Remove-AnsiSequences $after }
        }
    }
}
finally {
    if ($sp.IsOpen) { $sp.Close() }
    $sp.Dispose()
}

if (-not [string]::IsNullOrWhiteSpace($LogPath)) {
    $parent = Split-Path -Parent $LogPath
    if ($parent) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }
    Set-Content -LiteralPath $LogPath -Value $captured -Encoding UTF8
}

Write-Output $captured
if ($timedOut) {
    Write-Error "COM5 command timed out after $TimeoutSec s (Ctrl-C sent)."
    exit 2
}

[CmdletBinding()]
param(
    [string]$Port = 'COM5',
    [int]$Baud = 115200,
    [int]$DurationSec = 300,
    [string]$OutFile = 'D:\piano-macos\local\telemetry\v13.19\com5_bt_stream.log',
    [string]$RemoteCommand = 'log stream --info --style compact --predicate ''process CONTAINS[c] "bluetooth" OR process CONTAINS[c] "audio" OR subsystem == "com.apple.bluetooth"'''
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
    for ($i = 0; $i -lt $bytes.Length; $i += 16) {
        $len = [Math]::Min(16, $bytes.Length - $i)
        $SerialPort.Write($bytes, $i, $len)
        Start-Sleep -Milliseconds 20
    }
}

$outDir = Split-Path -Parent $OutFile
if ($outDir) {
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
}

$sp = [System.IO.Ports.SerialPort]::new($Port, $Baud, [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One)
$sp.DtrEnable = $true
$sp.RtsEnable = $true
$sp.Encoding = [System.Text.Encoding]::UTF8
$sp.ReadTimeout = 250
$sp.WriteTimeout = 1000
$sp.NewLine = "`n"

$sw = $null
$lines = 0
$bytes = 0
$status = 'COMPLETED_TIMEOUT'

try {
    $sp.Open()
    Start-Sleep -Milliseconds 150
    $null = $sp.ReadExisting()

    $sw = [System.IO.StreamWriter]::new($OutFile, $false, [System.Text.UTF8Encoding]::new($false))
    $sw.AutoFlush = $true
    $sw.WriteLine(("[{0}] COM5_STREAM_START port={1} baud={2} duration={3}s" -f (Get-Date -Format 'HH:mm:ss.fff'), $Port, $Baud, $DurationSec))

    Write-PacedBytes $sp $RemoteCommand

    $deadline = [DateTime]::UtcNow.AddSeconds($DurationSec)
    $partial = [System.Text.StringBuilder]::new()
    while ([DateTime]::UtcNow -lt $deadline) {
        try {
            $chunk = $sp.ReadExisting()
            if ($chunk -and $chunk.Length -gt 0) {
                $bytes += [System.Text.Encoding]::UTF8.GetByteCount($chunk)
                for ($i = 0; $i -lt $chunk.Length; $i++) {
                    $ch = $chunk[$i]
                    if ($ch -eq "`r") { continue }
                    if ($ch -eq "`n") {
                        $line = Remove-AnsiSequences ($partial.ToString())
                        [void]$partial.Clear()
                        $sw.WriteLine(("[{0}] {1}" -f (Get-Date -Format 'HH:mm:ss.fff'), $line))
                        $lines++
                    } else {
                        [void]$partial.Append($ch)
                    }
                }
            } else {
                Start-Sleep -Milliseconds 40
            }
        } catch [System.TimeoutException] {
            continue
        } catch [System.IO.IOException] {
            $status = 'PORT_DISCONNECTED_OR_REBOOT'
            $sw.WriteLine(("[{0}] {1}: {2}" -f (Get-Date -Format 'HH:mm:ss.fff'), $status, $_.Exception.Message))
            break
        } catch [System.UnauthorizedAccessException] {
            $status = 'PORT_DISCONNECTED_OR_REBOOT'
            $sw.WriteLine(("[{0}] {1}: {2}" -f (Get-Date -Format 'HH:mm:ss.fff'), $status, $_.Exception.Message))
            break
        } catch [System.InvalidOperationException] {
            $status = 'PORT_DISCONNECTED_OR_REBOOT'
            $sw.WriteLine(("[{0}] {1}: {2}" -f (Get-Date -Format 'HH:mm:ss.fff'), $status, $_.Exception.Message))
            break
        }
    }
    if ($partial.Length -gt 0) {
        $tailLine = Remove-AnsiSequences ($partial.ToString())
        $sw.WriteLine(("[{0}] {1}" -f (Get-Date -Format 'HH:mm:ss.fff'), $tailLine))
        $lines++
    }
    $sw.WriteLine(("[{0}] COM5_STREAM_END status={1} lines={2} bytes={3}" -f (Get-Date -Format 'HH:mm:ss.fff'), $status, $lines, $bytes))
}
finally {
    if ($status -eq 'COMPLETED_TIMEOUT' -and $sp.IsOpen) {
        try {
            $sp.Write([byte[]]@(3), 0, 1)
            Start-Sleep -Milliseconds 200
        } catch {}
    }
    if ($sw) { try { $sw.Dispose() } catch {} }
    if ($sp.IsOpen) { try { $sp.Close() } catch {} }
    $sp.Dispose()
}

Write-Output ("OUT_FILE={0}" -f $OutFile)
Write-Output ("STATUS={0} LINES={1} BYTES={2}" -f $status, $lines, $bytes)
exit 0

[CmdletBinding()]
param(
    [string]$Port = 'COM4',
    [int]$Baud = 115200,
    [int]$DurationSec = 180,
    [string]$OutFile = 'D:\piano-macos\local\telemetry\v13.19\com4_bt_reboot.log'
)

$ErrorActionPreference = 'Stop'
$outDir = Split-Path -Parent $OutFile
if ($outDir) {
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
}

$sp = [System.IO.Ports.SerialPort]::new($Port, $Baud, [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One)
$sp.DtrEnable = $true
$sp.RtsEnable = $true
$sp.Encoding = [System.Text.Encoding]::UTF8
$sp.ReadTimeout = 250
$sp.NewLine = "`n"

$sw = $null
$lines = 0
$bytes = 0
$status = 'COMPLETED_TIMEOUT'

try {
    $sp.Open()
    $sw = [System.IO.StreamWriter]::new($OutFile, $false, [System.Text.UTF8Encoding]::new($false))
    $sw.AutoFlush = $true
    $header = ("[{0}] COM4_CAPTURE_START port={1} baud={2} duration={3}s" -f (Get-Date -Format 'HH:mm:ss.fff'), $Port, $Baud, $DurationSec)
    $sw.WriteLine($header)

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
                        $line = $partial.ToString()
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
        $sw.WriteLine(("[{0}] {1}" -f (Get-Date -Format 'HH:mm:ss.fff'), $partial.ToString()))
        $lines++
    }
    $sw.WriteLine(("[{0}] COM4_CAPTURE_END status={1} lines={2} bytes={3}" -f (Get-Date -Format 'HH:mm:ss.fff'), $status, $lines, $bytes))
}
finally {
    if ($sw) { try { $sw.Dispose() } catch {} }
    if ($sp.IsOpen) { try { $sp.Close() } catch {} }
    $sp.Dispose()
}

Write-Output ("OUT_FILE={0}" -f $OutFile)
Write-Output ("STATUS={0} LINES={1} BYTES={2}" -f $status, $lines, $bytes)
exit 0

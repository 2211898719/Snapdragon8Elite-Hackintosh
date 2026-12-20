[CmdletBinding()]
param(
    [string]$Text = '',

    [string]$Key = '',

    [switch]$PressReturn,

    [switch]$StatusOnly,

    [string]$Port = 'COM6',

    [int]$DelayMs = 12
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$pianoInputPy = Join-Path $repoRoot 'src\UniXNU-xiaomipad8pro\tooling\native\piano-input.py'
if (-not (Test-Path -LiteralPath $pianoInputPy)) {
    throw "piano-input.py not found at $pianoInputPy"
}

if (-not $StatusOnly -and [string]::IsNullOrEmpty($Text) -and [string]::IsNullOrEmpty($Key) -and -not $PressReturn) {
    throw 'Specify -Text, -Key, -PressReturn, or -StatusOnly.'
}

$lines = @()
if (-not $StatusOnly) {
    $pyOneLiner = "import importlib.util,os,sys; spec=importlib.util.spec_from_file_location('pi',sys.argv[1]); pi=importlib.util.module_from_spec(spec); spec.loader.exec_module(pi); t=sys.stdin.read(); t=t[:-2] if t.endswith('\r\n') else (t[:-1] if t.endswith('\n') else t); k=os.environ.get('PIANO_HID_KEY',''); r=os.environ.get('PIANO_HID_RET','0')=='1'; out=(pi.text_lines(t) if t else [])+(pi.key_lines(k) if k else [])+(pi.press(0,pi.KEYS['return']) if r else []); print('\n'.join(out))"
    $prevKey = $env:PIANO_HID_KEY
    $prevRet = $env:PIANO_HID_RET
    $env:PIANO_HID_KEY = $Key
    $env:PIANO_HID_RET = if ($PressReturn) { '1' } else { '0' }
    try {
        $raw = $Text | & python -c $pyOneLiner $pianoInputPy
        if ($LASTEXITCODE -ne 0) {
            throw "python report generation failed with exit code $LASTEXITCODE"
        }
        $lines = @($raw | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
    }
    finally {
        $env:PIANO_HID_KEY = $prevKey
        $env:PIANO_HID_RET = $prevRet
    }
}

$sp = New-Object System.IO.Ports.SerialPort $Port, 115200, 'None', 8, 'One'
$sp.NewLine = "`n"
$sp.ReadTimeout = 1000
$sp.WriteTimeout = 1000
$sp.DtrEnable = $true
$sp.RtsEnable = $true
$sp.Open()
$sp.DiscardInBuffer()

$succeeded = $false
try {
    $sp.WriteLine('?')
    $before = $sp.ReadLine().Trim()
    if ([string]::IsNullOrEmpty($before) -or $before.StartsWith('err')) {
        throw "HID status query failed: $before"
    }
    Write-Output "BEFORE: $before"

    if ($StatusOnly) {
        $succeeded = $true
        return
    }

    $sp.WriteLine('R')
    $relAck = $sp.ReadLine().Trim()
    if ([string]::IsNullOrEmpty($relAck) -or $relAck.StartsWith('err')) {
        throw "HID release failed: $relAck"
    }

    $firstAck = $null
    $lastAck = $null
    foreach ($line in $lines) {
        $sp.WriteLine($line)
        $ack = $sp.ReadLine().Trim()
        if ([string]::IsNullOrEmpty($ack) -or $ack.StartsWith('err')) {
            throw "HID command rejected ($line): $ack"
        }
        if ($null -eq $firstAck) { $firstAck = $ack }
        $lastAck = $ack
        if ($DelayMs -gt 0) {
            Start-Sleep -Milliseconds $DelayMs
        }
    }

    $sp.WriteLine('?')
    $after = $sp.ReadLine().Trim()
    if ([string]::IsNullOrEmpty($after) -or $after.StartsWith('err')) {
        throw "HID post-status failed: $after"
    }
    Write-Output ("SENT  : {0} reports ({1} .. {2})" -f $lines.Count, $firstAck, $lastAck)
    Write-Output "AFTER : $after"
    $succeeded = $true
}
finally {
    if (-not $succeeded -and $sp.IsOpen) {
        try { $sp.WriteLine('R') } catch {}
    }
    if ($sp.IsOpen) { $sp.Close() }
    $sp.Dispose()
}

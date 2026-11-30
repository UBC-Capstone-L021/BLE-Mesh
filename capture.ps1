[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Port,
    [string]$OutputFile = (Join-Path $PSScriptRoot ('logs\mesh-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.log')),
    [ValidateRange(0, 86400)][int]$DurationSeconds = 0
)

$ErrorActionPreference = 'Stop'
$meshLogPath = [IO.Path]::GetFullPath($OutputFile)
$meshLogParent = Split-Path -Parent $meshLogPath
New-Item -ItemType Directory -Path $meshLogParent -Force | Out-Null
$meshSerial = New-Object IO.Ports.SerialPort $Port,115200,None,8,one
$meshWriter = $null
try {
    $meshSerial.Open()
    $meshWriter = New-Object IO.StreamWriter($meshLogPath, $true)
    $meshWriter.AutoFlush = $true
    Write-Host "Recording $Port to $meshLogPath. Press Ctrl+C to stop."
    $meshCaptureStart = [DateTime]::UtcNow
    while ($DurationSeconds -eq 0 -or ([DateTime]::UtcNow - $meshCaptureStart).TotalSeconds -lt $DurationSeconds) {
        $meshText = $meshSerial.ReadExisting()
        if ($meshText) {
            $meshWriter.Write($meshText)
            Write-Host -NoNewline $meshText
        }
        Start-Sleep -Milliseconds 25
    }
} finally {
    if ($meshWriter) { $meshWriter.Dispose() }
    if ($meshSerial.IsOpen) { $meshSerial.Close() }
    $meshSerial.Dispose()
}

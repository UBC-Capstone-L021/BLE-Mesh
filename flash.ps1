[CmdletBinding()]
param(
    [string]$BuildDirectory = 'C:\ncs\tmp\capstone_mesh\build',
    [string]$DeviceId,
    [switch]$Erase
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath (Join-Path $BuildDirectory 'mesh_data\zephyr\zephyr.hex') -PathType Leaf)) {
    throw "No built firmware found in $BuildDirectory. Run build.ps1 first."
}
$BuildDirectory = (Resolve-Path -LiteralPath $BuildDirectory).Path

$meshToolchain = 'C:\ncs\toolchains\5f5ef0cea0'
$meshEnvironment = Get-Content -LiteralPath (Join-Path $meshToolchain 'environment.json') -Raw | ConvertFrom-Json
$savedEnvironment = @{}
$variableNames = @($meshEnvironment.env_vars | ForEach-Object { $_.key }) + @('ZEPHYR_BASE')
foreach ($name in $variableNames) {
    $savedEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}

Push-Location 'C:\ncs\v3.4.2'
try {
    foreach ($entry in $meshEnvironment.env_vars) {
        if ($entry.type -eq 'relative_paths') {
            $value = ($entry.values | ForEach-Object { Join-Path $meshToolchain $_ }) -join ';'
            if ($entry.existing_value_treatment -eq 'prepend_to') {
                $value += ';' + [Environment]::GetEnvironmentVariable($entry.key, 'Process')
            }
        } else {
            $value = $entry.value
        }
        [Environment]::SetEnvironmentVariable($entry.key, $value, 'Process')
    }
    $env:ZEPHYR_BASE = 'C:\ncs\v3.4.2\zephyr'
    # Explicitly suppress west flash's automatic rebuild.
    $meshFlashArguments = @('flash', '--no-rebuild', '-d', $BuildDirectory)
    if ($DeviceId) {
        $meshFlashArguments += @('--dev-id', $DeviceId)
    }
    if ($Erase) {
        Write-Warning 'Erasing existing firmware and saved mesh credentials before programming the built image.'
        $meshFlashArguments += '--erase'
    }
    & west @meshFlashArguments
    if ($LASTEXITCODE -ne 0) {
        throw "Mesh flash failed (exit code $LASTEXITCODE)."
    }
} finally {
    Pop-Location
    foreach ($name in $variableNames) {
        [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name], 'Process')
    }
}

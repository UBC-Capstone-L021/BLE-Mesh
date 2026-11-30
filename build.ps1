[CmdletBinding()]
param(
    [string]$BuildDirectory = 'C:\ncs\tmp\capstone_mesh\build'
)

$ErrorActionPreference = 'Stop'
# Zephyr's Kconfig CMake integration cannot use this OneDrive path with spaces.
# A directory junction points to the original sources; there is no copied tree.
$meshAliasParent = 'C:\ncs\tmp\capstone_mesh'
$meshSourceAlias = Join-Path $meshAliasParent 'mesh_data'
New-Item -ItemType Directory -Path $meshAliasParent -Force | Out-Null
if (Test-Path -LiteralPath $meshSourceAlias) {
    $existingAlias = Get-Item -LiteralPath $meshSourceAlias
    if ($existingAlias.LinkType -ne 'Junction' -or $existingAlias.Target -notcontains $PSScriptRoot) {
        throw "Expected a junction to $PSScriptRoot at $meshSourceAlias; refusing to overwrite it."
    }
} else {
    New-Item -ItemType Junction -Path $meshSourceAlias -Target $PSScriptRoot | Out-Null
}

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
    & west build --sysbuild -b nrf54l15dk/nrf54l15/cpuapp -d $BuildDirectory $meshSourceAlias
    if ($LASTEXITCODE -ne 0) {
        throw "Mesh build failed (exit code $LASTEXITCODE)."
    }
} finally {
    Pop-Location
    foreach ($name in $variableNames) {
        [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name], 'Process')
    }
}

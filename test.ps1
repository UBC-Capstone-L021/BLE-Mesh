[CmdletBinding()]
param(
    [string]$Compiler = 'C:\ncs\tmp\capstone_mesh\test-tools\tcc\tcc.exe',
    [string]$OutputDirectory = 'C:\ncs\tmp\capstone_mesh\host-tests'
)

$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
Push-Location $PSScriptRoot
try {
    foreach ($meshNodeCount in @(3, 2)) {
        $meshTestExe = Join-Path $OutputDirectory "test-mesh-$meshNodeCount.exe"
        & $Compiler -std=c99 -Wall -Werror "-DMT_NODE_COUNT=$meshNodeCount" -Isrc src/mesh_test.c tests/test_mesh_test.c -o $meshTestExe
        if ($LASTEXITCODE -ne 0) { throw "Host test compile failed ($meshNodeCount nodes)." }
        & $meshTestExe
        if ($LASTEXITCODE -ne 0) { throw "Protocol tests failed ($meshNodeCount nodes)." }
    }
} finally {
    Pop-Location
}

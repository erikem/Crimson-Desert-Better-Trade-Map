param(
    [Parameter(Mandatory = $true)][string]$Cdmw,
    [int]$WaitForGameExitPid
)

$ErrorActionPreference = 'Stop'
if ($WaitForGameExitPid) {
    $oldGame = Get-Process -Id $WaitForGameExitPid -ErrorAction SilentlyContinue
    if ($oldGame -and $oldGame.ProcessName -eq 'CrimsonDesert') {
        Wait-Process -InputObject $oldGame
    }
}

Push-Location (Split-Path $PSScriptRoot)
try {
    & uv.exe run --no-project --with numpy --with lz4 --with pillow python tools/prototype_trade_map.py --cdmw $Cdmw
    exit $LASTEXITCODE
} finally {
    Pop-Location
}

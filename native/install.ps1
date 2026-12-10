param(
    [Parameter(Mandatory = $true)][string]$Game,
    [Parameter(Mandatory = $true)][string]$Build
)

$ErrorActionPreference = 'Stop'
$gameRoot = (Resolve-Path -LiteralPath $Game).Path
$buildRoot = (Resolve-Path -LiteralPath $Build).Path
$pluginRoot = Join-Path $gameRoot 'bin64'
$exe = Join-Path $pluginRoot 'CrimsonDesert.exe'
$expected = '9A3C2EA9EDEBD115A3BBEB5691D335D47C82FB864F604B0ED93129CF2B3ACFE3'
if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -ne $expected) {
    throw 'TRADE_ASI_GAME_BUILD_UNSUPPORTED'
}
$files = @('BetterTradeMapLocale.tsv', 'BetterTradeMapCarriers.tsv', 'BetterTradeMapCursor.ani', 'BetterTradeMapQuote.asi')
foreach ($file in $files) {
    if ((Get-Item -LiteralPath (Join-Path $buildRoot $file)).Length -eq 0) {
        throw "TRADE_ASI_BUILD_FILE_EMPTY $file"
    }
}
if (Get-Process -Name 'CrimsonDesert' -ErrorAction SilentlyContinue) {
    throw 'TRADE_ASI_GAME_MUST_BE_CLOSED'
}

$backup = Join-Path $buildRoot ('backup-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
$null = New-Item -ItemType Directory -Path $backup
foreach ($file in $files) {
    $installed = Join-Path $pluginRoot $file
    if (Test-Path -LiteralPath $installed -PathType Leaf) {
        Copy-Item -LiteralPath $installed -Destination (Join-Path $backup $file)
    }
}
foreach ($file in $files) {
    $source = Join-Path $buildRoot $file
    $dest = Join-Path $pluginRoot $file
    Copy-Item -LiteralPath $source -Destination $dest -Force
    if ((Get-FileHash -LiteralPath $source).Hash -ne (Get-FileHash -LiteralPath $dest).Hash) {
        throw "TRADE_ASI_INSTALL_VERIFY_FAILED $file"
    }
}
Write-Output "Installed native Trade Map plugin into $pluginRoot"
Write-Output "Previous files backed up to $backup"

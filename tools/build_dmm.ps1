param(
    [Parameter(Mandatory = $true)][string]$Game,
    [Parameter(Mandatory = $true)][string]$Cdmw,
    [Parameter(Mandatory = $true)][string]$NativeBuild,
    [string]$Output = (Join-Path $PSScriptRoot '../out/dmm')
)

$ErrorActionPreference = 'Stop'
$gameRoot = (Resolve-Path -LiteralPath $Game).Path
$cdmwRoot = (Resolve-Path -LiteralPath $Cdmw).Path
$nativeRoot = (Resolve-Path -LiteralPath $NativeBuild).Path
$exe = Join-Path $gameRoot 'bin64/CrimsonDesert.exe'
$expected = '9A3C2EA9EDEBD115A3BBEB5691D335D47C82FB864F604B0ED93129CF2B3ACFE3'
if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -ne $expected) {
    throw 'TRADE_ASI_GAME_BUILD_UNSUPPORTED'
}
$cdmwRevision = & git -C $cdmwRoot rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $cdmwRevision -ne '0c34111cd3555efcd09910be8610664628251b8f') {
    throw 'TRADE_CDMW_REVISION_MISMATCH'
}

$null = New-Item -ItemType Directory -Path $Output -Force
$outputRoot = (Resolve-Path -LiteralPath $Output).Path
$generated = Join-Path $outputRoot 'Generated'
$null = New-Item -ItemType Directory -Path $generated -Force
$layout = Join-Path $generated 'Better Trade Map.zip'
$carriers = Join-Path $generated 'BetterTradeMapCarriers.tsv'
$builder = Join-Path $PSScriptRoot 'build_native_ui_preview.py'
$exporter = Join-Path $PSScriptRoot 'export_asi_names.py'
$catalog = Join-Path $PSScriptRoot 'trade-catalog.json'

uv run --no-project --with numpy --with lz4 --with pillow python $builder --game $gameRoot --cdmw $cdmwRoot --catalog-json $catalog --output $layout
if ($LASTEXITCODE -ne 0) { throw 'TRADE_LAYOUT_PREPARATION_FAILED' }
uv run --no-project --with numpy --with lz4 --with pillow python $exporter --game $gameRoot --cdmw $cdmwRoot --output $carriers --carriers-only
if ($LASTEXITCODE -ne 0) { throw 'TRADE_CATALOG_PREPARATION_FAILED' }

Add-Type -AssemblyName System.IO.Compression.FileSystem
$package = Join-Path $outputRoot 'Better Trade Map-1.0.1-DMM.zip'
Copy-Item -LiteralPath $layout -Destination $package -Force
$archive = [IO.Compression.ZipFile]::Open($package, [IO.Compression.ZipArchiveMode]::Update)
try {
    foreach ($name in @('BetterTradeMapLocale.tsv', 'BetterTradeMapCarriers.tsv', 'BetterTradeMapCursor.ani')) {
        $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, (Join-Path $generated $name), "Better Trade Map/$name")
    }
    $asi = Join-Path $nativeRoot 'BetterTradeMapQuote.asi'
    $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $asi, 'Better Trade Map/BetterTradeMapQuote.asi')
    foreach ($name in @('MinHook-LICENSE.txt', 'ImGui-LICENSE.txt')) {
        $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, (Join-Path $nativeRoot $name), "Better Trade Map/licenses/$name")
    }
} finally {
    $archive.Dispose()
}
Write-Output "DMM package: $package"

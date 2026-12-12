param(
    [Parameter(Mandatory = $true)][string]$MinHook,
    [Parameter(Mandatory = $true)][string]$ImGui,
    [string]$Output = (Join-Path $PSScriptRoot '..\diagnostics\native-build')
)

$ErrorActionPreference = 'Stop'
$minHookRoot = (Resolve-Path -LiteralPath $MinHook).Path
$revision = & git -C $minHookRoot rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $revision -ne 'c3fcafdc10146beb5919319d0683e44e3c30d537') {
    throw 'MINHOOK_REVISION_MISMATCH'
}
$imguiRoot = (Resolve-Path -LiteralPath $ImGui).Path
$revision = & git -C $imguiRoot rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $revision -ne '6d910d5487d11ca567b61c7824b0c78c569d62f0') {
    throw 'IMGUI_REVISION_MISMATCH'
}
$null = New-Item -ItemType Directory -Force -Path $Output
$buildPath = (Resolve-Path -LiteralPath $Output).Path
Push-Location $buildPath
try {
    $sources = @('buffer.c', 'hook.c', 'trampoline.c', 'hde\hde64.c') |
        ForEach-Object { Join-Path $minHookRoot "src\$_" }
    & cl.exe /nologo /O2 /MD /c @sources
    if ($LASTEXITCODE -ne 0) { throw 'MINHOOK_BUILD_FAILED' }
    $imguiSources = @('imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp',
        'backends\imgui_impl_dx12.cpp', 'backends\imgui_impl_win32.cpp') |
        ForEach-Object { Join-Path $imguiRoot $_ }
    & cl.exe /nologo /std:c++20 /O2 /MD /EHsc /c "/I$imguiRoot" @imguiSources
    if ($LASTEXITCODE -ne 0) { throw 'IMGUI_BUILD_FAILED' }
    $nativeSources = @('map_quote.cpp', 'quote_host.cpp', 'game_addresses.cpp', 'trade_view.cpp', 'trade_renderer.cpp', 'trade_native_input.cpp', 'trade_cargo.cpp', 'trade_settings.cpp', 'trade_locale.cpp') |
        ForEach-Object { Join-Path $PSScriptRoot $_ }
    & cl.exe /nologo /std:c++20 /utf-8 /O2 /MD /W4 /WX /EHsc /LD "/I$minHookRoot\include" "/I$imguiRoot" "/I$imguiRoot\backends" @nativeSources buffer.obj hook.obj trampoline.obj hde64.obj imgui.obj imgui_draw.obj imgui_tables.obj imgui_widgets.obj imgui_impl_dx12.obj imgui_impl_win32.obj bcrypt.lib d3d12.lib dxgi.lib user32.lib gdi32.lib imm32.lib dwmapi.lib /FeBetterTradeMap.asi
    if ($LASTEXITCODE -ne 0) { throw 'TRADE_NATIVE_ASI_BUILD_FAILED' }
    Copy-Item -LiteralPath (Join-Path $minHookRoot 'LICENSE.txt') -Destination 'MinHook-LICENSE.txt'
    Copy-Item -LiteralPath (Join-Path $imguiRoot 'LICENSE.txt') -Destination 'ImGui-LICENSE.txt'
    Get-Item -LiteralPath 'BetterTradeMap.asi'
} finally {
    Pop-Location
}

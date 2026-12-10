# Build Better Trade Map 1.0.1

These commands are for developers and reviewers. Players import the release ZIP into DMM as described in the [README](README.md).

## Build the ASI

Use Windows x64 and Visual Studio with **Desktop development with C++**, including the MSVC x64 tools and Windows SDK. Open **Developer PowerShell for Visual Studio** with the x64 toolchain. Start from the repository root at the release revision.

~~~powershell
New-Item -ItemType Directory -Force deps | Out-Null
git clone https://github.com/TsudaKageyu/minhook.git deps/minhook
git -C deps/minhook checkout --detach c3fcafdc10146beb5919319d0683e44e3c30d537
git clone https://github.com/ocornut/imgui.git deps/imgui
git -C deps/imgui checkout --detach 6d910d5487d11ca567b61c7824b0c78c569d62f0

.\native\build.ps1 -MinHook '.\deps\minhook' -ImGui '.\deps\imgui' -Output '.\out\native'
~~~

The output is `out/native/BetterTradeMapQuote.asi` and the two dependency notices. The ASI build needs Git and the x64 compiler. A game installation and DMM are needed only to run the finished mod.

## Build the DMM ZIP

Install [uv](https://docs.astral.sh/uv/getting-started/installation/) and make it available on PATH. Use **Crimson Desert 2.07.00** for Steam on Windows (Steam build **27279318**, executable **1.0.0.3999**). Build the ASI first.

~~~powershell
git clone https://github.com/Ratty123/CDMW-Full.git deps/CDMW
git -C deps/CDMW checkout --detach 0c34111cd3555efcd09910be8610664628251b8f

$game = 'C:\Program Files (x86)\Steam\steamapps\common\Crimson Desert'
.\tools\build_dmm.ps1 -Game $game -Cdmw '.\deps\CDMW' -NativeBuild '.\out\native' -Output '.\out\dmm'
~~~

The script generates the layout and supporting resources from the local game installation, then combines them with the compiled ASI. The deliverable is `out/dmm/Better Trade Map-1.0.1-DMM.zip`. The build command reads the game installation and writes its outputs to the specified output directory.

## Source layout

- `native/` contains the C++ plugin and its MSVC build script.
- `tools/` contains the layout generator, catalog and localization inputs, DMM packaging, and developer diagnostics.
- `licenses/` contains the upstream notices for the two libraries statically linked into the ASI.

See [release verification](docs/release-verification.md) for the download hashes, supported executable fingerprint, and test results.

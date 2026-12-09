# Nexus review · Better Trade Map 1.0.0

The compiled component in the DMM download is `BetterTradeMapQuote.asi`, a Windows x64 ASI plugin for the in-game trading overlay. Its complete C++ source is in [native](../native), with [build instructions](../BUILD.md) using pinned MinHook and Dear ImGui revisions.

| Uploaded file | SHA-256 |
| --- | --- |
| `Better Trade Map-1.0.0-DMM.zip` | `a760d9b304014134917ed15b8e7f49192eb25a3d858d04db641d70631b829be4` |
| `Better Trade Map/BetterTradeMapQuote.asi` (inside the ZIP) | `3b1c1a80fa04c26687d9e3425d0b15215f8df86f8bb7b47f30b23c8c0119d273` |

The ASI was built with Visual Studio Developer PowerShell 18.11.3. The same source built from the original workspace matched the released ASI except for six bytes in the PE COFF and debug-directory timestamps, at file offsets `0x108–0x10A` and `0xA1DE4–0xA1DE6`. The separate source snapshot also built successfully. MSVC output can differ when the build environment or source directory changes.

The Nexus ZIP contains one mod directory with `modinfo.json`, three map and font layout files under `files/`, the ASI, two TSV data files, the game cursor, and the two library license notices. The published source repository provides the code and the inputs used to regenerate the package locally from the supported game build.

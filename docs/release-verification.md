# Release verification · Better Trade Map 1.0.0

erikem tested the included ASI and layout in-game on **Crimson Desert 2.07.01** on Steam (Windows). The package identifies erikem as the author in DMM.

| File | SHA-256 |
| --- | --- |
| `Better Trade Map-1.0.0-DMM.zip` | `ca8589965a368d92eb9f62cc4d8d0319b7f9b622ac418fd52651e299fed5f14c` |
| `Better Trade Map/BetterTradeMap.asi` inside the ZIP | `5b0e9d2d101b086ee0ab5571c669a93f529685dbf5cdbe52301192d65cd29e5c` |
| Local game executable used for verification | `99663eedd467a04b4c79dc1bd250003c9be49e39043eba853052efdb0c4ada8b` |

- The ZIP contains one DMM mod folder with `modinfo.json`, the ASI, two TSV files, the game cursor, three UI replacements, and the MinHook and Dear ImGui license notices. It uses standard ZIP compression.
- The UI replacements include the Crimson Desert world-map layout and two font configuration files modified by the [layout generator](../tools/build_native_ui_preview.py). The [build guide](../BUILD.md) regenerates them from the supported local game archives.
- The in-game catalog probe matched 59 goods and 1,045 offers across 146 trade posts. DMM served all three UI replacements and erikem confirmed that the installed ASI and layout worked in-game.
- A second ASI build from the publication checkout used the same sources and pinned dependencies. Its differences were PE timestamps and an embedded diagnostic source path. The two builds used Visual Studio Developer PowerShell 18.11.3.

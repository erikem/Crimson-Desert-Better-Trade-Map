# Release verification · Better Trade Map 1.0.0

erikem tested the included ASI and layout in-game on **Crimson Desert 2.07.00** on Steam (Windows). The package identifies erikem as the author in DMM.

| File | SHA-256 |
| --- | --- |
| `Better Trade Map-1.0.0-DMM.zip` | `fa3cf6c85efcda5159c4deb050321cc1162e5bf675c761ece82cd949e5eb8ac2` |
| `Better Trade Map/BetterTradeMap.asi` inside the ZIP | `b1f6d7a16bf86b52a08ff473b7e92963023367ecba013eed987dc241a8995f94` |
| Local game executable used for verification | `9a3c2ea9edebd115a3bbeb5691d335d47c82fb864f604b0ed93129cf2b3acfe3` |

- The ZIP contains one DMM mod folder with `modinfo.json`, the ASI, two TSV files, the game cursor, three UI replacements, and the MinHook and Dear ImGui license notices. It uses standard ZIP compression.
- The UI replacements include the Crimson Desert world-map layout and two font configuration files modified by the [layout generator](../tools/build_native_ui_preview.py). The [build guide](../BUILD.md) regenerates them from the supported local game archives.
- The in-game catalog probe matched 59 goods and 1,045 offers across 146 trade posts. DMM served all three UI replacements and the player's smoke test passed on the corrected ASI.
- A second ASI build from the publication checkout used the same sources and pinned dependencies. Its differences were PE timestamps and an embedded diagnostic source path. The two builds used Visual Studio Developer PowerShell 18.11.3.

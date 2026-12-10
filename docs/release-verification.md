# Release verification · Better Trade Map 1.0.2

Better Trade Map 1.0.1 was tested by erikem on **Crimson Desert 2.07.00** on Steam (Windows). Version 1.0.2 uses the same ASI bytes under the name `BetterTradeMap.asi`. No game logic or layout changed.

| File | SHA-256 |
| --- | --- |
| `Better Trade Map-1.0.2-DMM.zip` | `13cbca4489cd706ea80f67ac6979c022e203d9fded3f59dff520e312408f5cb3` |
| `Better Trade Map/BetterTradeMap.asi` inside the ZIP | `b1f6d7a16bf86b52a08ff473b7e92963023367ecba013eed987dc241a8995f94` |
| Local game executable used for verification | `9a3c2ea9edebd115a3bbeb5691d335d47c82fb864f604b0ed93129cf2b3acfe3` |

- The ZIP contains one DMM mod folder with `modinfo.json`, the ASI, two TSV files, the game cursor, three UI replacements, and the MinHook and Dear ImGui license notices. It uses standard ZIP compression.
- The UI replacements include the Crimson Desert world-map layout and two font configuration files modified by the [layout generator](../tools/build_native_ui_preview.py). The [build guide](../BUILD.md) regenerates them from the supported local game archives.
- The in-game catalog probe matched 59 goods and 1,045 offers across 146 trade posts. DMM served all three UI replacements and the player's smoke test passed on the corrected ASI.
- A second ASI build from the publication checkout used the same sources and pinned dependencies. Its differences were PE timestamps and an embedded diagnostic source path. The two builds used Visual Studio Developer PowerShell 18.11.3.

The [v1.0.1 verification record](https://github.com/erikem/Crimson-Desert-Better-Trade-Map/blob/v1.0.1/docs/release-verification.md) covers the tested game update build. The [v1.0.0 verification record](https://github.com/erikem/Crimson-Desert-Better-Trade-Map/blob/v1.0.0/docs/release-verification.md) documents the previous version.

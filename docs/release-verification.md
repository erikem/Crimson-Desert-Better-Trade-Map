# Release verification · Better Trade Map 1.0.0

erikem tested the included ASI and layout in-game on **Crimson Desert 2.07.01** on Steam (Windows). The package identifies erikem as the author in DMM.

The hashes below identify the exact Nexus upload and its embedded ASI. A fresh build is for source review.

| File | SHA-256 |
| --- | --- |
| `Better Trade Map-1.0.0-DMM.zip` | `ca8589965a368d92eb9f62cc4d8d0319b7f9b622ac418fd52651e299fed5f14c` |
| `Better Trade Map/BetterTradeMap.asi` inside the ZIP | `5b0e9d2d101b086ee0ab5571c669a93f529685dbf5cdbe52301192d65cd29e5c` |
| Local game executable used for verification | `99663eedd467a04b4c79dc1bd250003c9be49e39043eba853052efdb0c4ada8b` |

- The ZIP contains one DMM mod folder with `modinfo.json`, the ASI, two TSV files, the game cursor, three UI replacements, and the MinHook and Dear ImGui license notices. It uses standard ZIP compression.
- The UI replacements include the Crimson Desert world-map layout and two font configuration files modified by the [layout generator](../tools/build_native_ui_preview.py). The [build guide](../BUILD.md) regenerates them from the supported local game archives.
- The in-game catalog probe matched 59 goods and 1,045 offers across 146 trade posts. DMM served all three UI replacements and erikem confirmed that the installed ASI and layout worked in-game.
- A clean checkout of commit `79d20e359c789a3d794f7aed669a22d433ded914` built successfully using the documented commands and pinned dependency revisions. Nine ZIP entries matched the upload byte-for-byte. The ASI was the only entry with different contents.
- A rebuild from the publication checkout matched the uploaded ASI apart from 47 bytes in PE timestamps and an embedded diagnostic source path. Other checkout paths can also change the linked layout. Builds used Visual Studio Developer PowerShell 18.11.3. Fresh ZIPs carry their own entry timestamps.
- To verify the exact upload, compare the SHA-256 of the downloaded ZIP and its extracted ASI with the table. The [build guide at the source commit](https://github.com/erikem/Crimson-Desert-Better-Trade-Map/blob/79d20e359c789a3d794f7aed669a22d433ded914/BUILD.md) builds the ASI with the compiler and pinned libraries. Building the ZIP also requires the specified local Steam game build.

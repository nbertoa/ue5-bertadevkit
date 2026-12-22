# Validation record — 2026-12-22 (UE 5.9)

First build and test run after moving the repository to Unreal Engine 5.9.

- Environment: UE **5.9.0**, MSVC **14.50.35741**, Win64 Development Editor. UE 5.9 rejects MSVC 14.51.36231.
- Build: `BertaDevKitHostEditor` compiled and linked at `04cc344` and again at `927a6ab`, with no errors or warnings in Berta code. The builds were incremental, not a clean rebuild.
- Tests: all 89 selected Automation Tests passed across the two commits below. There was no single run of all 89 on one commit.

| Commit | Tests | Passed | Passed with warnings | Failed |
| --- | --- | --- | --- | --- |
| `04cc344` | `Validate-BertaDevKit.ps1` | 63 | 2 | 1 |
| `04cc344` | Tests the script does not select | 22 | 0 | 1 |
| `927a6ab` | World and UI groups, rerun after the fix | 17 | 0 | 0 |

The two failures were defects in the tests. `BertaDevKit.World.Debug.InvalidContext` created an abstract `UObject` and also failed in UE 5.8. `BertaDevKit.UI.VideoPlayer.SkipContracts` used a tolerance below `float` rounding error. `927a6ab` changes only test files, so the other 72 tests were not repeated.

One Localization test passed with a warning because an HTTP request made by the engine got no response.

## Ultimate Gameplay Camera

The vendor has no UE 5.9 version installed in the engine, so version 1.92 was tested from a Git-ignored local copy. Its only change is `EngineVersion` 5.9.0 in the `.uplugin`. The plugin and `BertaUltimateGameplayCameraExt` compiled and linked, both `BertaDevKit.UGC` tests passed, and the plugin's 39 Blueprints compiled without errors.

## Not covered

- Combo Graph, GAS Companion and Black Eye Camera extensions on UE 5.9.
- Camera behavior in PIE, including collision, focus and transitions.
- Real desktop capture, DualSense and serial hardware. Automation Tests ran with `-NullRHI`.
- Packaged builds.

# EnshroudedVRM 0.7.0

Play Enshrouded as your VRM avatar. By **lightnill**. [Source and releases on GitHub](https://github.com/lightnill/EnshroudedVRM)

The Portuguese installation guide is LEIA-ME-PT-BR.txt at the top of the player ZIP.

**Active work in progress.** Avatar replacement, MToon shading, optional outlines, local voice lip sync and Kiln chainloading are working on supported builds. Reflections, matcaps, transparency and low-light shading are still being refined. HDR and frame generation remain unsupported. Brief native-character fallbacks and loading or frame-time spikes can still occur on heavy models.

**Development note:** This mod is built with extensive AI coding assistance, directed, tested, and verified by the author. Full source code and exact-hash VirusTotal scan results are published with each release so anyone can inspect or rebuild it.

Avatar replacement supports Enshrouded Steam build **27410447**. The optional input loader can start independently on other game builds.

Launch normally in SDR. Administrator mode, HDR and frame generation are unsupported. If your PC sustains 30 FPS but struggles to hold 60, try a 30 FPS cap for steadier motion.

## New in 0.7.0

In F8, assign a VRM to a player, then enable **Lip-sync for other players** (off by default). When that player's VRM is active, its mouth follows the proximity voice you hear in multiplayer. The mod processes audio the game already receives on your PC. It adds no network traffic and saves no audio. Your own **Voice to viseme** switch works independently. Both features share mouth strength, sensitivity and smoothing.

**Going back to 0.6.5.1?** Turn off **Lip-sync for other players** and let settings save before downgrading. Alternatively, close the game and remove the "remoteVoiceEnabled" entry from %LOCALAPPDATA%\EnshroudedVRM\State\mod-settings.json. Otherwise 0.6.5.1 uses defaults and cannot save your preferences.

## New in 0.6.5.1

Restores avatar replacement for Steam build 27410447 by updating the game addresses and compatibility data. The shaders, input loader and local voice library are unchanged from 0.6.5.

## New in 0.6.5

- **Render-thread CPU optimizations:** Narrowed per-submission owner revalidation to live guarded rows, replaced linear Vulkan descriptor-pool and handle lookups with indexed/reverse-mapped tracking, flattened descriptor-set layout declarations, and retired descriptor sets by pool. Measured on desktop Ultra Performance (Steam build 27234833): roughly +15 FPS (+29%) with MToon replacement active and +11 FPS with replacement off versus 0.6.4.2.
- **Kiln 0.2.0-dev.32.37+ / 32.38+ compatibility:** Accepts wrapped live ECS system functions while preserving strict entity ownership verification and refreshing proofs when a system target changes. Added a bounded structural SPIR-V contract matcher for the volumetric fog Populate compute shader so Kiln's fog patch works cleanly across all quality presets without falling back on transparent/mixed-material avatars.
- **Codebase and package cleanup:** Retired legacy non-native overlay shaders (`avatar.vert.spv` and `avatar.frag.spv`; package now ships 47 retained SPIR-V shaders), removed obsolete trace/overlay paths, and relaxed non-safety startup gates while keeping exact binary and ownership checks intact.

## New and fixed in 0.6.4.2

Updated native player, preview, equipment/tool-slot publisher and local voice addresses plus ECS type indices for Enshrouded Steam build **27234833** (Hotfix #8). Extended Kiln (`kiln-ui.dll`) Win32 input-import chaining to cover `SetCursor` and remaining core menu input imports so F8 attaches cleanly alongside **Kiln 0.2.0-dev.32.33**. Narrowed pose buffer-epoch invalidation to storage buffers only so unrelated UI or non-storage buffer churn no longer triggers brief native-character fallback flashes.

## Fixed in 0.6.4.1

Replaced the static Vulkan device-extension allowlist with a dynamic unhooked `vkCmd*` resolution guard so non-recording vendor extensions such as AMD Anti-Lag (`VK_AMD_anti_lag`) no longer leave avatars stuck on "Preparing model...".

## New in 0.6.4

Updated the native player, preview, equipment and local voice addresses and the ambient probe shader pin for Steam build 27093864.

## New in 0.6.3

Updated for Steam build 27063612 (including point-light/EVSM shadow and floating-point motion target changes). Relaxed EnshroudedVRM's `kiln-ui.dll` hash check so Kiln updates no longer require a new EnshroudedVRM binary.

For world avatars with both opaque or cutout and alpha-blended materials, the mod reads the fog volume’s valid dimensions from the game.

## New in 0.6.2

- Finite continuous material values outside supported ranges are clamped during import. F8 and debug reports show the material, property, original value and corrected value; the source VRM is unchanged. Structural, reference, type, shape, mode and nonfinite errors still reject import.
- VRM material catalog corrections and loading history help diagnose models that fail to appear. F8 reports include bounded runtime and game log tails for private support.
- The input bootstrap supports early chaining from the reviewed Kiln 0.2.0-dev.31.15 input provider using the documented root alias. Other provider versions are not covered by that review.

## Fixed in 0.6.1

- The optional input loader can start after a game update, independently of the game version, Steam build ID and executable hash.
- Some VRM 0.x exporters attach ribbon physics to invisible helper bones. The importer recovers the motion when it finds a single matching chain that drives the visible ribbon.

## New in 0.6.0

- New avatars use MToon in the world and at the title. MToon + Outline uses black edges by default and offers the model colour per material.
- Saved Auto profiles carry over. Enhanced appears as Extended Fast Gloss, Matte as Extended Fast Matte, and Fast as Minimal. Existing material overrides carry over with their model.
- Forget all models clears the F8 dropdown. Browse adds a model back. Loaded avatars, saved appearance settings and player assignments are preserved.
- Each player's replacement can recover independently. The renderer reuses resources and enables the early pose decoder by default. Low-light shadow and highlight appearance can still vary by model.
- F8 reports identify the running package and runtime. The menu has presentation and fallback fixes for different display configurations.

## Install and play

1. Use **EnshroudedVRM-0.7.0.zip**.
2. Close Enshrouded. In Steam, choose **Manage > Browse local files** and find **enshrouded.exe**.
3. Back up personal VRMs and %LOCALAPPDATA%\EnshroudedVRM\State. When updating a manual 0.5.0, 0.6.0, 0.6.1, 0.6.2, 0.6.3, 0.6.4, 0.6.4.1, 0.6.4.2, 0.6.5 or 0.6.5.1 install, overwrite all package files together. The game saves and shader caches can stay in place. If returning to 0.5.0 later, restore your matching settings backup before launch. The older runtime can overwrite profiles saved by 0.6.x or 0.7.0.

4. **If you use Kiln**, follow **Optional early chain loading with Kiln** below. Keep Kiln’s **dinput8.dll** in place, use **EnshroudedVRM.dll** and **dinput8-chain.ini**, then continue at step 5. **For standalone installation**, first check which mod owns dinput8.dll. If another mod already owns **dinput8.dll**, preserve that file as **dinput8.chainload.dll** in the same game folder before installing the mod. Do not overwrite an existing chainload file or rename an unidentified DLL. Replace an older EnshroudedVRM dinput8.dll directly; do not chain it. Then extract the complete ZIP and copy the new **dinput8.dll** and the entire **EnshroudedVRM** folder beside **enshrouded.exe**. Avoid a duplicated folder level. The Portuguese guide at the ZIP root is optional documentation.
5. Launch normally through Steam and press **F8** (or **Fn + F8** on some laptops). Choose a player, disable **No model replacement**, and use **Browse...** or the model list. The original character stays visible until the model is ready.

No launcher EXE, batch file, PowerShell startup script, Python, administrator access or separate mod loader is required. Do not use the older script launcher with this package.

    Enshrouded/
      enshrouded.exe
      dinput8.dll
      dinput8.chainload.dll  (optional: an existing input loader you preserved)
      EnshroudedVRM/
        Runtime/
        Compatibility/
        Avatars/
        release-manifest.json

For Vortex, manage Enshrouded with its game extension installed. Choose **Install From File**, select the complete ZIP, then **Enable** and **Deploy** with the game closed. Verify that dinput8.dll is beside enshrouded.exe. Keep the complete package together, including its notices. Existing EML installations using **dbghelp.dll** can remain in place; the VRM runtime starts through its own input bootstrap in this release. Earlier Vortex, EML and desktop/laptop multiplayer checks used the 0.5.0 implementation; the exact scope of those checks is recorded in the project's earlier release evidence.

The optional **dinput8.chainload.dll** starts once after Windows initializes the startup DLLs. Windows handles input until the companion is ready and supplies any missing input exports. Each companion can impose its own compatibility requirements. See **%LOCALAPPDATA%\EnshroudedVRM\State\Logs\input-bootstrap-*.log** for the chain result.

## Optional early chain loading with Kiln

For early loading with Kiln, keep Kiln's own dinput8.dll. Extract this complete package into a separate folder first. Copy its entire EnshroudedVRM folder beside enshrouded.exe, and copy this package's dinput8.dll there under the name EnshroudedVRM.dll. Do not overwrite Kiln's dinput8.dll or an existing unidentified DLL.

Add EnshroudedVRM.dll to the existing dinput8-chain.ini under [Chain], preserving all other entries. If it has no [Chain] section, append:

    [Chain]
    EnshroudedVRM.dll

Keep the alias beside enshrouded.exe. Automatic placement under kiln/chain/ and late loading after Vulkan starts are outside the reviewed setup. VRM recognizes the loaded provider at kiln/services/kiln-ui.dll across file updates. Its raw-input and cursor functions stay in the call chain. Kiln itself must support your game build. The loaded root alias is validated against the expected VRM bootstrap hash, including the retained file locks. An unused on-disk alias does not override direct loading. The alias initializes VRM and reports chain_not_owner; Kiln retains ownership of other chained DLLs. Do not list the runtime DLL itself or both copies of this bootstrap. The regular installation instructions above continue to apply when EnshroudedVRM owns dinput8.dll directly.

## Player models and appearance

**F8 > Avatar > Player** selects whose model the controls edit. **No model replacement** keeps that player native while remembering the selected VRM. Anonymous Player N labels may change between sessions; the remembered choice follows the account. Remote assignments affect world characters only. Your inventory/title previews remain local; survivor previews stay native when their ownership is resolved.

The mod only changes what **your client** renders. It does not send model files or assignments to other clients. Other players must configure their own installation to see their preferred replacements. Native armor is not fitted to VRMs automatically.

Identical model files share appearance settings by content. You can override individual materials or restore inheritance in F8. Forget all models clears only the dropdown. Browse adds a model back. Optional resources may take a moment to load.

The optional bundled sample avatar, assembled by Lightnill using VRoid Studio defaults, is included unchanged and is not selected automatically. Its embedded permissions apply separately from the mod's MIT code license; see Avatars/README.txt in the player ZIP.

## Voice to viseme

Enable Voice to viseme in F8. **Game voice** uses your local outgoing game-voice audio and requires a voice-enabled session; Single Player may not activate it. **Local microphone** works offline, follows Windows default input or a selected device, and is independent of the game's mute/push-to-talk. Strength, sensitivity and smoothing are adjustable; no manual vowel calibration is required.

Your voice animates **You**, regardless of the selected player. Use **Lip-sync for other players** for incoming proximity voice. Processing is local; the mod does not record/upload audio or transmit additional viseme data. The game's own voice networking is unchanged.

## Settings and updating

Settings and bounded local logs live in **%LOCALAPPDATA%\EnshroudedVRM\State**. Replace all package files together; do not mix Runtime, shaders, Compatibility or manifests from different releases. Leave a moment after edits for background saving. Preserve models and back up settings before downgrading.

Private per-account choices live in **player-model-assignments.json**, using installation-specific keyed tokens and local paths rather than raw account IDs. Keep player-model-assignments.json private. F8 reports include runtime and game logs for private support. If saving fails, the menu warns and session choices can still work without persistence.

For a first import from an old script installation, only avatar-settings.json and mod-settings.json from the old State folder are imported via the game-local EnshroudedVRM/State directory. Existing user-folder settings win. The old launcher settings.json is not imported.

## Report a problem

Use **F8 > Create debug report**, then **Open reports folder**. The ZIP is saved under **%LOCALAPPDATA%\EnshroudedVRM\State\Reports**. The ZIP includes avatar-loading.log, runtime.log and enshrouded.log when available. Raw logs can contain personal paths, player names or server details. Review the ZIP and share it privately. report.json identifies missing logs or truncated tails. Each raw log is limited to its latest 16 MiB.

Reports include recent timing/fallback counters, selected settings, hardware/model statistics, observed terrain/building/depth/fog context and current **Enshrouded map coordinates** when a fresh qualified local-world sample exists. No real-world location, save files or actual voxel blocks are collected. Missing fields are marked unavailable; a partial report can still help. Reports record the selected voice source at capture time, not complete voice-source history.

Screenshots are off for each new report. If enabled, inspect the exact game-image preview and choose **Include this screenshot** or **Save without screenshot**. Visible names/chat remain visible in an included image. Review the ZIP before sharing it manually; nothing is sent automatically.

## Limits and compatibility

Low-light shading, highlights, reflections and transparency vary with the model and scene. Large models can exhaust available memory. The mod checks the game executable and package hashes at startup. The loader supports the standard C:\Windows system location. See KNOWN-ISSUES.txt for details.

## Remove / developer information

Close the game and remove only this package's dinput8.dll and mod files, preserving personal VRMs. If you preserved another loader as dinput8.chainload.dll, restore its original dinput8.dll name only after this package's input DLL is removed and the destination is free. When using Vortex, disable/purge this package before restoring the previous loader. User-folder settings remain. The mod does not replace the game's executable/data files.

For release changes and licence details, see RELEASE-NOTES.md and THIRD_PARTY_NOTICES.md. This unofficial mod is independent of Keen Games.

For the Windows source build, see [BUILDING.md](BUILDING.md).

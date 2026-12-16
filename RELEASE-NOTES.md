# EnshroudedVRM 0.7.0

## Downgrading from 0.7.0 to 0.6.5.1

Turn off Lip-sync for other players and let the mod save before downgrading
to 0.6.5.1. Alternatively, close the game and remove the "remoteVoiceEnabled"
entry from %LOCALAPPDATA%\EnshroudedVRM\State\mod-settings.json.
The mod omits this key when remote lip-sync is off.
If the key is present, 0.6.5.1 falls back to defaults and refuses to save settings.

Avatar replacement supports Enshrouded for Windows x64 on Steam build 27410447.

## New in 0.7.0

In F8, assign a VRM to a player, then enable **Lip-sync for other players** (off by default). When that player's VRM is active, its mouth follows the proximity voice you hear in multiplayer. The mod processes audio the game already receives on your PC. It adds no network traffic and saves no audio. Your own **Voice to viseme** switch works independently. Both features share mouth strength, sensitivity and smoothing.

## New in 0.6.5.1

Restores avatar replacement for Steam build 27410447 by updating the game addresses and compatibility data. The shaders, input loader and local voice library are unchanged from 0.6.5.

## New in 0.6.5

- **Render-thread CPU optimizations:** Narrowed per-submission owner revalidation to live guarded rows, replaced linear Vulkan descriptor-pool and handle lookups with indexed/reverse-mapped tracking, flattened descriptor-set layout declarations, and retired descriptor sets by pool. Measured on desktop Ultra Performance (Steam build 27234833): roughly +15 FPS (+29%) with MToon replacement active and +11 FPS with replacement off versus 0.6.4.2.
- **Kiln 0.2.0-dev.32.37+ / 32.38+ compatibility:** Accepts wrapped live ECS system functions while preserving strict entity ownership verification and refreshing proofs when a system target changes. Added a bounded structural SPIR-V contract matcher for the volumetric fog Populate compute shader so Kiln's fog patch works cleanly across all quality presets without falling back on transparent/mixed-material avatars.
- **Codebase and package cleanup:** Retired legacy non-native overlay shaders (`avatar.vert.spv` and `avatar.frag.spv`; package now ships 47 retained SPIR-V shaders), removed obsolete trace/overlay paths, and relaxed non-safety startup gates while keeping exact binary and ownership checks intact.

## New in 0.6.4.2

- Updated native player, preview, equipment/tool-slot publisher and local voice addresses plus ECS type indices for Enshrouded Steam build 27234833 (Hotfix #8).
- Extended Kiln (`kiln-ui.dll`) Win32 input-import chaining to cover `SetCursor` and remaining core menu input imports for Kiln 0.2.0-dev.32.33, and narrowed pose buffer-epoch invalidation to storage buffers only.

## Fixed in 0.6.4.1

- Replaced the static Vulkan device-extension allowlist with a dynamic guard on unhooked `vkCmd*` procedure resolution. Non-recording vendor extensions such as AMD Anti-Lag (`VK_AMD_anti_lag`) no longer disable the native avatar backend or leave model loading stuck at "Preparing model...".

## New in 0.6.4

- Updated the game addresses used for avatar replacement, previews, equipment and local voice on Steam build 27093864.
- Updated the signature for the game shader that schedules ambient probe updates.

## New in 0.6.3

- Updated the player, preview and rendering data for this build.
- Avatar motion vectors retain the previous game build’s range of −1 to +1 on the new floating-point render target.
- World rendering for mixed opaque, cutout and alpha-blended materials now copies fog lighting from the volume region the game has written. When that region ends inside the image, the copy repeats the nearest valid voxel at the edge.
- The input provider at kiln/services/kiln-ui.dll can update without a new VRM binary. See the Kiln instructions in README.md.

## New in 0.6.2

- Finite continuous material values outside supported ranges are clamped during import. Original VRM files and fingerprints are preserved.
- F8 shows a persistent correction summary with expandable material/property details. Debug reports retain up to 32 details and the total correction count even after log history rolls over.
- Invalid structure, references, value types, array shapes, discrete modes, and nonfinite values remain import errors. A repaired value does not establish that the rest of a model is valid.
- Corrected VRM material catalog entries and added loading history plus bounded runtime/game log tails to F8 reports.
- Added early bootstrap chaining for the reviewed Kiln 0.2.0-dev.31.15 input provider through a root EnshroudedVRM.dll alias. See README.md for exact installation and limits.

## Fixed in 0.6.1

- The optional dinput8.chainload.dll starts once after DLL initialization, independently of the game version, Steam build ID or executable hash. Windows supplies input until the companion is ready.
- For VRM 0.x ribbons authored on invisible helper bones, the importer recovers the motion when a single matching sibling chain drives the visible mesh. Ambiguous matches keep their authored setup.

## Included from 0.6.0

- New avatars use MToon in the world and at the title. MToon + Outline uses black edges by default and offers the model colour per material.
- Saved Auto profiles carry over. Enhanced appears as Extended Fast Gloss, Matte as Extended Fast Matte, and Fast as Minimal. Existing material overrides carry over with their model.
- Forget all models clears the F8 dropdown. Browse adds a model back. Loaded avatars, saved appearance settings and player assignments are preserved.
- Each player's replacement can recover independently. The renderer reuses resources and enables the early pose decoder by default. Low-light shadow and highlight appearance can still vary by model.
- F8 reports identify the running package and runtime. The menu has presentation and fallback fixes for different display configurations.

## Upgrading from 0.5.0, 0.6.0, 0.6.1, 0.6.2, 0.6.3, 0.6.4, 0.6.4.1, 0.6.4.2, 0.6.5 or 0.6.5.1

1. Close the game. Back up personal VRMs and %LOCALAPPDATA%\EnshroudedVRM\State, including player-model-assignments.json. Keep that backup if you might roll back. After 0.6.x writes avatar settings, restore the 0.5.0 backup before starting 0.5.0 again. The older version cannot read the new format and can overwrite your profiles.
2. With Kiln, use the EnshroudedVRM.dll and dinput8-chain.ini instructions in README.md and continue at step 3. For a manual standalone install, extract the whole player ZIP beside enshrouded.exe and overwrite the package files. Keep personal models and any existing dinput8.chainload.dll. Replace the supplied dinput8.dll as part of this update. For Vortex, switch the enabled package to 0.7.0 and deploy with the game closed.
3. Start through Steam and open F8. A model with a saved preset retains it. A model without a saved preset uses MToon. If the mod fails to load, first check the game build and re-extract the complete ZIP. Leave saves, settings and shader caches in place.

For voice options, installation and debug reports see README.md and MOD-SETTINGS.txt. The sample avatar and third-party components retain their original licences.

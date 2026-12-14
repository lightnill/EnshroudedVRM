# MToon material reference provenance

The optional MToon implementation is developed independently from the official interoperability contracts and the MIT-licensed UniVRM/MToon reference. The downloaded third-party VRM2Enshrouded executable, its embedded shaders and its GPL implementation are not implementation/build inputs.

## Pinned primary references

- VRM specification: `vrm-c/vrm-specification` revision `94e82dd346fa6cf0337c4421728640e5252dd38e`, `specification/VRMC_materials_mtoon-1.0/README.md` and `schema/VRMC_materials_mtoon.schema.json`.
- UniVRM: `vrm-c/UniVRM` revision `efd20f62f1bf0ac3fcc34de1e497324c5197d146`, `Packages/VRM/MToon/Shaders/MToon.shader`, `MToonCore.cginc`, and `Packages/VRM10/MToon10/Shaders/vrmc_materials_mtoon.shader`.
- UniVRM's pinned `LICENSE.txt` is MIT, copyright 2020 VRM Consortium and 2018 Masataka SUMI for MToon. Its notice is retained in THIRD_PARTY_NOTICES.md.

The specification repository's pinned root tree has no LICENSE file. It is consulted for factual field/default/interoperability requirements; implementation text and sample assets from that repository are not copied into this project.

Reference fingerprints:

| Reference | SHA-256 |
| --- | --- |
| VRM1 prose | ac2b6060587b2cd5ddabb26bd7a07e04992a73d0bcbae5e6acb4cdc94da3f70b |
| VRM1 schema | 39e69f102c7ae3bdaa35ff8f2bcbc022a5a4c052fe97009198566105c667e941 |
| MToon0 shader properties | 4b61ffcd3e0b42e504457e5084dd13b378e683639f93c74f1de425d43bfe2c5f |
| MToon0 core reference | b623d50bdfd64d808ba789d528b9d8ce7b8f55633af073962b50fd0a05f43fd9 |
| MToon1 shader properties | 0406c5e6bbb8bdd24b53eac23a59a9fe582617ad00f73e95eb2617b09a0f1a1f |
| UniVRM MIT notice | 5cb01ebb60a7fa1885278a23e7f147f611b44686f772dd78835375365531cfb9 |

## Default and coordinate policies

The pinned VRM1 prose states a black omitted `shadeColorFactor`, whereas the schema and UniVRM shader properties specify white. The implementation follows the schema/reference shader's white default. Explicitly authored black remains black, with a separate authored-presence flag. VRM0 retains its own .97/.81/.86 shade default and legacy lighting defaults; it is not assigned VRM1 defaults.

VRM1 matcap colour follows the schema's white factor. The pinned Unity shader's black property default is documented upstream as a historical compatibility workaround. An absent texture remains absent and contributes no matcap; the factor alone does not invent one.

Legacy MToon textures use the source MainTex transform except the view-dependent sphere/matcap texture. Their stored Unity UV transform is conjugated to glTF UV coordinates consistently with the existing importer. Animation controls remain source-version values for later shader evaluation. VRM1 texture coordinates and KHR_texture_transform metadata are retained independently per binding.

The separate immutable MToon record preserves render mode, culling, cutoff, depth policy, queue controls, outline settings, maps and lighting parameters. It is source metadata, not a GPU ABI or a claim that all features render. Existing surface material ABI/preset selection is unchanged by data preservation alone.

Referenced MToon-only images are decoded under the same caller-supplied image limits, instead of becoming white placeholders. This can increase retained CPU pixels for authored texture sets; optional GPU upload/readiness remains the renderer's responsibility.

## Initial fixture evidence

The new importer fixtures were observed failing on the original baseline for missing metadata, unused-image placeholders and unvalidated MToon-only properties. The implemented data path passed 19 tests. A separate run passed 15 existing enhanced-surface/material/native-policy tests, including the existing material fixture's 84 checks. These CPU results do not establish GPU or in-game rendering correctness.

## GPU material sampling

The new independent uniform ABI is 752 bytes and versioned separately from the existing surface/material blocks. CPU packing fixtures and a real system-Vulkan compute probe check its layout, colour versus data views, alpha, texture transforms, mask channels, missing-map defaults and tangent normal conversion. Shader validation and these controlled pixels do not establish native scene/game support.

The pinned legacy UniVRM importer loads all MToon0 maps except the normal map as sRGB, including legacy red-channel masks. MToon1 colour maps are sRGB while animation (B), outline width (G) and shift (R) are linear data. Legacy MainTex static transform precedes animation; Unity scroll/rotation is conjugated to glTF's V-down UVs, and legacy outline-width sampling remains static. MToon1 follows its normative column-major animation pseudocode and KHR rotation direction: rotate, scroll, then per-map static transform. The specification's displayed homogeneous rotation matrix is inconsistent with that pseudocode; the implementation explicitly follows the latter. Matcaps and animation masks themselves do not animate.

Additional MIT UniVRM references at the same pinned revision:

- `mtoon0-texture-importer.cs.txt`: `cda806445e4fd24055fe14cc3f53037fbf59cbe586df2e15a13de78242d334f2`
- `mtoon1-texture-importer.cs.txt`: `a50165a0279f7fbe82bdaddc0bc60877b3f941558b4f9d86e1eaa3faf852633d`
- `mtoon1-geometry_uv.hlsl.txt`: `4f9d3d49569c59003ca103492dc5258675f37b94ce8d547a1c20578e29838a9c`
- `mtoon1-geometry_normal.hlsl.txt`: `bd4aa0aa4c834b856da00270883dfbaf9663de653afaef4a4bbe37409dc0b2d8`
- `mtoon1-geometry_vertex.hlsl.txt`: `3b43ec79f8f6dd65c66fa76490a5f1224c5c25e8f5b738e5d45c4f4d80f975ab`
- `mtoon1-lighting_mtoon.hlsl.txt`: `9450a91f375b30fde1e0a7e85d133fefb3eca5e80c72bfe9f4bb2370bfd45ba9`
- `mtoon1-lighting_unity.hlsl.txt`: `a2bd5a2ad4fa9075744c0907e3442394eab3443eb2be14c7ee32c134e30b28ab`
- `mtoon1-forward_fragment.hlsl.txt`: `4cf8be42cf99077b305329dc23a9e6cb2b589aeb4b01fee29b4e301da26c269d`

## Controlled reference lighting and transparency

Reference shading produces linear radiance from explicit direct colour/direction, shadow attenuation, directional GI and equalized GI. These inputs are controlled fixture values, not inferred game offsets. GPU comparisons cover source-version boundary sweeps, shifts/grades, shadows, GI, HDR, rim/matcap/emission and additional lights. The legacy source clamps base lighting to lit albedo before rim/matcap/emission; VRM1 preserves HDR. The legacy colour-attenuation epsilon floor is retained. At exactly VRM1 toony=1 the source equation has a zero denominator; this implementation defines a finite inclusive hard step.

A separate real Vulkan raster fixture verifies alpha-cutout holes, cutoff equality, source-alpha compositing, enabled/disabled transparent depth writes and queue-sensitive overlap pixels. It uses conventional fixture depth, no game, and single-sample targets. It does not establish native OIT/exposure/fog ordering, reversed-depth integration or multisample alpha-to-coverage. Queue groups are opaque, masked, depth-writing transparent and ordinary transparent. VRM1 offsets affect only blended groups; legacy explicit queue and blend factors are preserved.

Additional pinned MIT implementation references:

- `mtoon0-utils-setter.cs.txt`: `566bba37fe8e82b84742de4f88c03f2bb6b964069fec7c081ee56f6bad68c673`
- `mtoon0-Utils.cs.txt`: `4956990299b13b74d90963454fad952cd6760a4d655afb87294bae71197f31a0`
- `mtoon0-UtilsGetter.cs.txt`: `a4440e6ad998bd17510aa21f7c1d99d4d848e817381aaf3a061069ab2ebfc1b3`
- `mtoon0-material-Import.cs.txt`: `074775ca13b74878e8e00fd12d7d345cd41a99909a1bf0f6de44cb8b239109cd`
- `mtoon0-material-Export.cs.txt`: `54fab53d08b6e6215c96bdeaa0f923a227a07e19fde3547af3f151bc6e638a79`
- `mtoon0-sm3.cginc.txt`: `0d47ac2da15972e342c53e80e657eaad6c7385021b4495cd08dd6045eeaac62a`
- `mtoon1-utility.hlsl.txt`: `070753473782e249bcad0323774beb8ac92cca1350c3f664b45478080af0b516`
- `mtoon1-define.hlsl.txt`: `74fa14d9da3034cdf5ce28248dbbadecb8e179bbea51c64f04ff5e000d35fa32`

## Controlled authored outlines

The outline shader consumes each frame's already deformed positions and normals. VRM1 world widths are meters; screen widths are constant fractions of viewport height, as the specification states. This intentionally uses clip-W scaling rather than the pinned Unity strict-mode implementation's distance-dependent multiplier. Legacy world expansion retains the object-normal scale term, centimeter width multiplier and separate screen maximum-distance rule. Legacy width sampling stays static; VRM1 width sampling follows its animated green mask.

Independent compute values exercise distance/resolution, masks, mirrored normals and distinct current/previous positions/normals. A real closed-mesh raster fixture checks front culling, mirrored winding, mixed selected/plain materials, alpha holes/blending, foreground occlusion and both conventional/reversed fixture depth. Reference colour comparisons check version-specific outline lighting mix and authored black. These fixtures supply deformed geometry explicitly; they do not establish the native skin/morph/history bridge, game TAA behavior, shadow admission, or game fog.

Legacy `_OutlineCullMode` is retained and validated as authored CPU pipeline state; it does not enlarge the material uniform. VRM1 always uses front culling. An outline-free or unready selection returns an empty plan without plan capacity allocation. No native outline renderer is enabled by these reference stages.

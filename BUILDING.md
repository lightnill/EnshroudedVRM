# Build EnshroudedVRM 0.7.0 on Windows x64

This source export targets Enshrouded Steam build **27410447**. It includes the C and C++ sources for the Vulkan runtime and input loader, the HLSL sources for all 47 shaders, and the third-party code used by the runtime. The release reuses the input loader and licensed voice library supplied in the player ZIP.

The author directs, tests and verifies development with extensive AI coding assistance. See [the project README](README.md) for the development disclosure.

## Toolchain

Use an x64 Native Tools environment for Visual Studio 2022 with MSVC v143 **14.44.35207** (compiler **19.44.35230.0**) and the Windows SDK **10.0.28000.0**. The runtime uses the static CRT. Add your Vulkan-Headers include directory to the compiler's include path. It must contain both `vulkan/vulkan.h` and `vulkan/vk_layer.h`. Put a DXC executable with SPIR-V support on your PATH.

| Release input | SHA-256 |
| --- | --- |
| `vulkan_core.h` | `4b685532492d1cec371141e1da0018fcddf84916dc2bee8c5254bfb98509f1d5` |
| `vk_layer.h` | `5ad88b2b4108855d6c53d81da654a5663953e2102fb1f6e3ba47b2d7f8c95ade` |
| `dxc.exe` | `aa7965b3763d9c710baaa5a28cedcc633449962a75d1391d161a85304a41b3e2` |
| `EnshroudedVRM-0.7.0.zip` | `3f2db0da0d83a27367f6253732ecefa10229aac559883648d58f7ac30d4a3b83` |

## Runtime

Start at the source root in the x64 Native Tools Command Prompt. Use a fresh `build` directory. Each command must succeed before continuing. The three compiler response files list the runtime translation units, Dear ImGui backend and MinHook sources with their respective compiler options.

```bat
mkdir build\obj
cl.exe /d1trimfile:"%CD%"\ @build-inputs\runtime.rsp
cl.exe /d1trimfile:"%CD%"\ @build-inputs\ui.rsp
cl.exe /d1trimfile:"%CD%"\ @build-inputs\hooks.rsp
rc.exe /nologo /fobuild\runtime.res portable\runtime.rc
link.exe @build-inputs\link.rsp
```

The linker writes `build\enshrouded_vrm_runtime.dll`. For the release's retained components, take `dinput8.dll` from the root of the verified player ZIP and `OVRLipSync.dll` from `EnshroudedVRM\Runtime\` inside it. Their SHA-256 values are `d3364faff981f7c781315e556dff8d3c2f973239132b66a6c2a2ce03b517e934` and `f20e7bcb50f1591e1c4fdf5fb16ceda876ec599c1731fd857779b977b4e585b7`. The voice library has its own distribution terms. [SDK provenance](vendor/oculus-lipsync/PROVENANCE.json)

## Shaders

From PowerShell at the source root, compile each variant with its recorded entry point, target environment and definitions. Each output name corresponds to a member under `EnshroudedVRM/Runtime/shaders/` in the player ZIP.

```powershell
New-Item -ItemType Directory -Force -Path build/shaders | Out-Null
$variants = Get-Content -Raw -LiteralPath build-inputs/shaders.json | ConvertFrom-Json
foreach ($variant in $variants) {
    $options = @($variant.options)
    $output = Join-Path 'build/shaders' $variant.output
    & dxc.exe @options $variant.source -Fo $output
    if ($LASTEXITCODE) { throw "DXC failed for $($variant.output)" }
}
```

For the distributed shader hashes, compare the outputs with `acceptedShaderModules` in the player ZIP's `EnshroudedVRM/BUILD-INFO.json`. Use the complete player ZIP for a supported game installation. [Player instructions](README.md) · [Third-party notices](THIRD_PARTY_NOTICES.md)

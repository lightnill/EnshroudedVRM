# Build EnshroudedVRM 0.6.3 on Windows x64

This branch contains the production C++ and HLSL for the input loader, the Vulkan avatar renderer, its F8 menu and its shaders. The third-party licenses are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Inputs

- Visual Studio 2022 with x64 MSVC v143 toolset 14.44.35207 (compiler 19.44.35230.0) and Windows SDK 10.0.28000.0.
- Python 3.11 or newer and PowerShell 7.
- The Vulkan-Headers include directory and a DXC build with SPIR-V support. The release used a `vulkan_core.h` with SHA-256 `4b685532492d1cec371141e1da0018fcddf84916dc2bee8c5254bfb98509f1d5` and a `dxc.exe` with SHA-256 `aa7965b3763d9c710baaa5a28cedcc633449962a75d1391d161a85304a41b3e2`.
- The exact `EnshroudedVRM-0.6.3.zip` player archive, SHA-256 `20916ad95736f5f4ca963b213fb3cce804dc15e1e6c929a69aa2cdd0f65e2122`. The build verifies the archive and copies its retained 0.6.2 input loader (`dinput8.dll`) and licensed `OVRLipSync.dll`. See [the SDK provenance](vendor/oculus-lipsync/PROVENANCE.json) for the voice library and its terms.

## Build

Run from a checkout on Windows. Substitute the local paths to the ZIP, headers and compiler. Set `EVRM_PYTHON` if your preferred Python executable is outside your PATH.

```powershell
.\build.ps1 -ReleaseZip 'D:\Downloads\EnshroudedVRM-0.6.3.zip' -VulkanIncludeDirectory 'D:\Vulkan-Headers\include' -ShaderCompiler 'D:\DXC\bin\x64\dxc.exe' -OutputDirectory '.\build'
```

The script builds the 0.6.3 runtime and all 49 SPIR-V shaders from source. Find the runtime at `build\enshrouded_vrm_runtime.dll`, the shaders in `build\shaders`, and the copied libraries at `build\bootstrap\dinput8.dll` and `build\OVRLipSync.dll`. Use the player ZIP for installation.

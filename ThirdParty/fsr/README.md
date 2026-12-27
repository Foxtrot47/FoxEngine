# AMD FidelityFX SDK 2.4.0: FSR upscaling and frame generation

- Source: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK, tag `v2.4.0`, `Kits/FidelityFX`.
- `api/`, `upscalers/`, `framegeneration/`: the public headers (MIT); `ffx_api.h` declares `FFX_API_ENTRY` empty outside Windows, otherwise unchanged.
- `docs/license.md`: the licence. The signed binaries may be redistributed in binary form with its notice.

- `api/internal/`, `backend/vk/`, `upscalers/fsr3/`: the source of FSR 3.1.6 and its Vulkan backend (MIT), built where
  the signed libraries do not run (Linux), or on Windows with the CMake option `FOX_FSR_SOURCE`.
- `foxengine/`: what the source needs besides: Microsoft C library functions and a header AMD's build generates.

Local patches to the source, each marked `FoxEngine` unless listed here:

- `ffx_backends.h`, `ffx_blob_decompress.h` are reduced to what the upscaler uses.
- `ffx_fsr3upscaler_shaderblobs.cpp` is missing; `Engine/src/Renderer/FSRShaders.cpp` compiles the HLSL at run time.
- `ffx_fsr3upscaler_upsample.h`, `ffx_fsr3upscaler_prepare_reactivity.h`: loop variables renamed, since Slang rejects
  two loops of one function that declare the same name.
- `ffx_fsr3upscaler.cpp`: a shader that does not compile fails the context creation, which then releases what it made.
- `ffx_fsr3upscaler.h`: a larger context where `wchar_t` has 4 bytes.
- `ffx_vk.cpp`: accepts CPU-visible device memory when there is no other (integrated GPUs).

The signed Windows libraries (`signedbin/amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll`,
`amd_fidelityfx_framegeneration_vk.dll`, 73 MB)
are not in the repository: CMake downloads them once, checks their hashes, and copies them next to each executable.
Without them FSR reports itself unavailable.

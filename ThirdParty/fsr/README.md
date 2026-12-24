# AMD FidelityFX SDK 2.4.0: FSR upscaling on Vulkan

- Source: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK, tag `v2.4.0`, `Kits/FidelityFX`.
- `api/`, `upscalers/`: the public headers (MIT); `ffx_api.h` declares `FFX_API_ENTRY` empty outside Windows, otherwise unchanged.
- `docs/license.md`: the licence. The signed binaries may be redistributed in binary form with its notice.

The signed Windows libraries (`signedbin/amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll`, 36 MB)
are not in the repository: CMake downloads them once, checks their hashes, and copies them next to each executable.
Without them FSR on Vulkan reports itself unavailable.

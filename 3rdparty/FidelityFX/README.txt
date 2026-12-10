AMD FidelityFX API headers, copied from AMD's FSR SDK 2.4.0 (MIT license):
  https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK

Only the headers live in this repo:
  api/include/ffx_api.h, ffx_api_types.h, vk/ffx_api_vk.h
  upscalers/include/ffx_upscale.h
  framegeneration/include/ffx_framegeneration.h, ffx_framegeneration_api_types.h, vk/ffx_api_framegeneration_vk.h

AMD's runtime DLLs (amd_fidelityfx_loader_vk.dll, amd_fidelityfx_upscaler_vk.dll,
amd_fidelityfx_framegeneration_vk.dll) are NOT included and are never linked:
fsr.cpp (KYTY_FSR_DIR) and frameGen.cpp (KYTY_FRAMEGEN_DIR) load
amd_fidelityfx_loader_vk.dll at run time from the folder pointed to by the
environment variable (both switches can point at the same `fsr` folder).

AMD FidelityFX SDK 1.1.4 (3rdparty/FidelityFX-1.1.4 and amd_fidelityfx_vk.dll)
is no longer used or needed.

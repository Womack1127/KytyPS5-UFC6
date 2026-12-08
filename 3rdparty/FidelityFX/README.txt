AMD FidelityFX API headers, unmodified, from the AMD FSR SDK 2.4.0 (Advanced Micro Devices, Inc.):

  api/include/ffx_api.h
  api/include/ffx_api_types.h
  api/include/vk/ffx_api_vk.h
  upscalers/include/ffx_upscale.h

license.md is the SDK's Kits/FidelityFX/docs/license.md, copied unmodified. It lists these four
headers among the files under the MIT licence printed at its end (the AMD binary licence at its top
covers the SDK's other files). The headers also carry the MIT notice themselves.

They are used by src/graphics/host_gpu/renderer/fsr.cpp (PORTHEON, 2026-11-14), which calls AMD's
FSR runtime DLLs (amd_fidelityfx_loader_vk.dll, amd_fidelityfx_upscaler_vk.dll) at run time when
KYTY_FSR_DIR names their folder. The DLLs are not part of this source tree.

Source: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0

# AMD FSR API: what the mod uses

Read from GPUOpen-LibrariesAndSDKs/FidelityFX-SDK at commit 7539ae8 (FSR SDK 2.4.0). Paths are under `Kits/FidelityFX/`. Headers: `upscalers/include/ffx_upscale.h`, `api/include/ffx_api.h`, `ffx_api_types.h`, `dx12/ffx_api_dx12.h`, `ffx_api_loader.h`.

## DLLs

- Ship `signedbin/amd_fidelityfx_loader_dx12.dll` and `signedbin/amd_fidelityfx_upscaler_dx12.dll` unmodified. The upscaler DLL holds the FSR 4, FSR 3 and FSR 2 providers.
- Load the loader with `LoadLibrary`, then `ffxLoadFunctions(ffxFunctions*, HMODULE)` from `ffx_api_loader.h`. It finds the effect DLL next to the exe, or next to the loader DLL.
- The DLLs and the API headers are listed under the MIT terms in `docs/license.md`. Ship the license text with the mod.

## Context

- The create desc chain is `ffxCreateContextDescUpscale` -> `ffxCreateContextDescUpscaleVersion` (`version = FFX_UPSCALER_VERSION`, required since SDK 2.1) -> `ffxCreateBackendDX12Desc { ID3D12Device* }`.
- Call `ffxCreateContext(&ctx /* NULL first */, &desc.header, nullptr)`.
- `ffxCreateContextDescUpscale`: `flags`, `maxRenderSize`, `maxUpscaleSize`, `fpMessage`.
- Flags (`FfxApiCreateContextUpscaleFlags`):
  - `HIGH_DYNAMIC_RANGE`
  - `DISPLAY_RESOLUTION_MOTION_VECTORS`
  - `MOTION_VECTORS_JITTER_CANCELLATION`
  - `DEPTH_INVERTED`
  - `DEPTH_INFINITE`
  - `AUTO_EXPOSURE`
  - `DYNAMIC_RESOLUTION`
  - `DEBUG_CHECKING`
  - `NON_LINEAR_COLORSPACE`
  - `DEBUG_VISUALIZATION`
- Quality modes and their scale: NATIVEAA 1.0, QUALITY 1.5, BALANCED 1.7, PERFORMANCE 2.0, ULTRA_PERFORMANCE 3.0.

## Dispatch (`ffxDispatchDescUpscale`)

- Fields:
  - `commandList` (an `ID3D12GraphicsCommandList*`).
  - Resources: `color`, `depth`, `motionVectors`, `exposure`, `reactive`, `transparencyAndComposition`, `output`.
  - `jitterOffset` (pixels: the value actually applied).
  - `motionVectorScale`.
  - `renderSize`, `upscaleSize`.
  - `enableSharpening`, `sharpness` (0..1).
  - `frameTimeDelta` (ms).
  - `preExposure` (> 0).
  - `reset` (on camera cuts).
  - `cameraNear`, `cameraFar`, `cameraFovAngleVertical` (radians), `viewSpaceToMetersFactor`.
  - `flags`.
- Motion vectors go from the current pixel to the same pixel in the previous frame. Pixel motion = mv * `motionVectorScale`: use (renderW, renderH) for UV vectors and (1, 1) for pixel vectors. They must not contain jitter unless `JITTER_CANCELLATION` is set.
- Inputs go in `NON_PIXEL_SHADER_RESOURCE`; the output must be a UAV. `ffxApiGetResourceDX12(res, state)` builds an `FfxApiResource`.
- Exposure can be left out when `AUTO_EXPOSURE` is set. The reactive and T&C masks are optional, and FSR 4 does not need them.

## Jitter and mip bias

- `ffxQueryDescUpscaleGetJitterPhaseCount` returns the phase count (Halton 2,3): 18 for Quality, 23 Balanced, 32 Performance, 72 Ultra Performance.
- `ffxQueryDescUpscaleGetJitterOffset` returns the offset for a phase index. With a NULL context, chain `ffxCreateBackendDX12Desc`.
- Texture mip bias = log2(render / display) - 1.0.

## Versions

- `ffxQuery(NULL, ffxQueryDescGetVersions{createDescType = UPSCALE, device})` lists the ids and names. Call it twice: once for the count, then for the arrays.
- `ffxOverrideVersion { versionId }` chained into the create desc forces one. The same override is needed on null-context queries.
- With no override, the newest provider the card supports is used. A driver-provided version wins only when it is newer.
- FSR 4 cards: the FSR 4 doc says RX 7000 or RX 9000 and later. The 2.4.0 release notes add RX 6000; that is untested.
- The forced-FSR 3.1 setting in the ini picks the version whose name starts with 3.1.

## Not covered by the SDK

- DirectX 11 is not covered. The mod's own D3D12 device, shared textures and shared fence are its own work.

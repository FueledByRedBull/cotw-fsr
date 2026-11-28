# AMD FSR API: what the mod uses

Read from GPUOpen-LibrariesAndSDKs/FidelityFX-SDK at commit 7539ae8 (FSR SDK 2.4.0: FSR 4.1.2 and FSR 3.1.6). Paths are under `Kits/FidelityFX/`. Headers: `upscalers/include/ffx_upscale.h`, `api/include/ffx_api.h`, `ffx_api_types.h`, `dx12/ffx_api_dx12.h`, `ffx_api_loader.h`; the mod builds against the copies in `third_party/amd-fsr`.

The FSR 3.1.6 provider is open source in that repository. FSR 4.1.2 is only in the signed DLL, so what is said about it below comes from AMD's FSR 4 documentation (`docs/techniques/super-resolution-ml.md`) or from running it.

## DLLs

- Ship `signedbin/amd_fidelityfx_loader_dx12.dll` and `signedbin/amd_fidelityfx_upscaler_dx12.dll` unmodified. The upscaler DLL holds the FSR 4, FSR 3 and FSR 2 providers.
- Load the loader with `LoadLibrary`, then `ffxLoadFunctions(ffxFunctions*, module)` from `ffx_api_loader.h`. It fills in `ffxCreateContext`, `ffxDestroyContext`, `ffxConfigure`, `ffxQuery` and `ffxDispatch`. The loader finds the effect DLL next to the exe, or next to the loader DLL.
- The DLLs and the API headers are listed under the MIT terms in the SDK's `license.md`. Ship the license text with the mod.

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
- Which flags a provider acts on:
  - FSR 3.1.6 acts on `HIGH_DYNAMIC_RANGE`, `DISPLAY_RESOLUTION_MOTION_VECTORS`, `MOTION_VECTORS_JITTER_CANCELLATION`, `DEPTH_INVERTED`, `DEPTH_INFINITE`, `AUTO_EXPOSURE`, `DYNAMIC_RESOLUTION` and `DEBUG_CHECKING`. It ignores `NON_LINEAR_COLORSPACE` and `DEBUG_VISUALIZATION`. At dispatch it acts only on `FFX_UPSCALE_FLAG_DRAW_DEBUG_VIEW`, so it also ignores `FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB` and `_PQ`. Its shaders assume linear colour, and AMD's FSR 3 documentation asks for linear input.
  - FSR 4 acts on `NON_LINEAR_COLORSPACE`, which AMD's FSR 4 documentation offers for input that cannot be linear. The same documentation says the two dispatch flags `NON_LINEAR_COLOR_SRGB` and `NON_LINEAR_COLOR_PQ` (mutually exclusive) tell FSR 4 which encoding the colour has, which may improve quality beyond the create flag alone.
- What the mod passes: `DEPTH_INVERTED` always. For FSR 4 it adds `NON_LINEAR_COLORSPACE` at creation and `NON_LINEAR_COLOR_SRGB` at dispatch. For providers below FSR 4 it passes neither, since FSR 3.1.6 ignores them, and gives FSR linear colour instead (see "Dispatch"). `decisions.md` has the reasons.
- Quality modes and their scale: NATIVEAA 1.0, QUALITY 1.5, BALANCED 1.7, PERFORMANCE 2.0, ULTRA_PERFORMANCE 3.0. The ratios are only presets: FSR 3.1.6 accepts any `renderSize` up to the context's `maxRenderSize` and any `upscaleSize` up to `maxUpscaleSize`, and rejects a size beyond a maximum, which needs a new context.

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
- Inputs go in `NON_PIXEL_SHADER_RESOURCE`; the output must be a UAV. `ffxApiGetResourceDX12(res, state)` builds an `FfxApiResource`. The `state` in it is taken as the resource's real state, and the open DirectX 12 backend transitions each resource back to that state when the dispatch ends.
- Linear colour for FSR 3.1: the FSR 3.1.6 shaders assume linear light. The mod gives the colour resource the format `FFX_API_SURFACE_FORMAT_R8G8B8A8_SRGB` in its description, although the texture is `R8G8B8A8_UNORM`; AMD's backend then reads it through an sRGB view, which decodes to linear on read (this needs relaxed format casting on the card). The output is a linear `R16G16B16A16_FLOAT` texture that the mod encodes back to 8-bit sRGB with a compute pass of its own. The test's stripe pattern checks the result.
- Exposure: a 1x1 exposure texture, or `AUTO_EXPOSURE` at creation, is required (`FFX_API_QUERY_RESOURCE_INPUT_EXPOSURE` in `ffxQueryDescUpscaleGetResourceRequirements`). The mod passes a 1x1 `R32_FLOAT` texture holding 1.0, with `preExposure` 1.0, to every provider, since the colour is already exposed and tonemapped. The reactive and T&C masks are optional, and FSR 4 does not need them. See "Input checker" for what the checker says about a missing exposure.
- `ffxDispatch` records on the command list it is given and leaves the list's compute root signature, descriptor heaps and pipeline state changed. The open DirectX 12 backend sets all three and restores none (the FSR 4 path is closed and was not checked). Set them again before any further work on that list.

## Input checker

- `FFX_UPSCALE_ENABLE_DEBUG_CHECKING` at creation makes the runtime check the dispatch values and report problems through `fpMessage`, as `FFX_API_MESSAGE_TYPE_ERROR` or `FFX_API_MESSAGE_TYPE_WARNING`. FSR 3.1.6 checks at dispatch only.
- Exposure missing (no texture, no `AUTO_EXPOSURE`): FSR 3.1.6 sends the warning "exposure resource is null and auto exposure flag is unset" and the dispatch goes ahead with an exposure of 1. FSR 4.1.2 sends the same message as an error and refuses the dispatch while the checker is on. The mod passes an exposure texture, so neither message appears; the only message the test accepts is the `cameraNear` warning below.
- Other FSR 3.1.6 messages that matter here:
  - warning: `cameraNear` below 0.075 ("cameraNear value is very low"; the game's near plane is 0.01 m, so the test allows it), `cameraFar` below 0.075, `frameTimeDelta` below 1 (it is in milliseconds), `jitterOffset` outside -1..1, a zero `motionVectorScale`, `renderSize` above the context's maximum;
  - error: `preExposure` of 0, `cameraNear` equal to `cameraFar`, `cameraFovAngleVertical` of 0 or above pi, a null command list, colour, depth, motion vectors or output.
- `motionVectorScale` is compared as a signed value, so a negative scale is never flagged.

## Jitter and mip bias

- `ffxQueryDescUpscaleGetJitterPhaseCount` returns the phase count (Halton 2,3): 8 x ratio^2, truncated. That is 13 for 1.3x, 18 for Quality, 23 Balanced, 32 Performance, 72 Ultra Performance.
- `ffxQueryDescUpscaleGetJitterOffset` returns the offset for a phase index, in pixels from -0.5 to 0.5: Halton(index + 1, 2) - 0.5 for x and Halton(index + 1, 3) - 0.5 for y. With a NULL context, chain `ffxCreateBackendDX12Desc`.
- To apply a jitter to the projection, AMD's documentation converts it to NDC as (2 x jx / renderW, -2 x jy / renderH): Y is negated. The documentation says nothing about a sequence shorter than the recommended phase count.
- Texture mip bias = log2(render / display) - 1.0.

## Video memory

Two queries give the memory FSR uses. Both fill an `FfxApiEffectMemoryUsage` (`totalUsageInBytes`, `aliasableUsageInBytes`).

- `ffxQueryDescUpscaleGetGPUMemoryUsage` asks an existing context: `ffxQuery(&ctx, ...)`. It reports what that context holds.
- `ffxQueryDescUpscaleGetGPUMemoryUsageV2` sizes before a context exists: `ffxQuery(NULL, ...)` with the device, `maxRenderSize`, `maxUpscaleSize` and the create `flags` filled in. It answers for the default version; chain `ffxOverrideVersion` to ask about another.

## Versions

- `ffxQuery(NULL, ffxQueryDescGetVersions{createDescType = UPSCALE, device})` lists the ids and names. Call it twice: once with `*outputCount` zero for the count, then with arrays of that capacity for the ids and names. The ids are the values `ffxOverrideVersion` accepts.
- `ffxOverrideVersion { versionId }` chained into the create desc pins that version. The same override is needed on null-context queries.
- With no override, the newest provider the card supports is used. A driver-provided version wins only when it is newer.
- `ffxQueryGetProviderVersion` on a created context gives the id and display name of the provider that context uses, for example "4.1.2" or "3.1.6".
- FSR 4 cards: the FSR 4 doc says RX 7000 or RX 9000 and later. The 2.4.0 release notes add RX 6000; that is untested.
- The forced-FSR 3.1 setting in the ini picks the version whose name starts with 3.1.
- The mod reads this list before the first context to predict whether the provider takes linear colour (the first listed under `auto`, the pinned 3.1 under `fsr3`), then checks the prediction with `ffxQueryGetProviderVersion` on the created context. With `fsr3` a failing list is fatal; with `auto` the mod logs it and settles the colour path from the first context.

## Not covered by the SDK

- DirectX 11. AMD ships FSR 3.1 and FSR 4.1 for DirectX 12 and Vulkan only; see `docs/decisions.md` for the community D3D11 port of FSR 3.1. The mod's own D3D12 device, shared textures and shared fence are its own work.

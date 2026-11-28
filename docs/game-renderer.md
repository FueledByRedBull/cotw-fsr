# The game's renderer, as traced

Static reading of `theHunterCotW_F.exe` build 3366163 (versions.518791.txt) and `Shaders_F.shader_bundle`. Addresses belong to this build only. The sections before "Confirmed in RenderDoc captures" are from static reading; that section is what captures and play showed.

## Device and shaders

- DirectX 11 only. The exe imports `D3D11CreateDevice` from `d3d11.dll` and `CreateDXGIFactory`/`1`/`2` from `dxgi.dll`. Nothing else in the game folder loads either.
- The shader bundle (ADF v4 `ShaderLibrary`) holds 1732 DXBC shaders: 581 VS, 1022 PS, 71 CS, 14 GS, 11 HS, 33 DS. `tools/recon/bundle_extract.py` lists and extracts them.
- The shaders the mod cares about:
  - `taaresolve`, `temporalaafilter`
  - `fidelityfxsuperresolution_easu` and `fidelityfxsuperresolution_rcas` (PS and CS versions; the game uses the PS ones)
  - `compositehighprecisionvelocityfilter`
  - the `*velocity*` family

## Frame order inside PostEffects (`FUN_1401b5fe0`)

1. Motion blur velocity generate.
2. TAA (AntiAliasingPre `FUN_14011e900` -> `FUN_14011ef60`). It runs on the HDR scene, at internal resolution.
3. DOF and bloom.
4. Tonemap.
5. FXAA or SMAA (only in those AA modes).
6. Upscale `FUN_14014f710` (marker "Upscaling"), only when internal size != output size: EASU, then RCAS.
7. Copy and fade into the final target (postfx+0x548). With FSR on, the captures show no such pass: RCAS writes the back buffer itself.

The UI draws after this at display size (`gui`, `imgui`, `quickui` shaders), with its own `UIDepthBuffer`. Pass order ends: OUTLINE_EFFECT, PARTICLE_ONSCREEN, POSTEFFECTS, LAST_MAIN, POSTEFFECTS_GLOBAL, FULLSCREEN_VIDEO.

## FSR 1.0

- The graphics object is `*0x142661400`. `FUN_14013c4b0(gfx, setting)` sets the scale at gfx+0x138 and the mip bias at gfx+0x13c:

  | Setting | Scale | Mip bias |
  |---|---|---|
  | 0 | 0.77 | -0.38 |
  | 1 | 0.67 | -0.58 |
  | 2 | 0.59 | -0.79 |
  | 3 | 0.50 | -1.0 |
  | anything else | 1.0 (off) | 0 |

  Settings 1 to 3 match FSR's Quality (1.5x), Balanced (1.7x) and Performance (2.0x). Setting 0 is a 1.3x "ultra quality".
- The active scale is at gfx+0x130, the same factor on both axes.
  - `FUN_14012fe30` returns the internal size (backbuffer x scale).
  - `FUN_14012fa40` returns the output size.
- EASU is a pixel shader on a fullscreen triangle, `Draw(3, 0)` (wrapper `FUN_140ced770`).
  - Input t0 is postfx+0x350[idx]: the tonemapped LDR ping-pong buffer at internal size.
  - cb1 `FsrConstants` holds 4 x uint4, filled the standard `FsrEasuCon` way.
- `FSROutputResolutionTexture` (`FUN_14015d890`) is R8G8B8A8_UNORM at display size, with its RTV at upscaler+0x58.
- RCAS then reads it and writes the final target. In the captures that is the swap chain's back buffer. RCAS cb1 Const0 = {asuint(exp2(-s)), half2(s, s)}, where s = clamp(2 - 2 x slider, 0, 2).
- The game's sharpness slider (`FUN_14013c560`) also sets TAA sharpness = clamp(slider, 0, 1) x 0.75.

## TAA

- The AA mode is at aaObj+0x3d8 (setter `FUN_14013ab90`, which also sets the history reset flag at 0x1425aab90): 0 off, 1 FXAA, 2 SMAA, 3 temporal.
  - Jitter is produced only in modes 2 and 3; mode 2 uses two samples of +-0.25.
- Bindings: PS t0 scene, t1 history, t2 velocity, t3 depth.
  - cb1 = 3 x float4: jitter, depth linearization, reset flag, history size, sharpness, texel size.
- History buffers are made at internal size (`FUN_140131840` -> `FUN_140125460`).
- Jitter sequence: Halton(2, 3), indices 1..16, minus 0.5, stored at aaObj+0x22c. The index is the frame counter `0x1425aab30 & 15`, so the sequence is 16 long.
- Jitter is applied as an NDC translation (j x 2 / w, j x 2 / h), i.e. +-0.5 px.
  - The scale global 0x1425aab8c = 2.0. The matrix is built by `FUN_14012e760`.
  - `FUN_1401d5f30` -> `FUN_1400cf520(camera, J)` multiplies both projections (cam+0x294, +0x354) and rebuilds ViewProj.
- The resolve shader does not remove the jitter.
- Shader-side matrices:
  - `Globals[29..32]` ViewProj, `Globals[33..36]` PrevViewProj.
  - cb12 `RBIInfo.ModelWorldMatrixPrev`.
  - `MotionBlurFrameConsts` cb3[0..3] clip -> previous clip.

## Motion vectors

- `Z_AND_VELOCITY_PASS` writes `motion_blur_velocity_buffer` (R16G16_FLOAT).
- `CompositeHighPrecisionVelocityFilter` (`FUN_140175d70`, targets from `FUN_14017f470`) turns it into:
  - `high_precision_composite_velocity_texture`, R16G16_FLOAT at postfx+0x3e0. TAA reads this one.
  - `composite_velocity_texture`, RGBA8.
- Units are UV, with vel = current UV - previous UV. For FSR, `motionVectorScale` = (-renderW, -renderH).
- Pixels left at the clear sentinel (|x + y| >= 2) get camera-only reprojection from depth.
- Real per-object velocity is written by:
  - skinned characters and animals (`characterskinvelocity*`, `charactervelocity*` with `PrevMatrixPalette[70]`, fur variants too);
  - foliage (`vegetationfoliagevelocity*` with `PrevWindParams`, `PrevGustMap`, `PrevOffsetWorld`);
  - other skinned and vertex-animated meshes, vehicles and weapons.

  Exception: `generalmkiiiprezvelocityskinned` uses only the current bones.

## Depth

- Reversed Z. `FUN_1400cf520` rewrites col2 = col3 - col2 when cam+0x55e & 0x20 is set.
  - TAA treats the max of a 3x3 as nearest and 0 as sky.
  - Linearization: 1 / (d (1/n - 1/f) + 1/f).
- `MainDepthBuffer` is R32G8X24_TYPELESS (D32_FLOAT_S8X24) at internal size. `MainColorBuffer` is R11G11B10_FLOAT.

## Mip bias

- gfx+0x13c (about log2(scale)) is checked each frame by `FUN_14012a9c0`. A change is copied by `FUN_1401cbd30` to renderer+0x1a04, and listeners are told (vtable +0x18), probably to recreate samplers.
- AMD asks for log2(scale) - 1, so one more -1.

## Settings on disk

- `Documents\Avalanche Studios\COTW\Saves\<SteamID64>\settings_adf`: a SAVE + COMP header, then zlib-compressed ADF (`SettingsManagerData_1.Settings`, int32 x 239).
- Indices: EGraphicsAA 50, EGraphicsFSRSetting 167, EGraphicsTAASharpness 197. They are applied in `FUN_140b11b90`.

## Confirmed in RenderDoc captures

Six captures, 2026-11-26, same build, 2560x1440 output, TAA on, FSR Quality (internal 1715x964). Read with RenderDoc 1.47's Python module; the scripts are in `tools/recon/renderdoc/`. Shaders in a capture are named by matching the DXBC header checksum (bytes 4..20) against the bundle; every pass below matched.

- **Contexts.** Everything up to and including RCAS is recorded on the immediate context. The HUD is recorded on one deferred context and executed with `ExecuteCommandList` right before `Present`. Hooking the immediate context is enough for TAA and EASU.
- **Pass order at the end of the frame** (same in all six): `compositehighprecisionvelocityfilter`, `taaresolve`, DOF and bloom (`luminancetodepth*`, `blursep`, `downscale2x2`, gaussian and saw blurs, `comp_u2_cc_ef`), `fidelityfxsuperresolution_easu`, `fidelityfxsuperresolution_rcas`, then the HUD.
- **Depth.** `MainDepthBuffer` is 1715x964 `D32S8`, cleared to 0 (depth and stencil), and scene draws test `GREATER_EQUAL`: reversed Z, as traced.
- **TAA bindings.** t0 scene `R11G11B10_FLOAT`, t1 history `R11G11B10_FLOAT`, t2 `high_precision_composite_velocity_texture` `R16G16_FLOAT`, t3 depth. All 1715x964. The resolve writes the other history buffer (they ping-pong).
- **TAA cb1 (3 x float4)** is written by a `Map(WRITE_DISCARD)`/`Unmap` just before the TAA draw, with no rebind in between:
  - [0].xy: jitter as (Halton - 0.5) x 2, so in pixels it is cb / 2 (+-0.5). The six captures hold indices 10, 9, 13, 7, 3 and 1 of Halton(2, 3), each with both axes from the same index. The resolve shader never reads [0].xy.
  - [0].zw = (100, 2.5e-05), used as linear depth = 1 / (d x 100 + 2.5e-05): near 0.01, far 40000.
  - [1] = (history reset, history width, history height, TAA sharpness).
  - [2] = (1/w, 1/h, 1 - 1/w, 1 - 1/h).
- **Velocity.** The raw `motion_blur_velocity_buffer` (1715x964 `R16G16`) is cleared to (1, 1). The composite pass replaces those pixels with camera reprojection, so the composite has no sentinel pixels left. Both are at internal size.
- **No jitter in the velocity.** With the camera still, sky, distant and ground pixels read exactly 0 in the composite, though the jitter moves up to half a pixel between frames. So FSR needs no `MOTION_VECTORS_JITTER_CANCELLATION`.
- **Mip bias.** Scene samplers carry -0.58 at Quality (log2 0.67); full-screen and HUD samplers carry 0.
- **EASU** reads the tonemapped buffer through an `R8G8B8A8_UNORM` view (not sRGB) of a typeless texture. It writes `FSROutputResolutionTexture`, 2560x1440, also an `R8G8B8A8_UNORM` view. Its constants are the standard `FsrEasuCon` values.
- **RCAS** writes straight into the swap chain's back buffer (the resource `Present` shows), not postfx+0x548. The HUD then draws over it, with its own 2560x1440 depth buffer.
- **Per-object velocity.** The previous-pose skinned shaders (`characterskinvelocity*`, including the fur and morph variants) run in three of the six captures: the player's hands, and a fur and morph variant while looking through binoculars. Foliage and bark velocity shaders run in all of them.

- **Sign of the Y jitter.** The game adds the jitter to NDC on both axes (static reading), and AMD's documentation converts FSR's pixel jitter to NDC with Y negated. So FSR's jitter is (cb.x / 2, -cb.y / 2): `fsr_jitter` in `src/frame_math.cpp` negates Y by default. In play this gave a steady picture on both test cards (an RX 7800 XT and a GTX 1650 Ti laptop). A wrong sign shows as a wobbling still image, so `flip_jitter_y` in the ini stays as a switch.

- **Camera (vertical field of view).** It is not in the TAA constants and not in the pixel-shader Globals at PS cb0. The vertex-shader Globals are still bound to VS cb0 at the TAA draw, left there by the pass before it; bytes 464..527 (float4 rows 29..32) hold ViewProj, laid out by columns. Read that way it gives 90.0° in the normal view and 5.65°, 9.9°, 15.9° and 39.9° through scopes and binoculars, with the aspect check at 1.0000 in all six captures. `tools/recon/renderdoc/fov.py` prints it.
- **cb1 is shared.** The buffer bound as TAA cb1 is a per-draw buffer that other passes map too. The game maps it for TAA after `PSSetShader` binds the resolve shader, so the mod copies it at `Unmap` only while that shader is bound.

# Decisions

## Load as d3d11.dll next to the game

The game imports only `D3D11CreateDevice` from `d3d11.dll`, and nothing else in its folder loads it, so a `d3d11.dll` in the game folder is loaded instead of the system one and forwards to it. That gives the mod the game's device and context from the first call.

- Alternatives: `dxgi.dll` (the game imports three functions from it, but the system's d3d11 loads it too, so every DXGI export would have to be forwarded); `winmm.dll` (already used by another tool in the player's game folder); an injector (an extra program to run).

## Replace the game's EASU pass, not its TAA pass

The game runs TAA on the HDR scene at the low internal resolution. DOF, bloom, motion blur and tonemapping then run, still at that resolution, and only then FSR 1.0 (EASU and RCAS) scales up to display size (`docs/game-renderer.md`). Putting FSR at the TAA step would leave all those effects at low resolution with no way to scale them. So the mod:

- turns the TAA resolve into a plain copy, so the jitter stays in the frame;
- runs FSR at the EASU draw, on the tonemapped colour, with the non-linear colour flag;
- writes into the game's own `FSROutputResolutionTexture`.

The game's render scales already match FSR's Quality, Balanced and Performance, so the mod sets no resolution of its own.

- Alternative: FSR at the TAA step on HDR colour. FSR prefers that input, but it needs the post effects moved to display resolution, which means rewriting the game's frame.
- Known cost: DOF and bloom see the jittered, not yet anti-aliased frame. The upscaler resolves it afterwards.

## Find passes by shader bytecode hash

The mod hashes every shader the game creates (`CreatePixelShader`) and recognizes TAA, EASU and RCAS by the hashes of the blobs in `Shaders_F.shader_bundle`. Any game update that changes those shaders makes the mod stand down instead of guessing.

- Alternative: code addresses in the exe. They move with every build.

## Hook by patching the device context's function table, no hooking library

Only a handful of D3D11 calls are needed: `CreatePixelShader` and `CreateSamplerState` on the device, `PSSetShader`, `Draw`, `Map` and `Unmap` on the immediate context. Swapping those entries in the context's table is a few lines, with nothing to vendor.

- Runner-up: MinHook, if the table patch turns out to be undone or shared in a way that breaks (for example by an overlay that hooks the same table).

## Take jitter, depth range and history reset from the TAA constants

The game writes the TAA constants (`cb1`) with a `Map`/`Unmap` right before the TAA draw. They hold the frame's jitter, the depth linearization (near 0.01, far 40000) and the history reset flag (`docs/game-renderer.md`). The mod hooks `Map` and `Unmap` on the immediate context, remembers the pointer of the buffer that is bound as TAA `cb1`, and copies its 48 bytes at `Unmap`. Only the immediate context needs hooks: the game records everything up to the upscale there, and only the HUD on a deferred context.

- Alternatives: computing Halton(2, 3) from the game's frame counter, or reading the jitter at `aaObj+0x22c`. Both need memory addresses that move with every build. Copying the constant buffer back from the GPU would stall the frame.

## Field of view from the vertex-shader Globals

FSR asks for the vertical field of view, and it changes with scopes and binoculars, so a fixed value from the settings would be wrong while zoomed. At the TAA draw the mod reads ViewProj from the buffer still bound to VS cb0 (bytes 464..527) and takes the field of view from it (`docs/game-renderer.md`). The mod copies those 64 bytes from the game's own mapped pointer at `Unmap`, through the same hook as cb1, so there is no read back from the GPU and no stall. If the matrix does not look like a perspective projection at the target's aspect, the mod uses 60°.

- Alternatives: the FOV from the game's settings (wrong when zoomed); a memory address for the camera (moves with every build).

## Sharper texture bias through twin samplers

FSR wants textures sampled about one mip level sharper than the game's FSR 1.0 asks for (`docs/game-renderer.md`: scene samplers carry -0.58 at Quality). The game creates its samplers once, before the mod knows whether it can upscale, so the mod never changes the sampler the game gets. For each sampler with a negative bias it makes a twin with `mip_bias_offset` added, attached to the original as private data, and `PSSetSamplers` binds the twin only while the mod upscales. The toggle key and a stand-down give the game's own bias back on the next frame.

- Alternatives: biasing the samplers at creation (stays sharper, with more shimmer, when the mod is off or stood down); leaving the bias alone (blurrier textures than FSR should give).

## Which device the hooks follow

The hooks follow the first device made through the proxy. Overlays such as Steam's, RTSS and Discord's can create a throwaway device through the same `d3d11.dll`; following the newest device would make the mod watch that one and do nothing. Another device takes over only when its immediate context binds the game's TAA or EASU shader.

## FSR through its own DirectX 12 device

AMD's FSR SDK (FSR SDK 2.4.0, 2026-10-28) runs only on DirectX 12 and Vulkan. The mod creates a D3D12 device on the same graphics card as the game and shares textures and a fence between the two devices. Each frame it copies the game's colour, depth and motion vectors into the shared textures, runs the upscaler on D3D12, and copies the result back in place of the game's output.

- Alternatives: FSR 2.2, which still had a DirectX 11 backend (older, no FSR 4 path); porting the FSR 3.1 shaders to DirectX 11 (much more work, and no FSR 4).
- Measured cost of the hand-over (the copies and the fence waits between the devices): about 0.3 ms a frame on an RX 7800 XT, 0.8 to 1.3 ms on a GTX 1650 Ti laptop. Running FSR 3.1 inside D3D11 to save that was weighed on 2026-11-27 and not taken: a large port for about 1 ms on slow cards.

## Upscaler version from AMD's loader

The AMD FSR API picks the newest upscaler the card supports: FSR 4.1 on RX 7000 and RX 9000 (and RX 6000 per the 2.4.0 release notes, which the FSR 4 doc does not yet list), FSR 3.1 otherwise. The ini can force FSR 3.1 by choosing that version from the loader's list. API details are in `docs/fsr-api.md`.

AMD's naming guidelines (gpuopen.com/amd-fsr-naming-guidelines, read 2026-11-27) are recommendations for games and say nothing about mod names. They ask that "AMD FSR" be named plainly, so the public pages say "AMD FSR 4.1 / FSR 3.1" and that the mod is not affiliated with AMD.

Measured on an RX 7800 XT at 1715x964 to 2560x1440: FSR 4.1.2 takes 1.6 ms of GPU time a frame, FSR 3.1.6 0.6 ms, so FSR 3.1 is the better pick on RX 7000 cards when frame rate matters. The install notes say so; `auto` stays the default.

## On-screen label

For 3 seconds after the first upscale, after each toggle and after a stand-down, the mod copies a small text label (the FSR version, or "FSR 1.0 (game)") into the top-right corner of the EASU output. The text is drawn once with GDI (part of Windows) into a texture, and each frame is one `CopySubresourceRegion`. The game's HUD draws later, so it stays on top, and the label hides on its own so it stays out of screenshots. The game's RCAS also sharpens the label a little, which only shows as faint edges on its text. The text names what drew that frame's FSR 1.0 pass, the mod or the game, so a frame the mod could not upscale reads "FSR 1.0 (game)".

- Alternatives: hooking `Present` and drawing there (one more hook, and the label would cover the HUD); a bitmap font and a pixel shader (more code for the same result).

## Build

C++20, MSVC from Visual Studio Build Tools 2022, CMake with the Visual Studio generator, static runtime so the DLL needs no redistributable. Tests are small programs run by CTest; no test framework.

## Release

The version is set once, in `project()`, and goes into the DLL's version resource and the log's first line. The release zip is made by CPack (part of CMake) from the install rules, with the player's files at its root: the four files to copy into the game folder, INSTALL.txt and both licences. The mod's code is under MIT; AMD's licence requires its notice to ship with the DLLs, so the download carries it as AMD-FSR-LICENSE.txt.

- Alternatives: a PowerShell `Compress-Archive` script (one more script to keep in step with the install rules); a top-level folder inside the zip (players then copy one folder too deep).

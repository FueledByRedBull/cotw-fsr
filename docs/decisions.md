# Decisions

## Load as d3d11.dll next to the game

The game imports only `D3D11CreateDevice` from `d3d11.dll`, and nothing else in its folder loads it, so a `d3d11.dll` in the game folder is loaded instead of the system one and forwards to it. That gives the mod the game's device and context from the first call.

- Alternatives: `dxgi.dll` (the game imports three functions from it, but the system's d3d11 loads it too, so every DXGI export would have to be forwarded); `winmm.dll` (already used by another tool in the player's game folder); an injector (an extra program to run).

## Export everything the system d3d11.dll exports

The game itself only calls `D3D11CreateDevice`, but other components look up d3d11 exports by name through the module the game loaded: overlays, capture tools and the Windows runtime. With only a few exports they would find nothing. The mod exports all 51 names of the system `d3d11.dll`, with the ordinals that DLL has on Windows 11 build 26300 (`src/d3d11.def`).

- `D3D11CreateDevice` and `D3D11CreateDeviceAndSwapChain` are C++ wrappers (`src/proxy.cpp`). They call the system function, then install the hooks. If the caller passes no context pointer, the mod asks the device for its immediate context.
- The other 49 are assembly thunks (`src/proxy_thunks.asm`). On its first call a thunk looks up the system function of the same name, caches it, and jumps to it with the registers and stack as the caller left them, so no signature has to be known. An export that this Windows' `d3d11.dll` lacks resolves to a stub that returns `E_NOTIMPL`.
- Alternatives: forwarders in the `.def` file (a forwarder names its target DLL by module name, and `d3d11` would resolve back to the mod's own DLL); typed C++ wrappers for all 49 (many are undocumented, so their signatures are guesses).

## Replace the game's EASU pass, not its TAA pass

The game runs TAA on the HDR scene at the low internal resolution. DOF, bloom, motion blur and tonemapping then run, still at that resolution, and only then FSR 1.0 (EASU and RCAS) scales up to display size (`docs/game-renderer.md`). Putting FSR at the TAA step would leave all those effects at low resolution with no way to scale them. So the mod:

- turns the TAA resolve into a plain copy, so the jitter stays in the frame;
- runs FSR at the EASU draw, on the tonemapped colour, which is gamma-encoded 8-bit colour (how each provider is given it is under "Linear colour for FSR 3.1");
- writes into the game's own `FSROutputResolutionTexture`.

The game's render scales already match FSR's Quality, Balanced and Performance, so the mod sets no resolution of its own.

- Alternative: FSR at the TAA step on HDR colour. FSR prefers that input, but it needs the post effects moved to display resolution, which means rewriting the game's frame.
- Known cost: DOF and bloom see the jittered, not yet anti-aliased frame. The upscaler resolves it afterwards.

## Find passes by shader bytecode hash

The mod reads the checksum in the header of every pixel shader the game creates (`CreatePixelShader`) and recognizes the TAA and EASU shaders by the checksums of their blobs in `Shaders_F.shader_bundle`. The RCAS pass needs no recognizing: it runs after the replaced EASU pass and is left alone. If the game has not created both shaders after 50,000 draws, as after an update that changes them, the mod logs that and does nothing instead of guessing.

- Alternative: code addresses in the exe. They move with every build.

## Hook by patching the device context's function table, no hooking library

Only a handful of D3D11 calls are needed: `CreatePixelShader` and `CreateSamplerState` on the device; `PSSetShader`, `PSSetSamplers`, `Draw`, `Map` and `Unmap` on the immediate context. Swapping those entries in the function tables is a few lines, with nothing to vendor.

On a hardware context the runtime rewrites the `Draw` slot when the context changes internal mode (seen on an RX 7800 XT after a `Map` for reading and after the upscale), which drops the hook. The other slots stay. The `PSSetShader` and `Unmap` hooks therefore check the `Draw` slot on the followed context, keep what the runtime put there as the function to call, and patch the hook back in.

- Runner-up: MinHook, if the table patch turns out to be shared in a way that breaks (for example by an overlay that hooks the same table).

## Never destroy the hooks' state

The hooks' state (`Leaked<State>` in `src/hooks.cpp`, with a `static_assert` that it has no destructor to run) is built at load and never destroyed. A destructor would run at process exit under the loader lock, after d3d11, D3D12, the driver and AMD's DLLs had been shut down, and it would call into them. Windows reclaims the memory and handles. The game imports `d3d11.dll` statically, so the DLL is never unloaded before the process ends. Teardown during play, when the followed device changes or the mod stands down, still happens, on the render thread.

- Alternative: cleanup in `DllMain` or an `atexit` handler, which runs at the same point and has the same problem.

## Take jitter, depth range and history reset from the TAA constants

The game writes the TAA constants (`cb1`) with a `Map`/`Unmap` right before the TAA draw. They hold the frame's jitter, the depth linearization (near 0.01, far 40000) and the history reset flag (`docs/game-renderer.md`). The mod hooks `Map` and `Unmap` on the immediate context, remembers the buffer the game maps while the TAA shader is bound, and copies its 48 bytes at `Unmap`. At the TAA draw it uses the copy only if that buffer is the one bound as `cb1`. Only the immediate context needs hooks: the game records everything up to the upscale there, and only the HUD on a deferred context.

- Alternatives: computing Halton(2, 3) from the game's frame counter, or reading the jitter at `aaObj+0x22c`. Both need memory addresses that move with every build. Copying the constant buffer back from the GPU would stall the frame.

## Field of view from the vertex-shader Globals

FSR asks for the vertical field of view, and it changes with scopes and binoculars, so a fixed value from the settings would be wrong while zoomed. At the TAA draw the mod reads ViewProj from the buffer still bound to VS cb0 (bytes 464..527) and takes the field of view from it (`docs/game-renderer.md`). The mod copies those 64 bytes from the game's own mapped pointer at `Unmap`, through the same hook as cb1, so there is no read back from the GPU and no stall. If the matrix does not look like a perspective projection at the render size's aspect, or gives a field of view outside 0.5 to 150 degrees, the mod uses 60°. The lower limit is 0.5° so that optics zooming past 5° are still read; the narrowest captured so far is 5.65°.

- Alternatives: the FOV from the game's settings (wrong when zoomed); a memory address for the camera (moves with every build).

## Sharper texture bias through twin samplers

FSR wants textures sampled about one mip level sharper than the game's FSR 1.0 asks for (`docs/game-renderer.md`: scene samplers carry -0.58 at Quality). The game creates its samplers once, before the mod knows whether it can upscale, so the mod never changes the sampler the game gets. For each sampler with a negative bias it makes a twin with `mip_bias_offset` added, attached to the original as private data, and `PSSetSamplers` binds the twin only while the mod upscales. The toggle key and a stand-down give the game's own bias back on the next frame.

- Alternatives: biasing the samplers at creation (stays sharper, with more shimmer, when the mod is off or stood down); leaving the bias alone (blurrier textures than FSR should give).

## Twins are looked up in a cache

Finding a sampler's twin costs a `GetPrivateData` call plus an AddRef and Release pair, and every sampler of every `PSSetSamplers` call needs one. `PSSetSamplers` (`sharper()` and `ps_set_samplers` in `src/hooks.cpp`) therefore keeps 64 slots keyed by the sampler's address, each holding references to the sampler and its twin, or to the sampler alone when it has none. The cache is emptied whenever any sampler is created, since a twin may have been attached to a sampler cached as having none, and when the followed device changes. The references keep both addresses from being reused for other objects while cached. A slot that is overwritten drops only its own references: the twin stays alive through its sampler's private data.

Measured on the development machine with `frame_test`: a `PSSetSamplers(0, 4, ...)` call while upscaling takes about 26 to 39 ns, against about 100 ns when every sampler is looked up, and about 25 to 30 ns when the call is passed straight through.

- Alternative: a small array searched linearly.

## Which device the hooks follow

The hooks follow the first device made through the proxy. Overlays such as Steam's, RTSS and Discord's can create a throwaway device through the same `d3d11.dll`; following the newest device would make the mod watch that one and do nothing. Another device takes over only when its immediate context binds the game's TAA or EASU shader.

The followed context (`g_immediate`) is only ever compared with the context a hook was called on, never dereferenced, so the mod holds no reference to it.

## FSR through its own DirectX 12 device

AMD ships FSR 3.1 and FSR 4.1 (FSR SDK 2.4.0, 2026-10-28) for DirectX 12 and Vulkan only. The mod creates a D3D12 device on the same graphics card as the game and shares textures and a fence between the two devices. Each frame it copies the game's colour, depth and motion vectors into the shared textures, runs the upscaler on D3D12, and copies the result back in place of the game's output.

- Alternatives: FSR 2.2, which still had a DirectX 11 backend (older, no FSR 4 path); porting the FSR 3.1 shaders to DirectX 11 (much more work, no FSR 4, and it saves only about 1 ms a frame on slow cards).
- Native D3D11 for FSR 3.1: a community-maintained D3D11 port of the FSR 3.1 upscaler exists (`optiscaler/FidelityFX-SDK-DX11` on GitHub: MIT licence, at the FSR 3.1.2 level, an older SDK 1.1-style API, static libraries, needs feature level 11_1). It was not adopted because it trails AMD's 3.1.6, and FSR 4 needs the D3D12 path anyway, so the shared-texture code would stay. It remains an option that would remove the hand-over for FSR 3.1 users.
- Measured cost of the hand-over (the copies and the fence waits between the devices): about 0.3 ms a frame on an RX 7800 XT, 0.8 to 1.3 ms on a GeForce GTX 1650 Ti laptop.

## Upscaler version from AMD's loader

The AMD FSR API picks the newest upscaler the card supports: FSR 4.1 on RX 7000 and RX 9000 (and RX 6000 per the 2.4.0 release notes, which the FSR 4 doc does not yet list), FSR 3.1 otherwise. The ini can force FSR 3.1 by choosing that version from the loader's list. API details are in `docs/fsr-api.md`.

AMD's naming guidelines (gpuopen.com/amd-fsr-naming-guidelines, read 2026-11-27) are recommendations for games and say nothing about mod names. They ask that "AMD FSR" be named plainly, so the public pages say "AMD FSR 4.1 / FSR 3.1" and that the mod is not affiliated with AMD.

Measured on an RX 7800 XT at 1715x964 to 2560x1440: FSR 4.1.2 takes 1.6 ms of GPU time a frame, FSR 3.1.6 0.6 ms, so FSR 3.1 is the better pick on RX 7000 cards when frame rate matters. The install notes say so; `auto` stays the default.

Before the first FSR context the mod also asks the loader for its version list (`Upscaler::create`), to predict which colour path the context needs ("Linear colour for FSR 3.1"). Under `auto` the prediction is the first version listed; under `fsr3` it is the pinned 3.1. For `fsr3` a failing list is fatal, since the list is needed to pin 3.1. For `auto` it is not: the mod logs one line and settles the colour path when the first context exists.

## Linear colour for FSR 3.1

FSR 3.1 treats its input as linear light and ignores the non-linear flags, but the game hands over gamma-encoded (sRGB) 8-bit colour. Averaging encoded values darkens fine bright detail against a dark background: thin branches against sky, distant grass, fences. So for providers below FSR 4 (`linear()` in `src/upscaler.cpp`) the mod:

- lets FSR read the shared colour texture through an sRGB view, which decodes on read. The resource description given to FSR says `R8G8B8A8_SRGB` and AMD's backend makes the view; the texture itself stays `R8G8B8A8_UNORM`;
- has FSR write linear colour into an `R16G16B16A16_FLOAT` texture at display size, made on the D3D12 device only while this path is in use;
- runs a small compute pass on the D3D12 queue right after FSR (`src/srgb_encode.hlsl`) that encodes that texture with the exact sRGB curve into the 8-bit texture shared with the game.

FSR 4 takes the encoded colour itself and is told so by the `NON_LINEAR_COLORSPACE` create flag and the `NON_LINEAR_COLOR_SRGB` dispatch flag.

The flags are fixed when a context is made, but the provider is only certain once one exists. So the path is predicted from AMD's version list ("Upscaler version from AMD's loader") and checked against the provider that was actually created (`ffxQueryGetProviderVersion`). On a mismatch the first context is made once more with the right flags and one log line says so; later contexts use what was learnt. A card without relaxed format casting (`CastingFullyTypedFormatSupported` in D3D12 options 3) cannot view the texture as sRGB: the mod logs one line and FSR 3 takes the encoded colour as it is.

Measured in `tests/upscaler_test.cpp` with a stripe pattern of sub-pixel black and white lines, 400x240 to 600x360, whose true mean brightness is 0.48 in linear light: FSR 3.1.6 gave 0.17 on encoded colour and 0.43 with this path. The test also plays a grey ramp and fails on a step bigger than the input's or a dip. Run in the mod's test and played in single player on an RX 7800 XT, where it looked right. Not yet run on a GeForce or Intel card.

- Alternatives: a D3D11 draw that encodes while copying back (changes the game's draw state, which the mod otherwise leaves alone); an sRGB-typed shared texture (sharing was only proven with the UNORM one); a 10-bit or R11G11B10 linear output (bands in dark scenes once encoded to 8 bits, which the ramp test shows).
- Cost: one display-size texture, 8 bytes a pixel. The own-textures figure in the log shows it (65 MB for FSR 3.1.6 against 36 MB for FSR 4.1.2 at 2560x1440 in the test).

## FSR 4 keeps the game's encoded colour

FSR 4.1.2 still gets the game's colour as it is, flagged as sRGB. It was also tried on the linear path that FSR 3.1 uses (sRGB view in, 16-bit float texture out, encode pass after), measured on an RX 7800 XT in `tests/upscaler_test.cpp`:

- On the thin black and white stripes the mean linear light out stayed 0.30 against 0.48 fed in, so the linear path does not close that gap.
- On stripes of two mid greys (encoded 64 and 191) it was 0.177 against 0.178, with 0.28 fed in.
- A smooth grey ramp differed by rounding only.
- Single pixels of sub-pixel, high-contrast detail did change: about 63% of the black and white stripe pixels and 18% of the grey ones by more than one step of 255, with no net brightening or darkening.
- It cost one more display-size texture, about 29 MB at 2560x1440. With it on, the output varied slightly from run to run; with it off, two runs were identical.

So the change was not kept. Nothing measured showed a gain, and what it did change cannot be called better.

- Alternative: keep it as an ini option. Not done: an option with no measured benefit is clutter.

## FSR gets an exposure texture of 1.0

FSR requires an exposure input. The colour reaching EASU is already exposed and tonemapped, so the mod makes one 1x1 `R32_FLOAT` texture holding 1.0 when the upscaler starts and passes it to every provider, with a pre-exposure of 1.0. Before, none was passed: FSR 3.1.6 fell back to 1.0 on its own with a warning, and FSR 4.1.2 ran, but its input checker calls the missing texture an error.

- Alternative: `FFX_UPSCALE_ENABLE_AUTO_EXPOSURE`. It lets FSR guess an exposure for colour that is already exposed, and costs a pass.

## The log gives FSR's video memory and the driver

After each FSR context is made, the log gets one line with the video memory FSR reports for it, plus the mod's own textures that FSR's figure leaves out (`log_video_memory` and `own_texture_bytes` in `src/upscaler.cpp`): the shared colour, depth, motion vectors and output, and the linear output while that colour path is in use. The FSR figure comes from the query that asks the existing context, so it is the figure for the sizes the context was made with. Players on small cards want both. A provider that does not answer only leaves the line out.

Measured in `tests/upscaler_test.cpp` on an RX 7800 XT, FSR plus the mod's own textures: at 2560x1440 FSR 3.1.6 151 MB plus 65 MB, FSR 4.1.2 196 MB plus 36 MB; at 1920x1080 FSR 3.1.6 80 MB plus 33 MB, FSR 4.1.2 92 MB plus 17 MB.

The line before it names the graphics card and its driver version (`upscaler: FSR 3.1.6 on AMD Radeon RX 7800 XT, driver 32.0.31021.1015`), so a log sent in by a player says which driver ran. The version comes from the adapter's user-mode driver version; if the adapter will not give it, the line has no driver part.

- Alternative: the query that sizes before a context exists. It answers a different question (what a context would use), and the mod makes the context anyway.

## The timing line shows what the mod costs and what is only waiting

Every 10 seconds the log gets one line (`FrameTimes::describe` in `src/timing.cpp`), for example:

`last 10 s: FSR 4.1.2 20.0 ms a frame (50 fps, 4 frames), FSR itself 3.0 ms on the GPU (3.5 ms with the hand-over), mod CPU 0.30 ms (FSR commands 0.12, flush 0.10, submit 0.04, waiting for the GPU 0.03); no FSR (native) 10.0 ms a frame (100 fps, 1 frames); 41230 hooked calls a frame (draw 12400, shader 9800, sampler 7030, map 12000)`

The numbers there are the ones in `tests/timing_test.cpp`, made up to test the layout. The parts:

- Frames are counted by what drew them: the mod, the game's FSR 1.0, or no FSR. A mode with no frames is left out.
- "FSR itself" is FSR's GPU time from timestamps on the D3D12 queue; "with the hand-over" is the span on the game's GPU timeline from the colour copy to the copy back.
- "mod CPU" is the time the game's render thread spends in the mod's code in a frame: the TAA step and the upscale. The parts are the CPU time to record FSR's commands, the flush that hands the game's pending D3D11 work to the GPU, the submit that starts FSR on D3D12, and the wait for the GPU. The upscale that makes a new FSR context is left out of both the total and the parts, so they cover the same upscales.
- "hooked calls" counts the game's own D3D calls that pass through the hooks, averaged over every frame of the interval in every mode, including the frames over 250 ms that the frame times leave out.

The wait is included in the "mod CPU" total and gets its own item because it is not work the mod does. The game's render thread runs up to three frames ahead, and when the graphics card, not the processor, limits the frame rate, the mod waits for a command allocator (there are three) that the GPU has not finished with. That wait is the game's render thread standing still; shown only inside the total, it would hide what the mod's own work costs.

Measured in the mod's test on an RX 7800 XT, per frame: recording FSR's commands about 0.05 to 0.07 ms, flush about 0.12 ms, submit about 0.02 ms. Hook overhead per call, measured in `frame_test` on the same machine: `Draw` about 0 (within noise), `PSSetShader` about 4 ns, `PSSetSamplers` 3 to 7 ns, `Map` plus `Unmap` about 9 ns. With the hooked-call counts in the line, a frame's hook cost can be worked out.

- Alternative: one "mod CPU" figure with no parts. A GPU-limited game would show a large mod cost that is only the wait.

## On-screen label

For 3 seconds after the first upscale, after each toggle and after a stand-down, the mod copies a small text label (the FSR version, or "FSR 1.0 (game)") into the top-right corner of the EASU output. The text is drawn once with GDI (part of Windows) into a texture, and each frame is one `CopySubresourceRegion`. The game's HUD draws later, so it stays on top, and the label hides on its own so it stays out of screenshots. The game's RCAS also sharpens the label a little, which only shows as faint edges on its text. The text names what drew that frame's FSR 1.0 pass, the mod or the game, so a frame the mod could not upscale reads "FSR 1.0 (game)".

- Alternatives: hooking `Present` and drawing there (one more hook, and the label would cover the HUD); a bitmap font and a pixel shader (more code for the same result).

## The toggle key acts only while the game is in front

`GetAsyncKeyState` also sees keys typed into other programs, so `poll_toggle` in `src/hooks.cpp` acts on the key only while a window of the game's process is the foreground window. Typing F10 in a browser does not switch the mod.

## Every distinct failure is logged once

When a step fails, the mod logs the step and the reason once per distinct pair, up to 8 for each followed device. After three failed frames in a row it stands down, and the stand-down line names the step and reason of the last failure (`count_failure` in `src/hooks.cpp`). The first failure is not always the one that ends the run, and a repeating failure would otherwise fill the log with one line per frame.

## Build

C++20, MSVC from Visual Studio Build Tools 2022 (its `ml64` assembler builds the export thunks), CMake with the Visual Studio generator, static runtime so the DLL needs no redistributable. Tests are small programs run by CTest; no test framework.

## AMD's input checker runs in the tests, not in the shipped mod

AMD's checker (`FFX_UPSCALE_ENABLE_DEBUG_CHECKING`) reports implausible values passed to the upscaler. The shipped mod never turns it on. `tests/upscaler_test.cpp` switches it on through `src/upscaler_testing.h`, plays 32 game-like frames through each of `auto` and `fsr3` with the checker on, and fails on any message that is not on a short list in the test, each entry with a stated reason. Both providers play every frame. The one entry is FSR 3.1.6's `cameraNear` warning: the game's near plane really is 0.01 m, and another value would break depth reconstruction.

- Alternative: leaving the checker on in the shipped mod. A player cannot act on its messages, and the game's real near plane would draw a warning from FSR 3.1.6 that nothing can fix.

## Release

The version is set once, in `project()`, and goes into the DLL's version resource and the log's first line. The release zip is made by CPack (part of CMake) from the install rules, with the player's files at its root: the four files to copy into the game folder, INSTALL.txt and both licences. The mod's code is under MIT; AMD's licence requires its notice to ship with the DLLs, so the download carries it as AMD-FSR-LICENSE.txt.

- Alternatives: a PowerShell `Compress-Archive` script (one more script to keep in step with the install rules); a top-level folder inside the zip (players then copy one folder too deep).

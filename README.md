# COTW FSR

A drop-in `d3d11.dll` that replaces the FSR 1.0 upscaler in theHunter: Call of the Wild with AMD FSR 4.1 or FSR 3.1, using AMD's official FidelityFX SDK.

The game renders at a lower resolution and scales up with FSR 1.0, which only sharpens a single frame. This mod runs AMD's temporal upscaler at that same step instead. It keeps the game's own render scale, sharpening, effects and HUD, and uses the game's jitter, depth and motion vectors. Press F10 in game to switch back to the game's own FSR 1.0 and compare. If anything it needs is missing, the mod stands down and the game runs as if it were not installed.

Status: feature-complete; played in single player on a Radeon RX 7800 XT (FSR 4.1.2 and FSR 3.1.6) and a GeForce GTX 1650 Ti laptop (FSR 3.1.6).

## Install

Requirements:

- Windows 10 or 11, 64-bit. Tested with the Steam version of the game.
- A graphics card and driver with DirectX 12. FSR 4.1 runs on the Radeon cards AMD's loader picks for it, and FSR 3.1 on the rest, including NVIDIA cards.
- In the game's graphics settings: anti-aliasing on TAA and an FSR level (Ultra Quality, Quality, Balanced or Performance).

Players get the release zip from Nexus Mods. Copy these four files from it into the game folder, next to `theHunterCotW_F.exe` (on Steam: right-click the game > Manage > Browse local files):

```text
d3d11.dll
amd_fidelityfx_loader_dx12.dll
amd_fidelityfx_upscaler_dx12.dll
cotw-fsr.ini
```

To uninstall, delete those four files and `cotw-fsr.log`. Nothing else in the game is changed. The player's install notes are in [packaging/INSTALL.txt](packaging/INSTALL.txt), which ships in the zip.

## Check that it runs

Start the game. For 3 seconds a label in the top-right corner names the upscaler, for example `FSR 3.1.6`. The mod also writes `cotw-fsr.log` in the game folder. A working run has lines like these:

```text
COTW FSR 1.0.0, settings: upscaler fsr3, toggle key 0x79, flip_jitter_y false, mip_bias_offset -1.00
upscaler: FSR 3.1.6 on NVIDIA GeForce GTX 1650 Ti
FSR 3.1.6 upscales 1132x637 to 1920x1080
last 10 s: FSR 3.1.6 13.1 ms a frame (77 fps, 766 frames), FSR itself 1.9 ms on the GPU (2.7 ms with the hand-over), mod CPU 1.3 ms
```

When the mod cannot run, the log says why in one line, for example when TAA is off or a game update changed the shaders the mod looks for.

## Configuration

`cotw-fsr.ini` sits next to `d3d11.dll` and is read once when the game starts.

| Setting | Default | What it does |
|---|---|---|
| `upscaler` | `auto` | `auto` lets AMD's loader pick the newest upscaler the card runs; `fsr3` forces FSR 3.1. |
| `toggle_key` | `F10` | The key that switches the mod off and on. A name (`End`, `Home`, `Insert`, `Delete`, `PageUp`, `PageDown`, `Pause`, `ScrollLock`, `F1` to `F12`, one letter or digit) or a Windows key code such as `0x79`. |
| `flip_jitter_y` | `false` | Set to `true` only if the picture wobbles while you stand still. |
| `mip_bias_offset` | `-1.0` | Extra texture sharpness while the mod upscales, from `-2.0` to `0.0`. |

On keyboards without an F-key row, F10 is usually Fn + 0.

## Performance

FSR costs GPU time on top of what the game's FSR 1.0 costs, and the mod adds a hand-over between the game's DirectX 11 device and its own DirectX 12 device. These numbers come from the mod's own 10-second log lines, with the game's Quality or Balanced level:

| Card | Upscale | Upscaler | GPU time per frame, with the hand-over |
|---|---|---|---|
| Radeon RX 7800 XT | 1715x964 to 2560x1440 | FSR 3.1.6 | 0.6 ms (about 0.9 ms) |
| Radeon RX 7800 XT | 1715x964 to 2560x1440 | FSR 4.1.2 | 1.6 ms |
| GeForce GTX 1650 Ti (laptop) | 1132x637 to 1920x1080 | FSR 3.1.6 | 1.9 to 2.6 ms (2.7 to 3.9 ms) |

On Radeon RX 7000 cards `upscaler = fsr3` is much faster than FSR 4.1. On slower cards, a lower FSR level in the game's menu wins back the frame rate.

## How it works

```mermaid
flowchart LR
    A[Game renders at the FSR level's resolution] --> B[TAA resolve turned into a copy]
    B --> C[Game's DOF, bloom, tonemapping]
    C --> D[EASU draw intercepted]
    D --> E[FSR on the mod's DirectX 12 device]
    E --> F[Result written into the game's FSR output]
    F --> G[Game's RCAS sharpening and HUD]
```

The mod finds the game's TAA and EASU passes by shader bytecode hash and patches a few entries in the D3D11 device and context function tables. It reads the jitter, depth range and field of view from the constant buffers the game already maps, so scopes and binoculars get the right FOV. Colour, depth and motion vectors go to FSR through textures and a fence shared between the two devices. The reasons behind each choice are in [docs/decisions.md](docs/decisions.md). How the game's frame is built is in [docs/game-renderer.md](docs/game-renderer.md).

## Limitations

- The game's Native AA and resolutions its FSR menu does not offer are not supported.
- A game update that changes the TAA or EASU shaders makes the mod stand down until it is updated. The tools in [tools/recon](tools/recon/README.md) re-check the game after an update.
- ReShade installed as `d3d11.dll` would overwrite this mod's file. Using both together has not been tested.
- FSR runs on DirectX 12 because AMD ships the FSR 3.1 and 4.1 upscalers for DirectX 12 and Vulkan only. The hand-over costs about 0.3 ms a frame on the RX 7800 XT and about 1 ms on the GTX 1650 Ti.
- Frame generation is out of scope.

## Build from source

Prerequisites: Visual Studio 2022 Build Tools with the C++ workload and a Windows 10/11 SDK (for `fxc`), and CMake 3.28 or newer.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release
cpack -C Release --config build/CPackConfig.cmake
```

The last command writes `build/package/COTW-FSR-<version>.zip` with the player's files at its root. `upscaler_test` and `frame_test` need a DirectX 12 graphics card and are skipped without one. The version lives in `project()` in [CMakeLists.txt](CMakeLists.txt) and is written into the DLL's file properties and the log.

## License

The mod's code is under the [MIT License](LICENSE). The files in `third_party/amd-fsr` are AMD's FidelityFX SDK 2.4.0, unmodified, under [AMD's licence file](third_party/amd-fsr/license.md): the DLLs under its binary redistribution terms, the headers under MIT. That file ships in the zip as `AMD-FSR-LICENSE.txt`. This project is not affiliated with or endorsed by AMD or Expansive Worlds. AMD FSR is a trademark of Advanced Micro Devices, Inc.

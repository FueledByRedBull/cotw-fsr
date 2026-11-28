# COTW FSR

A drop-in `d3d11.dll` that replaces the FSR 1.0 upscaler in theHunter: Call of the Wild with AMD FSR 4.1 or FSR 3.1, using AMD's official FidelityFX SDK.

The game renders at a lower resolution and scales up with FSR 1.0, which only sharpens a single frame. This mod runs AMD's temporal upscaler at that same step instead. It keeps the game's own render scale, sharpening, effects and HUD, and uses the game's jitter, depth and motion vectors. Press F10 in game to switch back to the game's own FSR 1.0 and compare. If anything it needs is missing, the mod stands down and the game runs as if it were not installed.

Status: finished and played in single player on a Radeon RX 7800 XT (FSR 4.1.2 and FSR 3.1.6) and a GeForce GTX 1650 Ti laptop (FSR 3.1.6). The colour handling for FSR 3.1 described under "How it works" came after that. It has passed the mod's own test on the Radeon card, but has not yet been judged by eye in the game or run on a GeForce card.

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
upscaler: FSR 3.1.6 on AMD Radeon RX 7800 XT, driver 32.0.31021.1015
upscaler: FSR 3.1.6 uses 151 MB of video memory, plus 65 MB for the mod's own textures
FSR 3.1.6 upscales 1715x964 to 2560x1440
last 10 s: FSR 3.1.6 20.0 ms a frame (50 fps, 4 frames), FSR itself 3.0 ms on the GPU (3.5 ms with the hand-over), mod CPU 0.30 ms (FSR commands 0.12, flush 0.10, submit 0.04, waiting for the GPU 0.03); no FSR (native) 10.0 ms a frame (100 fps, 1 frames); 41230 hooked calls a frame (draw 12400, shader 9800, sampler 7030, map 12000)
```

This is an example. The video memory figures are what the mod's test reported for 2560x1440 on a Radeon RX 7800 XT. The numbers in the last line are made up to show the layout; yours will differ, and so will the card, driver and sizes. The last line is explained under "Reading the timing line".

When the mod cannot run, the log says why in one line, for example when TAA is off or a game update changed the shaders the mod looks for. Each different failure is logged once, and the line that says the mod has stopped gives the reason.

## Configuration

`cotw-fsr.ini` sits next to `d3d11.dll` and is read once when the game starts.

| Setting | Default | What it does |
|---|---|---|
| `upscaler` | `auto` | `auto` lets AMD's loader pick the newest upscaler the card runs; `fsr3` forces FSR 3.1. |
| `toggle_key` | `F10` | The key that switches the mod off and on, only while the game is the window in front. A name (`End`, `Home`, `Insert`, `Delete`, `PageUp`, `PageDown`, `Pause`, `ScrollLock`, `F1` to `F12`, one letter or digit) or a Windows key code such as `0x79`. |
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

These GPU times come from the 1.0.0 release. Since then FSR 3.1 also decodes the game's colour and encodes the result again (see "How it works"), which is more GPU work and one more display-size texture. The table does not include it, and there are no in-game figures for it yet.

Video memory, as the mod's test measured it on a Radeon RX 7800 XT (FSR, plus the mod's own textures):

| Display size | FSR 3.1.6 | FSR 4.1.2 |
|---|---|---|
| 2560x1440 | 151 MB + 65 MB | 196 MB + 36 MB |
| 1920x1080 | 80 MB + 33 MB | 92 MB + 17 MB |

The log shows the same two figures for your card.

## Reading the timing line

Every 10 seconds the log gets a line like the last one in the example above. It splits the frames by what drew them (the mod, the game's own FSR 1.0 after you press the toggle key, or no FSR at all), with the average time a frame takes and the frame rate. After the mod's frames come the costs of the mod:

- `FSR itself` is how long FSR runs on the graphics card. `with the hand-over` adds the copies between the game's DirectX 11 device and the mod's DirectX 12 device.
- `mod CPU` is the time the game's main drawing thread spends in the mod's code each frame, shown in four parts:
  - `FSR commands`: recording FSR's work.
  - `flush`: handing the game's pending drawing work to the graphics card, so FSR can start.
  - `submit`: starting FSR on DirectX 12.
  - `waiting for the GPU`: time the game's drawing thread stood still because the graphics card had not finished an earlier frame. It is part of the `mod CPU` total, and it is shown on its own because it is not work the mod does. It shows up when the graphics card, not the processor, limits your frame rate.
- `hooked calls a frame` counts the game's own DirectX calls that pass through the mod, averaged over every frame of the 10 seconds, including frames too long for the frame times above, such as a loading screen. In the mod's own test each call costs under 10 nanoseconds.

A part with nothing to average is left out of the line.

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

The mod finds the game's TAA and EASU passes by shader bytecode hash and patches a few entries in the D3D11 device and context function tables. It reads the jitter, depth range and field of view from the constant buffers the game already maps, so scopes and binoculars get the right FOV. Colour, depth and motion vectors go to FSR through textures and a fence shared between the two devices. FSR also needs an exposure value; the mod gives it 1.0, because the game's colour is already exposed.

The game's colour is gamma-encoded, the way a screen expects it. FSR 3.1 assumes it works on linear light, where numbers add up the way real light does, and blends pixels on that basis. Given encoded colour, it drew fine bright detail against a dark background, such as thin branches against the sky, distant grass or fences, too dark and too thin. So with FSR 3.1 the mod lets FSR read the colour with the encoding undone, has it write its result as linear colour, and encodes that result again before it goes back to the game. This runs on every card that uses FSR 3.1: all GeForce and Intel cards, older Radeons, and any card with `upscaler = fsr3`. FSR 4.1 is told the colour is encoded and takes it as it is. In the mod's own test, a pattern of very thin black and white lines whose true brightness is 0.48 came out at 0.17 before and 0.43 now.

The mod's `d3d11.dll` exports everything the system's `d3d11.dll` does, so overlays and capture tools that look up DirectX functions through the game's copy still find them. The reasons behind each choice are in [docs/decisions.md](docs/decisions.md). How the game's frame is built is in [docs/game-renderer.md](docs/game-renderer.md).

## Limitations

- The game's Native AA and resolutions its FSR menu does not offer are not supported.
- A game update that changes the TAA or EASU shaders makes the mod stand down until it is updated. The tools in [tools/recon](tools/recon/README.md) re-check the game after an update.
- ReShade installed as `d3d11.dll` would overwrite this mod's file. Using both together has not been tested.
- FSR runs on DirectX 12 because AMD ships the FSR 3.1 and 4.1 upscalers for DirectX 12 and Vulkan only. The hand-over costs about 0.3 ms a frame on the RX 7800 XT and about 1 ms on the GTX 1650 Ti.
- A graphics card that cannot read the game's colour with the encoding undone (DirectX 12's "relaxed format casting") keeps FSR 3.1 on encoded colour, so fine bright detail can still look too dark and thin. The log says so in one line. FSR 4.1 does not need it.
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

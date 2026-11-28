# Changelog

## Unreleased

### Changed

- FSR 3.1 now gets the game's colour as linear light, which is what it expects. Fine bright detail against dark (thin branches against sky, distant grass, fences) was drawn too dark and thin; it now keeps its brightness. This applies to all GeForce and Intel cards, older Radeons, and `upscaler = fsr3`.
- On a card that cannot do this (no "relaxed format casting"), the log says so in one line and FSR 3.1 works as it did in 1.0.0.
- FSR is now given the exposure value it asks for (1.0, since the game's colour is already exposed). Before, FSR 3.1.6 assumed 1.0 on its own and FSR 4.1.2 ran without one.
- `upscaler = auto` keeps going when AMD's version list cannot be read; the log gets one line. `upscaler = fsr3` still needs the list.
- The mod's `d3d11.dll` now exports everything the system's `d3d11.dll` does, so overlays and capture tools that look up functions through the game's copy now find them.
- Looking up the sharper texture samplers is faster: about 26 to 39 ns a call in the mod's test, down from about 100 ns.
- Each different failure is logged once, and the line that says the mod stopped gives the reason.
- The toggle key only works while the game is the window in front.

### Added

- The log names the graphics driver, for example `upscaler: FSR 3.1.6 on AMD Radeon RX 7800 XT, driver 32.0.31021.1015`.
- The log shows the video memory FSR uses and the mod's own textures, for example `upscaler: FSR 3.1.6 uses 151 MB of video memory, plus 65 MB for the mod's own textures`.
- The 10-second timing line splits the mod's CPU time into recording FSR's commands, flush, submit and waiting for the GPU, and counts the game's DirectX calls that pass through the mod. Waiting for the GPU is the game waiting for your graphics card, not work the mod does.

### Fixed

- Hooks are installed even when the game passes no context pointer when it creates its device.
- The mod no longer runs clean-up code while the game is closing, which removes a possible crash or hang at exit.
- Zoom levels narrower than 5 degrees (down to 0.5) are read correctly.

## 1.0.0 - 2026-11-27

First release.

- Replaces the game's FSR 1.0 with AMD FSR 4.1 on Radeon cards that run it, and FSR 3.1 on the rest.
- Uses the game's own FSR levels, sharpening slider and HUD.
- Reads the live field of view, so scopes and binoculars upscale correctly.
- F10 switches between the mod and the game's own FSR 1.0. The key can be changed in `cotw-fsr.ini`.
- A label in the top-right corner names the running upscaler for 3 seconds.
- `upscaler = fsr3` forces FSR 3.1, which is much faster on Radeon RX 7000 cards.
- Sharper texture bias while upscaling, set by `mip_bias_offset`.
- `cotw-fsr.log` records the upscaler, the resolutions, and frame times every 10 seconds. If the mod cannot run, the log says why, and the game runs as if the mod were not there.

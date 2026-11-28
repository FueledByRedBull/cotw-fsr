# Changelog

## 1.0.0 - 2026-11-29

First release.

- Replaces the game's FSR 1.0 with AMD FSR 4.1 on Radeon cards that run it, and FSR 3.1 on the rest.
- Uses the game's own FSR levels, sharpening slider and HUD.
- Reads the live field of view, so scopes and binoculars upscale correctly. Zoom levels as narrow as 0.5 degrees are read correctly.
- F10 switches between the mod and the game's own FSR 1.0. The key can be changed in `cotw-fsr.ini`, and it only works while the game is the window in front.
- A label in the top-right corner names the running upscaler for 3 seconds.
- `upscaler = fsr3` forces FSR 3.1, which is much faster on Radeon RX 7000 cards.
- `upscaler = auto` keeps going when AMD's version list cannot be read, and the log gets one line. `upscaler = fsr3` needs the list.
- FSR 3.1 gets the game's colour as linear light, which is what it expects, so fine bright detail against dark (thin branches against sky, distant grass, fences) keeps its brightness. This applies to all GeForce and Intel cards, older Radeons, and `upscaler = fsr3`. On a card without "relaxed format casting" the log says so in one line and FSR 3.1 takes the colour as the game gives it.
- FSR gets the exposure value it asks for (1.0, since the game's colour is already exposed).
- Sharper texture bias while upscaling, set by `mip_bias_offset`. Looking up the sharper texture samplers costs about 26 to 39 ns a call.
- The mod's `d3d11.dll` exports everything the system's `d3d11.dll` does, so overlays and capture tools that look up functions through the game's copy find them.
- `cotw-fsr.log` records the upscaler, the graphics driver, the resolutions, and the video memory FSR uses plus the mod's own textures, for example `upscaler: FSR 3.1.6 uses 151 MB of video memory, plus 65 MB for the mod's own textures`.
- Every 10 seconds the log gives a timing line: frame times, the mod's CPU time split into recording FSR's commands, flush, submit and waiting for the GPU, and the count of the game's DirectX calls that pass through the mod. Waiting for the GPU is the game waiting for your graphics card, not work the mod does.
- If the mod cannot run, the log says why, once for each different failure, and the game runs as if the mod were not there.

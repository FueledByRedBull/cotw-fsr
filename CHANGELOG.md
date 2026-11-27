# Changelog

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

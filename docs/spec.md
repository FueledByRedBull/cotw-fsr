# COTW FSR: spec

An upscaling mod for theHunter: Call of the Wild (PC, DirectX 11). It puts AMD's temporal upscaler where the game's FSR 1.0 runs: FSR 4.1 on Radeon cards that run it (RX 7000 and newer; RX 6000 per AMD's 2.4.0 notes, untested), FSR 3.1 on everything else, including Nvidia GTX cards.

## What the player gets

- Install: drop `d3d11.dll`, the two AMD DLLs and `cotw-fsr.ini` into the game folder. Uninstall: remove them. Nothing in the game's own files changes.
- In the game's menu, set anti-aliasing to TAA and pick an FSR level. The mod uses the game's own render resolution for that level:

  | Game's FSR level | Scale | FSR name |
  |---|---|---|
  | Ultra Quality | 1.3x | (between Native AA and Quality) |
  | Quality | 1.5x | Quality |
  | Balanced | 1.7x | Balanced |
  | Performance | 2.0x | Performance |

- The game's sharpness slider keeps working.
- The HUD stays at full resolution: it is drawn after the upscaler.
- `cotw-fsr.ini`:
  - `upscaler = auto | fsr3`: auto uses the newest the card runs; fsr3 forces FSR 3.1.
  - `toggle_key`: turns the mod off and on while playing, to compare with the game's own FSR 1.0. It acts only while the game's window is in front. Default F10.
  - `flip_jitter_y`: flips the direction of the vertical jitter, for a picture that wobbles when standing still. Default false.
  - `mip_bias_offset`: extra texture sharpness, from -2.0 to 0.0, added to the game's own bias while the mod upscales. Default -1.0; 0.0 adds nothing.
- A label in the top-right corner names the upscaler for 3 seconds after the first upscale, after each toggle and after a stand-down.
- `cotw-fsr.log` names the upscaler with the graphics card and driver, the video memory FSR uses plus the mod's own textures, and every 10 seconds the frame times and what the mod costs.
- If the mod cannot run, the game runs as if it were not there, and `cotw-fsr.log` says why. This covers:
  - no DirectX 12;
  - the AMD DLLs are missing;
  - a game update changed the shaders it looks for;
  - TAA is not on;
  - the game's FSR level is set to off;
  - the upscaler failed on three frames in a row.

## How it works

- The game's TAA resolve is skipped, so the frame keeps the game's own jitter.
- At the game's EASU draw, the mod runs FSR instead. Its inputs:
  - the tonemapped colour EASU would have read;
  - the main depth buffer;
  - the game's high-precision velocity texture;
  - the game's jitter;
  - an exposure of 1.0, since the colour is already exposed and tonemapped;
  - the depth range and the vertical field of view, read from the game's own constants.
- The game's colour is gamma-encoded 8-bit. FSR 3.1 filters its input as linear light, so for FSR 3.1 the mod has FSR read the colour as sRGB (decoded to linear), write linear colour, and encodes that back to 8 bits. FSR 4 takes the encoded colour as it is. A card that cannot do the sRGB read keeps FSR 3.1 on the encoded colour, and the log says so.
- FSR writes into the texture EASU would have written. The game's RCAS then sharpens it into the back buffer and the UI draws on top, as normal.
- FSR runs on the mod's own DirectX 12 device, with textures and a fence shared with the game's DirectX 11 device.

## Not in scope

- Frame generation.
- XeSS (possible later on the same inputs).
- Native AA (no upscale), FSR Ultra Performance, and resolutions the game's menu does not offer.

## Done when

1. In single player at 1440p, on the Quality level, the mod runs 30 minutes with no crash, the HUD is sharp, and the log names the upscaler that ran.
2. Grass, foliage and running animals show no ghost trails worse than the game's own TAA, judged side by side with the toggle key.
3. A GeForce GTX 1650 Ti laptop runs it with FSR 3.1.
4. The toggle key gives the game's own picture back.
5. The tests pass (`ctest` in `build`).

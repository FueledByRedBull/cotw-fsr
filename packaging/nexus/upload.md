# Nexus Mods upload

The text for each field of the Nexus Mods upload form. The long description is in [description.bbcode](description.bbcode); paste it into the description box as it is.

## Mod page

| Field | Value |
|---|---|
| Game | theHunter: Call of the Wild |
| Mod name | COTW FSR - AMD FSR 4.1 and FSR 3.1 Upscaling |
| Version | 1.0.0 |
| Language | English |
| Category | Visuals and Graphics |
| Author or team name | FueledByRedBull |
| Tags | graphics or visual tags from the form's list. Not Textures (the mod adds none) and not Performance Optimization (it costs more GPU time than the game's FSR 1.0). |
| Generative AI usage | Mod Content: AI-Generated (AI wrote most of the code). Media: AI-Generated (the page text). |
| Adult content | No |

Brief overview (the summary shown in search results):

> Replaces the game's FSR 1.0 with AMD FSR 4.1 or FSR 3.1 temporal upscaling. Keeps the game's FSR levels, sharpening and HUD. F10 switches back to compare.

Requirements: none outside the game. Note in the requirements box: "Windows 10 or 11 and a DirectX 12 graphics card. In game: Anti-aliasing on TAA and an FSR level."

## Permissions and credits

- Credits: "AMD FidelityFX SDK DLLs by Advanced Micro Devices, Inc., redistributed unmodified under AMD's licence (included)."
- Asset use: the AMD DLLs may be redistributed only with AMD's licence text, so other mods that bundle them must include `AMD-FSR-LICENSE.txt`.
- The mod's own code is under the MIT licence.

## Files tab

| Field | Value |
|---|---|
| File | `build/package/COTW-FSR-1.0.0.zip`, made by `cpack -C Release --config build/CPackConfig.cmake` |
| File name | COTW FSR |
| Version | 1.0.0 |
| Category | Main files |
| Description | Copy the four files named in INSTALL.txt into the game folder, next to theHunterCotW_F.exe. |
| Mod manager download | Off: the files go in the game folder, so a manual install is the tested path. |

Changelog for 1.0.0: "First release." The full list is in [CHANGELOG.md](../../CHANGELOG.md).

## Images

Nexus shows the first image as the mod's thumbnail (1920x1080 recommended; the optional header is 1300x372). Take them in game with the mod on and off (F10), from the same spot, after the top-right label has gone (3 seconds):

1. The same scene with the game's FSR 1.0 and with the mod, at the same FSR level, as a before/after pair with the form's "Add comparison" button. Grass, fur or a fence line show the difference best.
2. A view through a scope or binoculars with the mod on.
3. The top-right label, cropped.

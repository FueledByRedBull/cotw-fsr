# Recon tools

For re-checking the game after an update. They only read the game's files; copy the exe and shader bundle somewhere else first.

- `bundle_extract.py <Shaders_F.shader_bundle> <outdir> [name-regex]`: lists all shaders to `shader_list.tsv` and extracts the matching DXBC blobs.
- `disasm.py <file.dxbc>...`: writes a `.asm` next to each blob (uses the system `d3dcompiler_47.dll`).
- `xref.py <exe> <hexVA | str:Literal>...`: code that references an address or string, with the containing function from `.pdata`.
- `va.py <exe> s:|f:|q:|d:<hexVA>[:n]`: strings, floats, qwords or dwords at an address.
- `settings_dump.py <copy of settings_adf>`: the game's settings (AA 50, FSR 167, TAA sharpness 197).
- `Decomp.java`: decompile one function in about 15 s, with no auto-analysis. Import once:

  ```
  analyzeHeadless <projdir> hunter -import theHunterCotW_F.exe -noanalysis
  ```

  then for each run:

  ```
  analyzeHeadless <projdir> hunter -process theHunterCotW_F.exe -noanalysis -readOnly -scriptPath <this folder> -postScript Decomp.java <outfile> <hexaddr>...
  ```

  Ghidra 12.1.3 is at `C:\tools\ghidra_12.1.3_PUBLIC`; set `JAVA_HOME=C:\tools\jdk-21.0.12.1+1`.

Python is `py -3.12`, with `pefile` and `numpy`.

## RenderDoc captures (`renderdoc/`)

These run inside RenderDoc's own Python (3.8). Pass inputs through environment variables, then run `qrenderdoc.exe --python <script>`; each script writes `RD_OUT` and exits.

- `bundle_sums.py <bundle> <out.tsv>` (normal Python): DXBC checksum to shader name for the whole bundle. `annotate.py <sums.tsv> <in> <out>` puts names in place of checksums.
- `dump_actions.py`: textures and the action list (`RD_CAP`, `RD_OUT`).
- `passes.py`: every non-indexed draw and direct dispatch with shaders, inputs and outputs.
- `chunks.py`: API calls with parameters in `RD_RANGE=lo,hi`; with `RD_MODE=ctx`, which device context recorded which events.
- `facts.py`: shaders bound, clears, the TAA/EASU/RCAS/velocity passes with formats and constants, depth state and sampler mip bias (`RD_SUMS` = the tsv). Dumps the TAA inputs as raw files next to `RD_OUT`.
- `vel.py <velocity.raw> <depth.raw> <w> <h>` (normal Python): velocity statistics split by depth.
- `fov.py`: the vertical field of view from ViewProj in the buffer bound to VS cb0 at the TAA draw, in both matrix layouts (`RD_SUMS` = the tsv; `RD_ALL=1` searches every bound constant buffer).
- `findcam.py`: every perspective matrix at the render target's aspect in any draw's vertex-shader constants, with event, slot, buffer and register.

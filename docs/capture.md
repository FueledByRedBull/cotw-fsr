# Taking the RenderDoc captures

Capture the game without the mod: there is no `d3d11.dll` in the game folder yet.

## In the game, before capturing

1. Graphics settings: anti-aliasing on TAA, FSR on Quality.
2. Load a reserve in single player.

## In RenderDoc

1. Launch Application tab:
   - Executable: `C:\Program Files (x86)\Steam\steamapps\common\theHunterCotW\theHunterCotW_F.exe`
   - Working directory: `C:\Program Files (x86)\Steam\steamapps\common\theHunterCotW`
2. Under Capture Options, tick **Capture all Cmd Lists**. If the game records draw lists before a frame starts, a capture without it misses them.
3. Have Steam running, then click Launch. A small RenderDoc overlay appears at the top left of the game.
4. The game folder needs a `steam_appid.txt` containing `518790`. Without it, the game quits a second after RenderDoc starts it and Steam opens a fresh copy that RenderDoc is not attached to. Delete the file when you are done capturing.
5. Take three captures with F12 (or Print Screen):
   1. **Still:** standing still in tall grass, with trees and, if you can, an animal in view.
   2. **Turning:** turning the camera slowly.
   3. **Scope:** aiming down a scope at something.
6. Each capture shows up as a thumbnail in the RenderDoc window that opened for the game. Right-click each one, choose Save, and save it into `D:\Hunter COTW\captures\` as `still.rdc`, `turning.rdc` and `scope.rdc`. (File > Save Capture As stays greyed out until a capture is open.)

Claude reads them with RenderDoc's own Python module. Nothing else needs installing.

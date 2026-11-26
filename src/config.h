#pragma once

// cotw-fsr.ini, next to the mod's DLL.
#include <windows.h>

#include <string>
#include <string_view>
#include <vector>

namespace cotw {

enum class UpscalerChoice { Auto, Fsr3 };

struct Config {
  UpscalerChoice upscaler = UpscalerChoice::Auto;  // upscaler = auto | fsr3
  int toggle_key = VK_F10;                         // toggle_key = F10 (a key name, or a virtual-key code like 0x79)
  bool flip_jitter_y = false;                      // flip_jitter_y = false | true
  float mip_bias_offset = -1.0f;                   // mip_bias_offset = -1.0 (added to the game's negative bias)
};

// Parses the ini text. Blank lines, `;` and `#` comments and `[section]` lines are ignored. An unknown key or a bad
// value keeps the default and adds one line to `problems`.
Config parse_config(std::string_view text, std::vector<std::string>& problems);

// Reads cotw-fsr.ini next to the mod's DLL. A missing file gives the defaults and no problem.
Config load_config(std::vector<std::string>& problems);

}  // namespace cotw

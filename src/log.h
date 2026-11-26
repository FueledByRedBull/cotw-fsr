#pragma once

#include <string>

namespace cotw {

// The folder, with a trailing backslash, of the module this code is linked into: the mod's d3d11.dll in the game, the
// exe in the tests. Empty if it cannot be found.
std::wstring module_folder();

}  // namespace cotw

// One log file, cotw-fsr.log, next to the mod's DLL (the game's folder). Started fresh each run.
namespace cotw::log {

void write(const char* fmt, ...);

}  // namespace cotw::log

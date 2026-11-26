#pragma once

#include <d3d11.h>

namespace cotw::hooks {

// Called from the proxy's D3D11CreateDevice for each device made through it. Patches the device's and the
// immediate context's function tables once per kind of device. The hooks follow the first device, and move to
// another one only when it draws the game's TAA or EASU shader. Reads cotw-fsr.ini at the first call.
void install(ID3D11Device* device, ID3D11DeviceContext* context);

}  // namespace cotw::hooks

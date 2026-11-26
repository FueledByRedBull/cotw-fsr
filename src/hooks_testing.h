#pragma once
// For tests that link the hooks directly (cotw_hooks); the mod itself never calls these.

#include <d3d11.h>

namespace cotw::hooks::testing {

// Treats `ps` as the game's TAA resolve shader (taa = true) or its FSR 1.0 EASU shader. The real ones are recognized
// by bytecode hash, which a test shader cannot match.
void register_shader(ID3D11PixelShader* ps, bool taa);

// A sampler the game creates with a negative mip bias carries, under this private-data GUID, a twin with the mod's
// extra bias. PSSetSamplers binds the twin instead while the mod upscales.
// {6F1C2A8E-3B4D-4E5F-9A0B-7C8D9E0F1A2B}
inline constexpr GUID kSharperSampler = {0x6f1c2a8e, 0x3b4d, 0x4e5f, {0x9a, 0x0b, 0x7c, 0x8d, 0x9e, 0x0f, 0x1a, 0x2b}};

}  // namespace cotw::hooks::testing

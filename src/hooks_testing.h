#pragma once
// For tests that link the hooks directly (cotw_hooks); the mod itself never calls these.

#include <d3d11.h>

#include <string>

namespace cotw::hooks::testing {

// Treats `ps` as the game's TAA resolve shader (taa = true) or its FSR 1.0 EASU shader. The real ones are recognized
// by bytecode hash, which a test shader cannot match.
void register_shader(ID3D11PixelShader* ps, bool taa);

// How long the FSR label stays once shown (3 s in the mod). Applies to the next show.
void set_label_seconds(double seconds);

// Makes a showing label due to hide at the next EASU pass, as if its time had run out.
void hide_label_now();

// The label text drawn at the last EASU pass, or empty when no label was drawn.
const std::string& shown_label();

// How often the log gets a frame-time line (10 s in the mod). 0: at the next TAA draw.
void set_timing_seconds(double seconds);

// Replaces the toggle key's state (GetAsyncKeyState in the mod) and the check that a window of this process is in
// front (GetForegroundWindow), so a test presses the key without the real keyboard. Null puts the real one back.
void set_toggle_input(bool (*key_down)(int vk), bool (*in_front)());

// A sampler the game creates with a negative mip bias carries, under this private-data GUID, a twin with the mod's
// extra bias. PSSetSamplers binds the twin instead while the mod upscales.
// {6F1C2A8E-3B4D-4E5F-9A0B-7C8D9E0F1A2B}
inline constexpr GUID kSharperSampler = {0x6f1c2a8e, 0x3b4d, 0x4e5f, {0x9a, 0x0b, 0x7c, 0x8d, 0x9e, 0x0f, 0x1a, 0x2b}};

}  // namespace cotw::hooks::testing

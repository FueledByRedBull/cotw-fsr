#pragma once

// A short line of text in the top-right corner of the upscaled picture, so the player can see which FSR is running.
#include <d3d11.h>
#include <wrl/client.h>

#include <string>

namespace cotw {

class Label {
 public:
  // Copies `text`, white on a dark box, into the top-right corner of `target` (an R8G8B8A8 texture). The text is drawn
  // with GDI once per text and target height. Before the game's HUD, so menus and the HUD stay on top.
  bool draw(ID3D11DeviceContext* ctx, ID3D11Texture2D* target, const std::string& text, std::string& why);

 private:
  bool make(ID3D11Device* dev, const std::string& text, unsigned target_h, std::string& why);

  Microsoft::WRL::ComPtr<ID3D11Texture2D> tex_;
  std::string text_;
  unsigned target_h_ = 0;
  unsigned w_ = 0, h_ = 0;
};

}  // namespace cotw

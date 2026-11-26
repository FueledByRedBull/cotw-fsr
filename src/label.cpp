#include "label.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <vector>

namespace cotw {

namespace {

bool is_rgba8(DXGI_FORMAT f) { return f >= DXGI_FORMAT_R8G8B8A8_TYPELESS && f <= DXGI_FORMAT_R8G8B8A8_SINT; }

std::string failed(const char* what, unsigned long code) {
  char buf[128];
  std::snprintf(buf, sizeof buf, "%s failed (0x%08lX)", what, code);
  return buf;
}

// Owns the GDI objects for one rasterization.
struct Gdi {
  HDC dc = nullptr;
  HFONT font = nullptr;
  HBITMAP bitmap = nullptr;
  ~Gdi() {
    if (dc) DeleteDC(dc);
    if (font) DeleteObject(font);
    if (bitmap) DeleteObject(bitmap);
  }
};

}  // namespace

bool Label::make(ID3D11Device* dev, const std::string& text, unsigned target_h, std::string& why) {
  tex_.Reset();
  const int font_px = std::max(14, static_cast<int>(target_h / 48));  // 30 px at 1440p, 22 px at 1080p
  const int pad = font_px / 3;

  Gdi g;
  g.dc = CreateCompatibleDC(nullptr);
  g.font = CreateFontW(-font_px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  if (!g.dc || !g.font) return why = "cannot make the label's font", false;
  SelectObject(g.dc, g.font);
  SIZE size{};
  if (!GetTextExtentPoint32A(g.dc, text.c_str(), static_cast<int>(text.size()), &size))
    return why = "cannot measure the label's text", false;
  const int w = size.cx + 2 * pad, h = size.cy + pad;

  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = -h;  // top-down rows
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  g.bitmap = CreateDIBSection(g.dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!g.bitmap || !bits) return why = "cannot make the label's bitmap", false;
  SelectObject(g.dc, g.bitmap);
  SelectObject(g.dc, g.font);
  const RECT all{0, 0, w, h};
  HBRUSH box = CreateSolidBrush(RGB(24, 24, 24));
  FillRect(g.dc, &all, box);
  DeleteObject(box);
  SetBkMode(g.dc, TRANSPARENT);
  SetTextColor(g.dc, RGB(255, 255, 255));
  TextOutA(g.dc, pad, pad / 2, text.c_str(), static_cast<int>(text.size()));
  GdiFlush();

  // GDI writes BGRx with no alpha; the target wants RGBA, opaque.
  std::vector<unsigned> rgba(static_cast<size_t>(w) * h);
  const auto* src = static_cast<const unsigned*>(bits);
  for (size_t i = 0; i < rgba.size(); ++i) {
    const unsigned p = src[i];
    rgba[i] = (p >> 16 & 0xFF) | (p & 0xFF00) | (p & 0xFF) << 16 | 0xFF000000u;
  }

  D3D11_TEXTURE2D_DESC d{};
  d.Width = static_cast<UINT>(w);
  d.Height = static_cast<UINT>(h);
  d.MipLevels = 1;
  d.ArraySize = 1;
  d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  d.SampleDesc.Count = 1;
  d.Usage = D3D11_USAGE_IMMUTABLE;
  d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  const D3D11_SUBRESOURCE_DATA init{rgba.data(), static_cast<UINT>(w * 4), 0};
  const HRESULT hr = dev->CreateTexture2D(&d, &init, &tex_);
  if (FAILED(hr)) return why = failed("CreateTexture2D (label)", static_cast<unsigned long>(hr)), false;
  w_ = static_cast<unsigned>(w);
  h_ = static_cast<unsigned>(h);
  text_ = text;
  target_h_ = target_h;
  return true;
}

bool Label::draw(ID3D11DeviceContext* ctx, ID3D11Texture2D* target, const std::string& text, std::string& why) {
  D3D11_TEXTURE2D_DESC td{};
  target->GetDesc(&td);
  if (!is_rgba8(td.Format) || td.SampleDesc.Count != 1) return why = "the picture is not an R8G8B8A8 texture", false;
  if (!tex_ || text != text_ || td.Height != target_h_) {
    Microsoft::WRL::ComPtr<ID3D11Device> dev;
    ctx->GetDevice(&dev);
    if (!make(dev.Get(), text, td.Height, why)) return false;
  }
  const unsigned margin = h_ / 2;
  if (w_ + 2 * margin > td.Width || h_ + 2 * margin > td.Height) return true;  // too small a picture to label
  ctx->CopySubresourceRegion(target, 0, td.Width - w_ - margin, margin, 0, tex_.Get(), 0, nullptr);
  return true;
}

}  // namespace cotw

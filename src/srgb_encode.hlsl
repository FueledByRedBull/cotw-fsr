// Encodes FSR's linear output (R16G16B16A16_FLOAT) with the exact sRGB curve into the R8G8B8A8_UNORM texture shared
// with the game's device, so 8-bit colour that went in comes back as it was. Alpha passes through. Dispatched in 8x8
// groups over the display size.
Texture2D<float4> g_linear : register(t0);
RWTexture2D<unorm float4> g_out : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  uint w, h;
  g_out.GetDimensions(w, h);
  if (id.x >= w || id.y >= h) return;
  const float4 c = g_linear.Load(int3(id.xy, 0));
  const float3 l = saturate(c.rgb);
  g_out[id.xy] = float4(l <= 0.0031308 ? l * 12.92 : 1.055 * pow(l, 1.0 / 2.4) - 0.055, c.a);
}

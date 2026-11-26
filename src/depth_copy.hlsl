// Copies the depth plane of the game's D32S8 depth (read through its R32_FLOAT_X8X24 view) into the R32_FLOAT
// texture shared with the D3D12 device. Dispatched in 8x8 groups over the render size.
Texture2D<float> g_depth : register(t0);
RWTexture2D<float> g_out : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  uint w, h;
  g_out.GetDimensions(w, h);
  if (id.x < w && id.y < h) g_out[id.xy] = g_depth.Load(int3(id.xy, 0));
}

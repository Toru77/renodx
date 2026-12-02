// Frame generation M4a: the game's depth (any SRV view: R24_UNORM_X8, R32_FLOAT, R32_FLOAT_X8X24) copied into an
// R32_FLOAT texture, the depth format D3D11 can share with the presenter's D3D12 device.
Texture2D<float> depth_source : register(t0);
RWTexture2D<float> depth_output : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint width;
  uint height;
  depth_output.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  depth_output[id.xy] = depth_source.Load(int3(id.xy, 0));
}

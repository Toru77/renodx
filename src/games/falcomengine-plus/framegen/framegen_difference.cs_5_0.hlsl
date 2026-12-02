// Frame generation M12 (debug): |frame - HUD-less| x8 for the "Difference" presenter view. Black where the HUD-less image
// matches the frame; only the UI should light up. Any lit world pixel is one the backends treat as UI.
Texture2D<float4> frame_source : register(t0);
Texture2D<float4> hudless_source : register(t1);
RWTexture2D<float4> difference_output : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint width;
  uint height;
  difference_output.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  const float3 difference = abs(frame_source.Load(int3(id.xy, 0)).rgb - hudless_source.Load(int3(id.xy, 0)).rgb);
  difference_output[id.xy] = float4(saturate(difference * 8.f), 1.f);
}

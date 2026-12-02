// Frame generation M13: DLSS-G's UI colour and alpha (kBufferTypeUIColorAndAlpha), extracted the way FSR FG extracts UI
// from its HUD-less input: a pixel is UI where this frame differs from its HUD-less image. UI pixels carry the frame's
// colour with alpha 1, others are 0, so Final = UI.rgb + (1 - UI.a) * HUD-less holds (premultiplied, NVIDIA's DLSS-G guide).
// Values stay in the back buffer's encoding (PQ or sRGB); the threshold is a few 10-bit codes.
Texture2D<float4> frame_source : register(t0);
Texture2D<float4> hudless_source : register(t1);
RWTexture2D<float4> ui_output : register(u0);

static const float UI_THRESHOLD = 4.f / 1023.f;

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint width;
  uint height;
  ui_output.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  const float3 frame = frame_source.Load(int3(id.xy, 0)).rgb;
  const bool is_ui = any(abs(frame - hudless_source.Load(int3(id.xy, 0)).rgb) > UI_THRESHOLD);
  ui_output[id.xy] = (is_ui ? float4(frame, 1.f) : float4(0.f, 0.f, 0.f, 0.f));
}

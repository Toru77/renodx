Texture2D<float4> frame_copy : register(t0);
Texture2D<float4> hudless_source : register(t1);
RWTexture2D<float> ui_alpha_output : register(u0);

static const float UI_THRESHOLD = 4.f / 1023.f;

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID) {
  uint width;
  uint height;
  ui_alpha_output.GetDimensions(width, height);
  if (dispatch_id.x >= width || dispatch_id.y >= height) return;

  const int3 coord = int3(dispatch_id.xy, 0);
  const float4 frame = frame_copy.Load(coord);
  const bool is_ui = any(abs(frame.rgb - hudless_source.Load(coord).rgb) > UI_THRESHOLD);
  ui_alpha_output[dispatch_id.xy] = is_ui ? 1.f : 0.f;
}

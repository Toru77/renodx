cbuffer MaskParameters : register(b0) {
  uint show_mask;
};

Texture2D<float4> frame_copy : register(t0);
Texture2D<float4> hudless_source : register(t1);
Texture2D<float4> old_ui_source : register(t2);
RWTexture2D<float> ui_alpha_output : register(u0);
RWTexture2D<float4> mask_view_output : register(u1);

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

  if (show_mask == 0u) return;
  const bool old_is_ui = old_ui_source.Load(coord).a > 0.5f;
  float4 view = frame * 0.25f;
  if (is_ui) view.r += 1.f;
  if (old_is_ui) view.g += 1.f;
  mask_view_output[dispatch_id.xy] = view;
}

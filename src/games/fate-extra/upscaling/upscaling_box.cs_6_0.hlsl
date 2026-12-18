cbuffer BoxParameters : register(b0)
{
    float jitter_x;
    float jitter_y;
    float stability;
    uint history_valid;
};

Texture2D<float4> color_texture : register(t0);
Texture2D<float2> motion_texture : register(t1);
Texture2D<float> scene_depth_texture : register(t2);
Texture2D<float4> class_texture : register(t3);
Texture2D<float4> previous_box_min_texture : register(t4);
Texture2D<float4> previous_box_max_texture : register(t5);
RWTexture2D<float4> box_min_texture : register(u0);
RWTexture2D<float4> box_max_texture : register(u1);

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID)
{
    uint2 render_size;
    class_texture.GetDimensions(render_size.x, render_size.y);
    if (any(dispatch_id.xy >= render_size)) return;

    const int2 centre_pixel = int2(floor(float2(dispatch_id.xy) + 0.5f + float2(jitter_x, jitter_y)));
    const int2 last_pixel = int2(render_size) - int2(1, 1);
    const int2 centre_clamped = min(max(centre_pixel, int2(0, 0)), last_pixel);

    const float3 centre_color = color_texture.Load(int3(centre_clamped, 0)).rgb;
    float3 box_min = float3(
        centre_color.r + 2.f * centre_color.g + centre_color.b,
        2.f * (centre_color.r - centre_color.b),
        2.f * centre_color.g - centre_color.r - centre_color.b);
    float3 box_max = box_min;

    int2 closest_pixel = centre_clamped;
    float closest_depth = scene_depth_texture.Load(int3(centre_clamped, 0));
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            const int2 pixel = min(max(centre_pixel + int2(dx, dy), int2(0, 0)), last_pixel);
            const float3 sample_color = color_texture.Load(int3(pixel, 0)).rgb;
            const float3 ycocg = float3(
                sample_color.r + 2.f * sample_color.g + sample_color.b,
                2.f * (sample_color.r - sample_color.b),
                2.f * sample_color.g - sample_color.r - sample_color.b);
            box_min = min(box_min, ycocg);
            box_max = max(box_max, ycocg);
            const float depth = scene_depth_texture.Load(int3(pixel, 0));
            if (depth > closest_depth) {
                closest_depth = depth;
                closest_pixel = pixel;
            }
        }
    }

    const float2 motion = motion_texture.Load(int3(closest_pixel, 0));
    const float2 previous_position = float2(dispatch_id.xy) + 0.5f + motion;
    const bool inside_view = all(previous_position >= 0.f) && all(previous_position < float2(render_size));
    if (history_valid != 0u && inside_view) {
        const bool lost = class_texture.Load(int3(centre_clamped, 0)).g > 0.f;
        if (!lost) {
            const int2 previous_pixel = int2(floor(previous_position));
            const float3 previous_min = previous_box_min_texture.Load(int3(previous_pixel, 0)).rgb;
            const float3 previous_max = previous_box_max_texture.Load(int3(previous_pixel, 0)).rgb;
            box_min = min(box_min, lerp(box_min, previous_min, stability));
            box_max = max(box_max, lerp(box_max, previous_max, stability));
        }
    }

    box_min_texture[dispatch_id.xy] = float4(box_min, 0.f);
    box_max_texture[dispatch_id.xy] = float4(box_max, 0.f);
}

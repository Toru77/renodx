cbuffer ComposeParameters : register(b0)
{
    uint show_mask;
    uint clamp_enabled;
    float clamp_strength;
    float jitter_x;
    float jitter_y;
    float stability;
};

Texture2D<float4> upscaled_texture : register(t0);
Texture2D<float4> class_texture : register(t1);
Texture2D<float4> color_texture : register(t2);
Texture2D<float4> box_min_texture : register(t3);
Texture2D<float4> box_max_texture : register(t4);
RWTexture2D<float4> output_texture : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID)
{
    uint2 output_size;
    upscaled_texture.GetDimensions(output_size.x, output_size.y);
    if (any(dispatch_id.xy >= output_size)) return;

    float3 color = upscaled_texture.Load(int3(dispatch_id.xy, 0)).rgb;
    uint2 render_size;
    class_texture.GetDimensions(render_size.x, render_size.y);
    const float2 render_position = (float2(dispatch_id.xy) + 0.5f)
                                 * float2(render_size) / float2(output_size);

    if (clamp_enabled != 0u) {
        const float2 input_position = render_position + float2(jitter_x, jitter_y);
        const int2 centre_pixel = int2(floor(input_position));
        const int2 last_pixel = int2(render_size) - int2(1, 1);
        bool has_classes = false;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int2 pixel = min(max(centre_pixel + int2(dx, dy), int2(0, 0)), last_pixel);
                const float3 classes = class_texture.Load(int3(pixel, 0)).rgb;
                if (classes.r > 0.f || classes.g > 0.f || classes.b > 0.f) {
                    has_classes = true;
                }
            }
        }

        if (has_classes) {
            const int2 centre_clamped = min(max(centre_pixel, int2(0, 0)), last_pixel);
            const float3 centre_color = color_texture.Load(int3(centre_clamped, 0)).rgb;
            float3 box_min = float3(
                centre_color.r + 2.f * centre_color.g + centre_color.b,
                2.f * (centre_color.r - centre_color.b),
                2.f * centre_color.g - centre_color.r - centre_color.b);
            float3 box_max = box_min;
            const float2 offset = input_position - (float2(centre_pixel) + 0.5f);
            const float radius = 1.51f - 0.21f * (float(output_size.x) / float(render_size.x) - 1.f);
            const float radius_squared = radius * radius;
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    const float2 delta = offset - float2(dx, dy);
                    if (dot(delta, delta) >= radius_squared) continue;
                    const int2 pixel = min(max(centre_pixel + int2(dx, dy), int2(0, 0)), last_pixel);
                    const float3 sample_color = color_texture.Load(int3(pixel, 0)).rgb;
                    const float3 ycocg = float3(
                        sample_color.r + 2.f * sample_color.g + sample_color.b,
                        2.f * (sample_color.r - sample_color.b),
                        2.f * sample_color.g - sample_color.r - sample_color.b);
                    box_min = min(box_min, ycocg);
                    box_max = max(box_max, ycocg);
                }
            }
            if (stability > 0.f) {
                const int2 stored_pixel = min(max(int2(floor(render_position)), int2(0, 0)), last_pixel);
                box_min = min(box_min, box_min_texture.Load(int3(stored_pixel, 0)).rgb);
                box_max = max(box_max, box_max_texture.Load(int3(stored_pixel, 0)).rgb);
            }
            const float3 upscaled_ycocg = float3(
                color.r + 2.f * color.g + color.b,
                2.f * (color.r - color.b),
                2.f * color.g - color.r - color.b);
            const float3 clamped_ycocg = clamp(upscaled_ycocg, box_min, box_max);
            const float3 clamped_color = max(float3(
                (clamped_ycocg.x + clamped_ycocg.y - clamped_ycocg.z) * 0.25f,
                (clamped_ycocg.x + clamped_ycocg.z) * 0.25f,
                (clamped_ycocg.x - clamped_ycocg.y - clamped_ycocg.z) * 0.25f), 0.f);
            color = lerp(color, clamped_color, clamp_strength);
        }
    }

    if (show_mask != 0u) {
        const uint2 render_pixel = min(uint2(floor(render_position)), render_size - uint2(1, 1));
        const float3 classes = class_texture.Load(int3(render_pixel, 0)).rgb;
        const float luma = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
        color = lerp(color, classes * max(luma, 0.1f), 0.6f);
    }
    output_texture[dispatch_id.xy] = float4(color, output_texture[dispatch_id.xy].a);
}

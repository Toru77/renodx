cbuffer ComposeParameters : register(b0)
{
    uint show_mask;
};

Texture2D<float4> upscaled_texture : register(t0);
Texture2D<float4> class_texture : register(t1);
RWTexture2D<float4> output_texture : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID)
{
    uint2 output_size;
    upscaled_texture.GetDimensions(output_size.x, output_size.y);
    if (any(dispatch_id.xy >= output_size)) return;

    float3 color = upscaled_texture.Load(int3(dispatch_id.xy, 0)).rgb;
    if (show_mask != 0u) {
        uint2 render_size;
        class_texture.GetDimensions(render_size.x, render_size.y);
        const float2 render_position = (float2(dispatch_id.xy) + 0.5f)
                                     * float2(render_size) / float2(output_size);
        const uint2 render_pixel = min(uint2(floor(render_position)), render_size - uint2(1, 1));
        const float3 classes = class_texture.Load(int3(render_pixel, 0)).rgb;
        const float luma = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
        color = lerp(color, classes * max(luma, 0.1f), 0.6f);
    }
    output_texture[dispatch_id.xy] = float4(color, output_texture[dispatch_id.xy].a);
}

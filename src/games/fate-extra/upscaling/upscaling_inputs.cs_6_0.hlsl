cbuffer TaaParameters : register(b0)
{
    float4 taa_parameters[29];
};

cbuffer ViewParameters : register(b1)
{
    float4 view_parameters[149];
};

cbuffer GhostingParameters : register(b2)
{
    uint marked_enabled;
    uint lost_motion_enabled;
    uint history_valid;
    float strength;
};

Texture2D<float> depth_texture : register(t0);
Texture2D<float4> velocity_texture : register(t1);
Texture2D<uint2> stencil_texture : register(t2);
Texture2D<float4> previous_class_texture : register(t3);
RWTexture2D<float2> motion_texture : register(u0);
RWTexture2D<float> scene_depth_texture : register(u1);
RWTexture2D<float> mask_texture : register(u2);
RWTexture2D<float4> class_texture : register(u3);

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID)
{
    const float2 view_size = taa_parameters[27].xy;
    if (any(float2(dispatch_id.xy) >= view_size)) return;

    const float depth = depth_texture.Load(int3(dispatch_id.xy, 0));
    scene_depth_texture[dispatch_id.xy] = depth;

    const float2 current_ndc = (float2(dispatch_id.xy) + 0.5f) / view_size * float2(2.f, -2.f) + float2(-1.f, 1.f);
    const float2 encoded_velocity = velocity_texture.Load(int3(dispatch_id.xy, 0)).xy;

    float2 previous_ndc;
    if (encoded_velocity.x > 0.f) {
        previous_ndc = current_ndc - (encoded_velocity * 4.00801611f - 2.00397754f);
    } else {
        const float3 previous_clip = current_ndc.x * view_parameters[126].xyw
                                   + current_ndc.y * view_parameters[127].xyw
                                   + depth * view_parameters[128].xyw
                                   + view_parameters[129].xyw;
        previous_ndc = previous_clip.xy / previous_clip.z;
    }

    const float2 motion = (previous_ndc - current_ndc) * view_size * float2(0.5f, -0.5f);
    motion_texture[dispatch_id.xy] = motion;

    const bool marked = (stencil_texture.Load(int3(dispatch_id.xy, 0)).y & 8u) != 0u;
    const bool moving = encoded_velocity.x > 0.f;
    const int2 pixel = int2(dispatch_id.xy);
    const int2 last_pixel = int2(view_size) - 1;
    const int2 neighbor_offsets[5] = {
        int2(0, 0), int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)
    };
    bool moving_near = false;
    for (int i = 0; i < 5; ++i) {
        const int2 sample_pixel = clamp(pixel + neighbor_offsets[i], int2(0, 0), last_pixel);
        if (velocity_texture.Load(int3(sample_pixel, 0)).x > 0.f) {
            moving_near = true;
        }
    }

    const float2 previous_position = float2(dispatch_id.xy) + 0.5f + motion;
    const bool inside_view = all(previous_position >= 0.f) && all(previous_position < view_size);
    bool lost = false;
    if (history_valid != 0u && inside_view && !moving_near) {
        const int2 previous_pixel = int2(floor(previous_position));
        lost = previous_class_texture.Load(int3(previous_pixel, 0)).b > 0.f;
    }

    class_texture[dispatch_id.xy] = float4(
        marked ? 1.f : 0.f,
        lost ? 1.f : 0.f,
        moving ? 1.f : 0.f,
        1.f);
    const bool mask_set = (marked && marked_enabled != 0u) || (lost && lost_motion_enabled != 0u);
    mask_texture[dispatch_id.xy] = mask_set ? strength : 0.f;
}

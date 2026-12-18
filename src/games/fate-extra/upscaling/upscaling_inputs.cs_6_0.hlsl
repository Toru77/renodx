cbuffer TaaParameters : register(b0)
{
    float4 taa_parameters[29];
};

cbuffer ViewParameters : register(b1)
{
    float4 view_parameters[149];
};

Texture2D<float> depth_texture : register(t0);
Texture2D<float4> velocity_texture : register(t1);
RWTexture2D<float2> motion_texture : register(u0);
RWTexture2D<float> scene_depth_texture : register(u1);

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

    motion_texture[dispatch_id.xy] = (previous_ndc - current_ndc) * view_size * float2(0.5f, -0.5f);
}

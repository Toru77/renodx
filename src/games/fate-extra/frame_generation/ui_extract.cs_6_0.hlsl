Texture2D<float4> hudless_texture : register(t0);
Texture2D<float4> final_texture : register(t1);
RWTexture2D<float4> ui_color_alpha_texture : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID)
{
    uint width, height;
    ui_color_alpha_texture.GetDimensions(width, height);
    if (any(dispatch_id.xy >= uint2(width, height))) return;

    const float4 hudless = hudless_texture.Load(int3(dispatch_id.xy, 0));
    const float4 final = final_texture.Load(int3(dispatch_id.xy, 0));
    ui_color_alpha_texture[dispatch_id.xy] = any(abs(final.rgb - hudless.rgb) > (1.0 / 512.0))
                                                ? float4(final.rgb, 1.0)
                                                : float4(0.0, 0.0, 0.0, 0.0);
}

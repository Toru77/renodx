Texture2D<float4> upscaled_texture : register(t0);
RWTexture2D<float4> output_texture : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID)
{
    uint2 output_size;
    upscaled_texture.GetDimensions(output_size.x, output_size.y);
    if (any(dispatch_id.xy >= output_size)) return;
    output_texture[dispatch_id.xy] = float4(upscaled_texture.Load(int3(dispatch_id.xy, 0)).rgb, output_texture[dispatch_id.xy].a);
}

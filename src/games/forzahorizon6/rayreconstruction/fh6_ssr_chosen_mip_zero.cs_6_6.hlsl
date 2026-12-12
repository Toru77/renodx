// fh6_ssr_chosen_mip_zero: replaces SSR_FullScreen_FilterRoughChosenMip_Vertical.
// The game's vertical bilateral pass normally writes the final per-pixel reflection blur level
// from its horizontal input; writing zero instead makes every lighting pixel sample reflection
// mip 0 (the raw traced signal), so Ray Reconstruction does the denoising itself.

RWTexture2D<float> g_chosen_mip : register(u0);

cbuffer MipCB : register(b4)
{
    uint4 g_dims;
};

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID)
{
    if (dispatch_id.x >= g_dims.x || dispatch_id.y >= g_dims.y)
    {
        return;
    }

    g_chosen_mip[dispatch_id.xy] = 0.0f;
}

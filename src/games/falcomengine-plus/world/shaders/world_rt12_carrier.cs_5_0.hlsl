// world_rt12_carrier.cs_5_0.hlsl - M4: deform arena vertices (float3, typed R32_FLOAT SRV) into the shared RGBA32_UINT
// carrier for D3D12 (rt12_backend.hpp): vertex v at texel (v % 4096, v / 4096), xyz = asuint, w = 0.
// A44a: the attribute arena (t11, 5 floats per vertex) into the attribute carrier (u1): x = octahedral normal snorm16x2, y/z = asuint(uv), w = 1 when the normal is usable.
// A44b: t12 (sorted by vertex base) gives each character vertex its albedo material + 1, stored in attribute w bits 1..12 (bit 0 stays "normal usable").
Buffer<float> g_arena : register(t10);
Buffer<float> g_attributes : register(t11);
StructuredBuffer<uint4> g_character_materials : register(t12);  // vertex base, end, albedo material + 1
RWTexture2D<uint4> g_carrier : register(u0);
RWTexture2D<uint4> g_attribute_carrier : register(u1);

cbuffer cb_carrier : register(b12)
{
    uint4 g_carrier_params : packoffset(c0);  // x = vertex count, y = g_character_materials entries
};

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint v = id.y * 65535u * 64u + id.x;
    if (v >= g_carrier_params.x) return;
    const uint3 p = uint3(asuint(g_arena[v * 3u]), asuint(g_arena[v * 3u + 1u]), asuint(g_arena[v * 3u + 2u]));
    g_carrier[uint2(v % 4096u, v / 4096u)] = uint4(p, 0u);
    const float3 n = float3(g_attributes[v * 5u], g_attributes[v * 5u + 1u], g_attributes[v * 5u + 2u]);
    const float sum = abs(n.x) + abs(n.y) + abs(n.z);
    uint4 attributes = uint4(0u, asuint(g_attributes[v * 5u + 3u]), asuint(g_attributes[v * 5u + 4u]), 0u);
    if (all(isfinite(n)) && sum > 1e-12) {
        float2 e = n.xy / sum;
        if (n.z < 0.0) e = float2((1.0 - abs(e.y)) * (e.x >= 0.0 ? 1.0 : -1.0), (1.0 - abs(e.x)) * (e.y >= 0.0 ? 1.0 : -1.0));
        const int2 q = int2(round(clamp(e, -1.0, 1.0) * 32767.0));
        attributes.x = (asuint(q.x) & 0xFFFFu) | (asuint(q.y) << 16);
        attributes.w = 1u;
    }
    uint after = 0u;  // first entry whose base is above v
    uint end = g_carrier_params.y;
    [loop] while (after < end)
    {
        const uint middle = (after + end) / 2u;
        if (g_character_materials[middle].x <= v) after = middle + 1u;
        else end = middle;
    }
    if (after != 0u && v < g_character_materials[after - 1u].y) attributes.w |= g_character_materials[after - 1u].z << 1;
    g_attribute_carrier[uint2(v % 4096u, v / 4096u)] = attributes;
}

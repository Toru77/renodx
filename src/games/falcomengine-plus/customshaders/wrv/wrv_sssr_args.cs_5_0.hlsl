// wrv_sssr_args.cs_5_0.hlsl - WRV M3.2 indirect dispatch arguments.
//
// CS 5.0 port of AMD's PrepareIndirectArgs (customshaders/SSR/ShaderLibDX_AMD_SSSR, MIT; see Intersect.hlsl and
// ffx_sssr.h). Turns the classify pass's ray count into the group count the intersect pass dispatches indirectly with
// DispatchIndirect, parks the count in the counter's second word for the intersect early-out, and clears the append
// counter for the next frame.
//
// Inputs: u0 ray counter. Outputs: u0 ray counter, u1 intersect arguments.

RWBuffer<uint> g_ray_counter : register(u0);
RWBuffer<uint> g_intersect_args : register(u1);

[numthreads(1, 1, 1)]
void main()
{
  const uint ray_count = g_ray_counter[0];
  g_intersect_args[0] = (ray_count + 63u) / 64u;
  g_intersect_args[1] = 1u;
  g_intersect_args[2] = 1u;
  g_intersect_args[3] = 0u;
  g_ray_counter[0] = 0u;
  g_ray_counter[1] = ray_count;
}

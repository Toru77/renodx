struct WrvInstance160 {
  uint4 d[10];
};
cbuffer cb_copy : register(b0) {
  uint4 copy_params; // x = dst_slot, y = src_max_elements, z = 0, w = 0
};
cbuffer cb_draw_instance : register(b1) {
  uint4 draw_instance_idx; // Falcom VS_CB[1]: x = instance index, yzw preserved
};
StructuredBuffer<WrvInstance160> g_src_instances : register(t0);
RWStructuredBuffer<WrvInstance160> g_dst_instances : register(u0);
RWByteAddressBuffer g_dst_cb1 : register(u1);

[numthreads(1, 1, 1)]
void main() {
  const uint src_idx = draw_instance_idx.x;
  const uint dst_slot = copy_params.x;
  if (src_idx < copy_params.y) {
    g_dst_instances[dst_slot] = g_src_instances[src_idx];
  }
  g_dst_cb1.Store4(0u, uint4(dst_slot, draw_instance_idx.y, draw_instance_idx.z, draw_instance_idx.w));
}

void main(uint vertex_id : SV_VertexID, out float4 position : SV_Position0) {
  const float2 uv = float2((vertex_id << 1u) & 2u, vertex_id & 2u);
  position = float4(uv * float2(2.f, -2.f) + float2(-1.f, 1.f), 0.f, 1.f);
}

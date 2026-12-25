#pragma once

// Unculled GPU instance capture (Upgrade 2): observes Falcom's cb_instance_cull compute dispatch and keeps the
// unculled instance buffer available for later indirect draws in the same frame. Detection is structural on the bound
// compute views (t4/t5 structured buffers, u0 structured buffer, u1 raw buffer) instead of shader hashes, so it works
// across Sora 1st, Sora 2nd and Kai.

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

namespace falcom_wrv::instance_cull {

struct InstanceCullStats {
  bool detected = false;
  uint64_t dispatches_seen = 0u;
  uint32_t src_instances = 0u;
  uint32_t src_stride = 0u;
  uint64_t last_frame = 0u;
  uint64_t vram_bytes = 0u;
};

struct InstanceCullCapture {
  // AddRef'd SRV of the unculled source instances. For a D3D11_USAGE_DYNAMIC source this points at the reusable
  // DEFAULT snapshot SRV, so it stays valid after the game discards the dynamic buffer later in the frame.
  ID3D11ShaderResourceView* src_instances_srv = nullptr;
  // AddRef'd buffer that originally supplied the unculled instances; also a tracked destruction key.
  ID3D11Buffer* src_instances_buf = nullptr;
  // Borrowed raw buffer keys used to associate the cull dispatch with its indirect draw.
  ID3D11Buffer* dest_instances_buf = nullptr;
  ID3D11Buffer* indirect_arg_buf = nullptr;
  uint32_t max_instances = 0u;
  uint64_t frame = 0u;
};

namespace internal {

inline constexpr uint32_t kSrcStride = 160u;
inline constexpr uint32_t kColliderStride = 32u;
inline constexpr uint32_t kInstancesPerGroup = 1024u;
inline constexpr uint32_t kMaxGroupsX = 64u;

struct State {
  mutable std::shared_mutex mutex;
  InstanceCullCapture capture = {};
  InstanceCullStats stats = {};
  ID3D11Buffer* snapshot_buf = nullptr;
  ID3D11ShaderResourceView* snapshot_srv = nullptr;
  uint32_t snapshot_bytes = 0u;
};

inline State g_state;

template <typename T>
inline void ReleaseCom(T*& object) {
  if (object == nullptr) return;
  object->Release();
  object = nullptr;
}

inline void ReleaseCaptureRefs(InstanceCullCapture& capture) {
  ReleaseCom(capture.src_instances_srv);
  ReleaseCom(capture.src_instances_buf);
  capture.dest_instances_buf = nullptr;
  capture.indirect_arg_buf = nullptr;
  capture.max_instances = 0u;
  capture.frame = 0u;
}

}  // namespace internal

inline bool ObserveDispatch(ID3D11Device* device, ID3D11DeviceContext* ctx, uint64_t frame, uint32_t gx, uint32_t gy,
                            uint32_t gz) {
  if (device == nullptr || ctx == nullptr) return false;
  if (gy != 1u || gz != 1u || gx == 0u || gx > internal::kMaxGroupsX) return false;

  const auto buffer_from_view = [](ID3D11View* view) -> ID3D11Buffer* {
    if (view == nullptr) return nullptr;
    ID3D11Resource* resource = nullptr;
    view->GetResource(&resource);
    if (resource == nullptr) return nullptr;
    D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    resource->GetType(&dimension);
    if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER) {
      resource->Release();
      return nullptr;
    }
    return static_cast<ID3D11Buffer*>(resource);
  };

  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> src_srv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> collider_srv;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> dest_uav;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> args_uav;
  ctx->CSGetShaderResources(4u, 1u, src_srv.GetAddressOf());
  ctx->CSGetShaderResources(5u, 1u, collider_srv.GetAddressOf());
  ctx->CSGetUnorderedAccessViews(0u, 1u, dest_uav.GetAddressOf());
  ctx->CSGetUnorderedAccessViews(1u, 1u, args_uav.GetAddressOf());

  Microsoft::WRL::ComPtr<ID3D11Buffer> src_buf;
  Microsoft::WRL::ComPtr<ID3D11Buffer> collider_buf;
  Microsoft::WRL::ComPtr<ID3D11Buffer> dest_buf;
  Microsoft::WRL::ComPtr<ID3D11Buffer> args_buf;
  src_buf.Attach(buffer_from_view(src_srv.Get()));
  collider_buf.Attach(buffer_from_view(collider_srv.Get()));
  dest_buf.Attach(buffer_from_view(dest_uav.Get()));
  args_buf.Attach(buffer_from_view(args_uav.Get()));

  D3D11_BUFFER_DESC src_desc = {};
  D3D11_BUFFER_DESC collider_desc = {};
  D3D11_BUFFER_DESC dest_desc = {};
  D3D11_BUFFER_DESC args_desc = {};
  bool match = src_buf.Get() != nullptr && collider_buf.Get() != nullptr && dest_buf.Get() != nullptr
      && args_buf.Get() != nullptr;
  if (match) {
    src_buf->GetDesc(&src_desc);
    collider_buf->GetDesc(&collider_desc);
    dest_buf->GetDesc(&dest_desc);
    args_buf->GetDesc(&args_desc);
    D3D11_UNORDERED_ACCESS_VIEW_DESC args_uav_desc = {};
    args_uav->GetDesc(&args_uav_desc);

    const bool structured_src = (src_desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) != 0u
        && src_desc.StructureByteStride == internal::kSrcStride && src_desc.ByteWidth >= internal::kSrcStride;
    const bool structured_collider = (collider_desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) != 0u
        && collider_desc.StructureByteStride == internal::kColliderStride
        && collider_desc.ByteWidth >= internal::kColliderStride;
    const bool structured_dest = (dest_desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) != 0u
        && dest_desc.StructureByteStride == internal::kSrcStride && dest_desc.ByteWidth >= internal::kSrcStride;
    const bool raw_args = (args_desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS) != 0u
        || (args_uav_desc.Buffer.Flags & D3D11_BUFFER_UAV_FLAG_RAW) != 0u;
    match = structured_src && structured_collider && structured_dest && raw_args;
  }

  if (!match) {
    const std::unique_lock lock(internal::g_state.mutex);
    internal::g_state.stats.dispatches_seen += 1u;
    return false;
  }

  const uint32_t src_instances = src_desc.ByteWidth / internal::kSrcStride;
  const uint32_t max_instances = std::min(gx * internal::kInstancesPerGroup, src_instances);
  const bool dynamic_source = src_desc.Usage == D3D11_USAGE_DYNAMIC;

  const auto reject_match = [&]() -> bool {
    InstanceCullCapture old_capture = {};
    {
      const std::unique_lock lock(internal::g_state.mutex);
      internal::g_state.stats.dispatches_seen += 1u;
      internal::g_state.stats.detected = true;
      internal::g_state.stats.src_instances = src_instances;
      internal::g_state.stats.src_stride = internal::kSrcStride;
      internal::g_state.stats.last_frame = frame;
      old_capture = internal::g_state.capture;
      internal::g_state.capture = {};
    }
    internal::ReleaseCaptureRefs(old_capture);
    return false;
  };

  Microsoft::WRL::ComPtr<ID3D11Buffer> snapshot_buf;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> snapshot_srv;
  uint32_t snapshot_capacity = 0u;
  if (dynamic_source) {
    {
      const std::shared_lock lock(internal::g_state.mutex);
      if (internal::g_state.snapshot_buf != nullptr && internal::g_state.snapshot_srv != nullptr
          && internal::g_state.snapshot_bytes >= src_desc.ByteWidth) {
        snapshot_buf = internal::g_state.snapshot_buf;
        snapshot_srv = internal::g_state.snapshot_srv;
        snapshot_capacity = internal::g_state.snapshot_bytes;
      }
    }
    if (snapshot_buf.Get() == nullptr || snapshot_srv.Get() == nullptr) {
      snapshot_capacity = src_desc.ByteWidth;
      D3D11_BUFFER_DESC snapshot_desc = {};
      snapshot_desc.ByteWidth = snapshot_capacity;
      snapshot_desc.Usage = D3D11_USAGE_DEFAULT;
      snapshot_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      snapshot_desc.CPUAccessFlags = 0u;
      snapshot_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      snapshot_desc.StructureByteStride = internal::kSrcStride;
      if (FAILED(device->CreateBuffer(&snapshot_desc, nullptr, snapshot_buf.GetAddressOf()))) {
        return reject_match();
      }
      D3D11_SHADER_RESOURCE_VIEW_DESC snapshot_srv_desc = {};
      snapshot_srv_desc.Format = DXGI_FORMAT_UNKNOWN;
      snapshot_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
      snapshot_srv_desc.Buffer.FirstElement = 0u;
      snapshot_srv_desc.Buffer.NumElements = snapshot_capacity / internal::kSrcStride;
      if (FAILED(device->CreateShaderResourceView(snapshot_buf.Get(), &snapshot_srv_desc,
                                                  snapshot_srv.GetAddressOf()))) {
        return reject_match();
      }
    }
    if (snapshot_capacity == src_desc.ByteWidth) {
      ctx->CopyResource(snapshot_buf.Get(), src_buf.Get());
    } else {
      const D3D11_BOX copy_box = {
          .left = 0u,
          .top = 0u,
          .front = 0u,
          .right = src_desc.ByteWidth,
          .bottom = 1u,
          .back = 1u,
      };
      ctx->CopySubresourceRegion(snapshot_buf.Get(), 0u, 0u, 0u, 0u, src_buf.Get(), 0u, &copy_box);
    }
  }

  ID3D11ShaderResourceView* const source_srv = (dynamic_source ? snapshot_srv.Get() : src_srv.Get());
  InstanceCullCapture next = {
      .src_instances_srv = source_srv,
      .src_instances_buf = src_buf.Get(),
      .dest_instances_buf = dest_buf.Get(),
      .indirect_arg_buf = args_buf.Get(),
      .max_instances = max_instances,
      .frame = frame,
  };
  next.src_instances_srv->AddRef();
  next.src_instances_buf->AddRef();

  InstanceCullCapture replaced_capture = {};
  ID3D11Buffer* replaced_snapshot_buf = nullptr;
  ID3D11ShaderResourceView* replaced_snapshot_srv = nullptr;
  {
    const std::unique_lock lock(internal::g_state.mutex);
    internal::g_state.stats.dispatches_seen += 1u;
    internal::g_state.stats.detected = true;
    internal::g_state.stats.src_instances = src_instances;
    internal::g_state.stats.src_stride = internal::kSrcStride;
    internal::g_state.stats.last_frame = frame;
    replaced_capture = internal::g_state.capture;
    internal::g_state.capture = next;

    // Grow-only snapshot pool: never destroy the reusable DEFAULT snapshot buffer on a smaller or non-dynamic dispatch,
    // avoiding repeated render-thread CreateBuffer/CreateShaderResourceView stalls.
    if (dynamic_source && snapshot_capacity > internal::g_state.snapshot_bytes) {
      replaced_snapshot_buf = internal::g_state.snapshot_buf;
      replaced_snapshot_srv = internal::g_state.snapshot_srv;
      internal::g_state.snapshot_buf = snapshot_buf.Detach();
      internal::g_state.snapshot_srv = snapshot_srv.Detach();
      internal::g_state.snapshot_bytes = snapshot_capacity;
      internal::g_state.stats.vram_bytes = snapshot_capacity;
    }
  }
  internal::ReleaseCaptureRefs(replaced_capture);
  internal::ReleaseCom(replaced_snapshot_buf);
  internal::ReleaseCom(replaced_snapshot_srv);
  return true;
}

// Returns true when indirect_args is the argument buffer of the latest captured cull dispatch. On success the
// returned SRV is AddRef'd: the caller owns one reference and must Release() it.
inline bool TryResolveUnculledForDraw(ID3D11Buffer* indirect_args, ID3D11ShaderResourceView** out_src_srv,
                                      uint32_t* out_max_instances) {
  if (indirect_args == nullptr || out_src_srv == nullptr || out_max_instances == nullptr) return false;
  *out_src_srv = nullptr;
  *out_max_instances = 0u;

  const std::shared_lock lock(internal::g_state.mutex);
  const InstanceCullCapture& capture = internal::g_state.capture;
  if (capture.indirect_arg_buf == nullptr || capture.indirect_arg_buf != indirect_args
      || capture.src_instances_srv == nullptr || capture.max_instances == 0u) {
    return false;
  }
  capture.src_instances_srv->AddRef();
  *out_src_srv = capture.src_instances_srv;
  *out_max_instances = capture.max_instances;
  return true;
}

inline void OnDestroyResource(uint64_t handle) {
  if (handle == 0u) return;
  InstanceCullCapture cleared = {};
  bool is_tracked = false;
  {
    const std::unique_lock lock(internal::g_state.mutex);
    const InstanceCullCapture& capture = internal::g_state.capture;
    is_tracked = (capture.src_instances_buf != nullptr
                     && handle == reinterpret_cast<uint64_t>(capture.src_instances_buf))
        || (capture.dest_instances_buf != nullptr
            && handle == reinterpret_cast<uint64_t>(capture.dest_instances_buf))
        || (capture.indirect_arg_buf != nullptr
            && handle == reinterpret_cast<uint64_t>(capture.indirect_arg_buf));
    if (is_tracked) {
      cleared = internal::g_state.capture;
      internal::g_state.capture = {};
    }
  }
  if (is_tracked) internal::ReleaseCaptureRefs(cleared);
}

inline void Release() {
  InstanceCullCapture capture = {};
  ID3D11Buffer* snapshot_buf = nullptr;
  ID3D11ShaderResourceView* snapshot_srv = nullptr;
  {
    const std::unique_lock lock(internal::g_state.mutex);
    capture = internal::g_state.capture;
    internal::g_state.capture = {};
    snapshot_buf = internal::g_state.snapshot_buf;
    snapshot_srv = internal::g_state.snapshot_srv;
    internal::g_state.snapshot_buf = nullptr;
    internal::g_state.snapshot_srv = nullptr;
    internal::g_state.snapshot_bytes = 0u;
    internal::g_state.stats = {};
  }
  internal::ReleaseCaptureRefs(capture);
  internal::ReleaseCom(snapshot_buf);
  internal::ReleaseCom(snapshot_srv);
}

inline InstanceCullStats GetStats() {
  const std::shared_lock lock(internal::g_state.mutex);
  return internal::g_state.stats;
}

}  // namespace falcom_wrv::instance_cull

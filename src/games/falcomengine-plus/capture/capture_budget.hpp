#pragma once

// Unified per-frame capture budget for falcomengine-plus (Extended Shadows + WRV Voxels + WRV Reflection Probe).
// Coordinates heavy static geometry replays and unculled-indirect instance expansion across consumers so a camera
// move or room transition cannot stack multiple full bursts on the same frame.

#include <d3d11.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace falcom_capture {

inline constexpr uint32_t kMaxCombinedStaticReplaysPerFrame = 48u;
inline constexpr uint32_t kMinConsumerStaticReplaysPerFrame = 12u;
inline constexpr uint32_t kProbeBurstOtherFloorPerFrame = 8u;

inline constexpr uint32_t kUnculledIndirectPerFrame = 32u;
inline constexpr uint32_t kUnculledInstancesPerDraw = 1024u;
inline constexpr uint32_t kUnculledInstancesPerFrame = 4096u;

enum class ReplayConsumer : uint8_t {
  EXT_SHADOWS = 0u,
  WRV_VOXEL = 1u,
  WRV_PROBE = 2u,
  COUNT = 3u,
};

struct SharedFrameBudget {
  uint64_t frame_epoch = ~0ull;
  uint32_t total_static_replays = 0u;
  std::array<uint32_t, static_cast<size_t>(ReplayConsumer::COUNT)> consumer_static_replays = {};
  uint32_t unculled_indirect_draws = 0u;
  uint32_t unculled_instances = 0u;
};

using ResolveUnculledFn = bool (*)(ID3D11Buffer* indirect_args, ID3D11ShaderResourceView** out_srv,
                                   uint32_t* out_instances);

namespace internal {

inline std::atomic<uint64_t> g_budget_frame_epoch{0u};
inline std::atomic<bool> g_probe_burst_active{false};
inline SharedFrameBudget g_frame_budget = {};
inline ResolveUnculledFn g_unculled_resolver = nullptr;

inline void EnsureBudgetCurrentFrame() {
  const uint64_t epoch = g_budget_frame_epoch.load(std::memory_order_relaxed);
  if (g_frame_budget.frame_epoch == epoch) return;
  g_frame_budget = SharedFrameBudget{
      .frame_epoch = epoch,
  };
}

}  // namespace internal

inline SharedFrameBudget SnapshotCurrentFrameBudget() {
  internal::EnsureBudgetCurrentFrame();
  return internal::g_frame_budget;
}

inline void AdvanceBudgetFrame() {
  internal::g_budget_frame_epoch.fetch_add(1u, std::memory_order_relaxed);
}

inline void SetProbeBurstActive(bool active) {
  internal::g_probe_burst_active.store(active, std::memory_order_relaxed);
}

inline bool CanAdmitStaticReplay(ReplayConsumer consumer) {
  internal::EnsureBudgetCurrentFrame();
  const auto index = static_cast<size_t>(consumer);
  if (index >= internal::g_frame_budget.consumer_static_replays.size()) return false;
  if (consumer == ReplayConsumer::WRV_PROBE) return true;
  if (internal::g_probe_burst_active.load(std::memory_order_relaxed)) {
    return internal::g_frame_budget.consumer_static_replays[index] < kProbeBurstOtherFloorPerFrame;
  }
  if (internal::g_frame_budget.consumer_static_replays[index] < kMinConsumerStaticReplaysPerFrame) return true;
  return internal::g_frame_budget.total_static_replays < kMaxCombinedStaticReplaysPerFrame;
}

inline void RecordStaticReplay(ReplayConsumer consumer, uint32_t units = 1u) {
  internal::EnsureBudgetCurrentFrame();
  const auto index = static_cast<size_t>(consumer);
  if (index >= internal::g_frame_budget.consumer_static_replays.size()) return;
  internal::g_frame_budget.consumer_static_replays[index] += units;
  internal::g_frame_budget.total_static_replays += units;
}

inline bool CanUseUnculledIndirect() {
  internal::EnsureBudgetCurrentFrame();
  return internal::g_frame_budget.unculled_indirect_draws < kUnculledIndirectPerFrame
      && internal::g_frame_budget.unculled_instances < kUnculledInstancesPerFrame;
}

inline uint32_t TryConsumeUnculledInstances(uint32_t requested_instances) {
  internal::EnsureBudgetCurrentFrame();
  if (requested_instances == 0u || requested_instances > kUnculledInstancesPerDraw) return 0u;
  if (internal::g_frame_budget.unculled_indirect_draws >= kUnculledIndirectPerFrame) return 0u;
  if (internal::g_frame_budget.unculled_instances >= kUnculledInstancesPerFrame) return 0u;
  const uint32_t remaining = kUnculledInstancesPerFrame - internal::g_frame_budget.unculled_instances;
  // Never truncate an unsorted src_instances buffer (dropping high indices deletes visible walls/props);
  // grant the full instance count or return 0 so the caller falls back to the normal culled indirect draw.
  if (requested_instances > remaining) return 0u;
  internal::g_frame_budget.unculled_indirect_draws += 1u;
  internal::g_frame_budget.unculled_instances += requested_instances;
  return requested_instances;
}

inline void SetUnculledResolver(ResolveUnculledFn resolver) {
  internal::g_unculled_resolver = resolver;
}

inline bool TryResolveUnculledForDraw(ID3D11Buffer* indirect_args, ID3D11ShaderResourceView** out_srv,
                                      uint32_t* out_instances) {
  if (internal::g_unculled_resolver == nullptr || indirect_args == nullptr) return false;
  return internal::g_unculled_resolver(indirect_args, out_srv, out_instances);
}

}  // namespace falcom_capture

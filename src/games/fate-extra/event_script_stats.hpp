#pragma once

#ifdef FATE_EXTRA_TRACY

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>

#include "./game_objects.hpp"
#include "./object_changes.hpp"
#include "./tracy_zones.hpp"

namespace fate_extra::event_script_stats {

enum class Watch : uint8_t {
  NONE,
  INTERACT_TICK,
  LOOK_AT_TICK,
  INTERACT_NOTIFY,
  ICON_OFFSET,
  COUNT,
};

struct Record {
  object_changes::Snapshot object = {};
  object_changes::Snapshot owner = {};
  bool active = false;
  bool owner_taken = false;
  int depth = 0;
  int64_t runs = 0;
  int64_t changed = 0;
  int64_t owner_checked = 0;
  int64_t owner_changed = 0;
  int64_t visible = 0;
  int64_t details = 0;
};

struct State {
  std::array<Record, static_cast<std::size_t>(Watch::COUNT)> watches = {};
  uint64_t tick = 0;
};
inline State state;

inline Watch FindWatch(const std::string& name) {
  if (name == "BP_EventInteractComponent_C.ReceiveTick") return Watch::INTERACT_TICK;
  if (name == "BP_EventLookAtComponent_C.ReceiveTick") return Watch::LOOK_AT_TICK;
  if (name == "BP_EventInteractActor_C.OnIntearactNotify") return Watch::INTERACT_NOTIFY;
  if (name == "RecDestinationTargetComponent.SetIconOffset") return Watch::ICON_OFFSET;
  return Watch::NONE;
}

inline void Before(Watch watch, uint8_t* object) {
  if (!TracyIsConnected || !game_objects::IsGameThread() || object == nullptr) return;
  if (watch == Watch::NONE || watch >= Watch::COUNT) return;
  Record& record = state.watches[static_cast<std::size_t>(watch)];
  if (record.active) {
    ++record.depth;
    return;
  }
  object_changes::Take(object, &record.object);
  record.owner_taken = false;
  if (watch == Watch::INTERACT_TICK || watch == Watch::LOOK_AT_TICK) {
    int32_t index = 0;
    std::memcpy(&index, object + 0x0C, sizeof(index));
    if (((state.tick + static_cast<uint64_t>(static_cast<uint32_t>(index))) & 3u) == 0u) {
      uint8_t* owner = nullptr;
      std::memcpy(&owner, object + 0xA0, sizeof(owner));
      if (owner != nullptr) {
        object_changes::Take(owner, &record.owner);
        record.owner_taken = true;
        ++record.owner_checked;
      }
    }
  }
  record.active = true;
  record.depth = 1;
}

inline void After(Watch watch, uint8_t* object) {
  if (!game_objects::IsGameThread() || object == nullptr) return;
  if (watch == Watch::NONE || watch >= Watch::COUNT) return;
  Record& record = state.watches[static_cast<std::size_t>(watch)];
  if (!record.active) return;
  if (--record.depth > 0) return;
  record.active = false;
  const bool owner_taken = record.owner_taken;
  record.owner_taken = false;
  if (!TracyIsConnected) return;
  ++record.runs;
  if (watch == Watch::ICON_OFFSET) {
    uint8_t visible = 0;
    std::memcpy(&visible, object + 0xFB, sizeof(visible));
    if (visible != 0u) {
      ++record.visible;
    }
  }
  const auto send_detail = [&](const char* side, std::string list) {
    if (record.details >= 10) return;
    ++record.details;
    const char* label = "";
    switch (watch) {
      case Watch::INTERACT_TICK:
        label = "interact";
        break;
      case Watch::LOOK_AT_TICK:
        label = "look-at";
        break;
      case Watch::INTERACT_NOTIFY:
        label = "notify";
        break;
      case Watch::ICON_OFFSET:
        label = "icon";
        break;
      default:
        break;
    }
    const uint8_t* name_object = object;
    if (watch != Watch::INTERACT_NOTIFY) {
      uint8_t* owner = nullptr;
      std::memcpy(&owner, object + 0xA0, sizeof(owner));
      name_object = owner;
    }
    const std::string name = game_objects::ObjectName(name_object);
    if (!list.empty() && list.back() == ' ') {
      list.pop_back();
    }
    const std::string message =
        std::format("Event script change | {} | {} | {} | {}", label, name, side, list);
    TracyMessage(message.data(), message.size());
  };
  const std::string changed = object_changes::ChangedProperties(object, &record.object);
  if (!changed.empty()) {
    ++record.changed;
    send_detail("self", changed);
  }
  if (owner_taken) {
    uint8_t* owner = nullptr;
    std::memcpy(&owner, object + 0xA0, sizeof(owner));
    if (owner != nullptr) {
      const std::string owner_changed = object_changes::ChangedProperties(owner, &record.owner);
      if (!owner_changed.empty()) {
        ++record.owner_changed;
        send_detail("owner", owner_changed);
      }
    }
  }
}

inline void OnGameTick() {
  ++state.tick;
  if (!TracyIsConnected || (state.tick % 60u) != 0u) return;
  int64_t total_runs = 0;
  int64_t total_changes = 0;
  for (std::size_t i = 1u; i < static_cast<std::size_t>(Watch::COUNT); ++i) {
    total_runs += state.watches[i].runs;
    total_changes += state.watches[i].changed + state.watches[i].owner_changed;
  }
  if (total_runs == 0) return;
  const Record& interact = state.watches[static_cast<std::size_t>(Watch::INTERACT_TICK)];
  const Record& look_at = state.watches[static_cast<std::size_t>(Watch::LOOK_AT_TICK)];
  const Record& notify = state.watches[static_cast<std::size_t>(Watch::INTERACT_NOTIFY)];
  const Record& icon = state.watches[static_cast<std::size_t>(Watch::ICON_OFFSET)];
  const std::string message = std::format(
      "Event scripts | interact runs {} changed {} owner {}/{} | look-at runs {} changed {} owner {}/{} | "
      "notify runs {} changed {} | icon runs {} changed {} visible {}",
      interact.runs, interact.changed, interact.owner_changed, interact.owner_checked, look_at.runs,
      look_at.changed, look_at.owner_changed, look_at.owner_checked, notify.runs, notify.changed,
      icon.runs, icon.changed, icon.visible);
  TracyMessage(message.data(), message.size());
  TracyPlot("Event script changes", total_changes);
  for (std::size_t i = 1u; i < static_cast<std::size_t>(Watch::COUNT); ++i) {
    Record& record = state.watches[i];
    record.runs = 0;
    record.changed = 0;
    record.owner_checked = 0;
    record.owner_changed = 0;
    record.visible = 0;
    record.details = 0;
  }
}

}  // namespace fate_extra::event_script_stats

#endif

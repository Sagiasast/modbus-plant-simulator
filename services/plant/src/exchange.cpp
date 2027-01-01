#include "panel/exchange.hpp"

#include <algorithm>
#include <limits>

namespace panel {
namespace {

bool in_range(std::uint16_t address, std::size_t count, std::size_t size) {
  return count > 0 && static_cast<std::size_t>(address) + count <= size;
}

/// Line speed and heaters: what a controller has to keep writing.
bool is_command(std::size_t address) {
  return address >= reg::holding::kLineSpeed &&
         address < reg::holding::kPressHeater + reg::kPressZones;
}

bool value_allowed(std::uint16_t address, std::uint16_t value, bool foam_selectable) {
  using namespace reg::holding;
  if (address == kFoam) {
    // Without foam chemistry there is nothing to choose from. Writing back
    // the 0 that was read is allowed, so a block write over the register
    // still works.
    return foam_selectable ? value == reg::kFoamPur || value == reg::kFoamPir
                           : value == reg::kFoamNone;
  }
  if (address == kOvenHeater ||
      (address >= kPressHeater && address < kPressHeater + reg::kPressZones)) {
    return value <= 10000;
  }
  if (address == kRunMode) return value <= reg::kModeLockstep;
  if (address == kPanelLength) {
    return value >= reg::kPanelLengthMin && value <= reg::kPanelLengthMax;
  }
  if (address == kCureRequired) return value <= 10000;
  return true;
}

}  // namespace

Exchange::Exchange(std::uint16_t foam) : foam_selectable_{foam != reg::kFoamNone} {
  holding_[reg::holding::kTimeScale] = 100;  // real time
  holding_[reg::holding::kFoam] = foam;
  holding_[reg::holding::kPanelLength] = reg::kPanelLengthDefault;
  holding_[reg::holding::kCureRequired] = reg::kCureRequiredDefault;
  input_[reg::input::kMapVersion] = reg::kMapVersion;
}

bool Exchange::read_holding(std::uint16_t address, std::span<std::uint16_t> out) const {
  if (!in_range(address, out.size(), holding_.size())) return false;
  const std::lock_guard lock{mutex_};
  std::copy_n(holding_.begin() + address, out.size(), out.begin());
  return true;
}

bool Exchange::read_input(std::uint16_t address, std::span<std::uint16_t> out) const {
  if (!in_range(address, out.size(), input_.size())) return false;
  const std::lock_guard lock{mutex_};
  std::copy_n(input_.begin() + address, out.size(), out.begin());
  return true;
}

Exchange::WriteResult Exchange::write_holding(std::uint16_t address,
                                              std::span<const std::uint16_t> values) {
  if (!in_range(address, values.size(), holding_.size())) return WriteResult::BadAddress;
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (!value_allowed(static_cast<std::uint16_t>(address + i), values[i], foam_selectable_)) {
      return WriteResult::BadValue;
    }
  }
  {
    const std::lock_guard lock{mutex_};
    bool command = false;
    for (std::size_t i = 0; i < values.size(); ++i) {
      const std::size_t target = address + i;
      command = command || is_command(target);
      if (target == reg::holding::kStepGrant) {
        // A grant is an event, not a level: it adds to the budget and the
        // register itself keeps reading 0.
        const std::uint32_t room = std::numeric_limits<std::uint32_t>::max() - granted_;
        granted_ += std::min<std::uint32_t>(values[i], room);
      } else {
        holding_[target] = values[i];
      }
    }
    ++writes_;
    // Only these keep the communication timeout from tripping. Reads do not:
    // a gateway that polls the measurements must not hide a dead controller.
    if (command) ++commands_;
  }
  written_.notify_all();
  return WriteResult::Ok;
}

Exchange::Fetched Exchange::fetch() {
  const std::lock_guard lock{mutex_};
  Fetched out{.holding = holding_, .granted = granted_, .commands = commands_, .writes = writes_};
  granted_ = 0;
  return out;
}

void Exchange::publish(const InputImage& image) {
  const std::lock_guard lock{mutex_};
  input_ = image;
}

void Exchange::wait_for_write(std::uint64_t seen_writes, std::chrono::milliseconds max_wait) {
  std::unique_lock lock{mutex_};
  written_.wait_for(lock, max_wait, [&] { return writes_ != seen_writes; });
}

}  // namespace panel

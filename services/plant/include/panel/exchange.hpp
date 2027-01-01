#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <span>

#include "panel/registers.hpp"

namespace panel {

/// The only thing the network thread and the simulation loop share.
///
/// It holds the two register images. The network side reads and writes
/// registers; the loop publishes a complete image of measurements after each
/// step and fetches a complete image of commands before the next. Neither
/// side ever touches the plant model of the other, so the model itself needs
/// no locking and stays deterministic.
///
/// Every operation holds the mutex only for a copy of a few dozen integers.
class Exchange {
 public:
  using HoldingImage = std::array<std::uint16_t, reg::holding::kCount>;
  using InputImage = std::array<std::uint16_t, reg::input::kCount>;

  enum class WriteResult { Ok, BadAddress, BadValue };

  /// What the loop gets before a step.
  struct Fetched {
    HoldingImage holding;
    std::uint32_t granted;   ///< step grants written since the last fetch
    /// Count of accepted writes that touched a command register (line speed
    /// or a heater). Feeds the plant's communication timeout.
    std::uint64_t commands;
    std::uint64_t writes;    ///< count of accepted writes so far
  };

  /// @param foam what the `foam` register holds at the start: the foam the
  ///   line was built with. With kFoamNone the plant has no foam chemistry,
  ///   the register stays 0 and refuses every foam.
  explicit Exchange(std::uint16_t foam = reg::kFoamNone);

  // ---- network side ------------------------------------------------------
  /// Copy registers out. False if the range is not inside the map.
  [[nodiscard]] bool read_holding(std::uint16_t address, std::span<std::uint16_t> out) const;
  [[nodiscard]] bool read_input(std::uint16_t address, std::span<std::uint16_t> out) const;
  /// Write registers. All of them are checked first: a refused write changes
  /// nothing.
  [[nodiscard]] WriteResult write_holding(std::uint16_t address,
                                          std::span<const std::uint16_t> values);

  // ---- loop side ---------------------------------------------------------
  [[nodiscard]] Fetched fetch();
  void publish(const InputImage& image);
  /// Sleep until the write count differs from `seen_writes` (taken from the
  /// last fetch, so a write in between is not missed) or `max_wait` passes.
  void wait_for_write(std::uint64_t seen_writes, std::chrono::milliseconds max_wait);

 private:
  mutable std::mutex mutex_;
  std::condition_variable written_;
  HoldingImage holding_{};
  InputImage input_{};
  std::uint32_t granted_ = 0;
  std::uint64_t commands_ = 0;
  std::uint64_t writes_ = 0;
  bool foam_selectable_;
};

}  // namespace panel

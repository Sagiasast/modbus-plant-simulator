#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "panel/line.hpp"

namespace panel {

/// One panel as the saw cut it.
struct CutPanel {
  double length = 0.0;    ///< m, 0 for a place in the record that is still empty
  double cure_min = 0.0;  ///< 0..1, the least cured point that passed the saw in it
  bool rejected = false;
};

/// The saw behind the press, which cuts the endless strand into panels.
///
/// It stands at a fixed place on the cooling conveyor. Every time the strand
/// has moved one panel length past it, it cuts. A panel is judged by the
/// least cured foam that passed the saw while the panel did: below the
/// required cure it is rejected. A line without foam chemistry has no cure
/// to judge by, and none of its panels is rejected.
///
/// The saw does not act on the thermal model: it only watches it. No heap,
/// a bounded amount of work per step, deterministic.
class Saw {
 public:
  /// Panels it remembers, the last one cut first.
  static constexpr std::size_t kKept = 4;
  /// Where it stands, in metres behind the press exit.
  static constexpr double kBehindPress = 1.5;

  /// @throws std::invalid_argument if the line has no room for it, or on a
  ///   panel length that is not positive
  Saw(const PanelLine& line, double panel_length, double cure_required);

  /// A new length is cut from the next panel on: the one being cut now keeps
  /// the length it was begun with. Values that are not positive are ignored.
  void set_panel_length(double metres) noexcept;
  /// Takes effect with the next cut. Clamped to 0..1.
  void set_cure_required(double fraction) noexcept;

  /// Follow the line over the step of dt [s] it has just made.
  void step(const PanelLine& line, double dt) noexcept;

  [[nodiscard]] double position() const noexcept { return position_; }
  /// Metres of strand that have passed the saw since the last cut.
  [[nodiscard]] double strand_past() const noexcept { return strand_; }
  [[nodiscard]] std::uint32_t cut() const noexcept { return cut_; }
  [[nodiscard]] std::uint32_t rejected() const noexcept { return rejected_; }
  /// The i-th last panel, 0 for the last one cut.
  [[nodiscard]] const CutPanel& panel(std::size_t i) const { return kept_.at(i); }

 private:
  double position_;
  double length_;       ///< of the panel being cut
  double next_length_;  ///< of the panels after it
  double required_;
  double strand_ = 0.0;
  double cure_ = 1.0;  ///< least cure seen in the panel being cut
  std::uint32_t cut_ = 0;
  std::uint32_t rejected_ = 0;
  std::array<CutPanel, kKept> kept_{};
};

}  // namespace panel

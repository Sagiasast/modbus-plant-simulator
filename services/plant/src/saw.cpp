#include "panel/saw.hpp"

#include <algorithm>
#include <stdexcept>

namespace panel {
namespace {

constexpr double kTolerance = 1e-9;  // m

}  // namespace

Saw::Saw(const PanelLine& line, double panel_length, double cure_required)
    : position_{line.params().laydown_position() + line.params().press_length() + kBehindPress},
      length_{panel_length},
      next_length_{panel_length},
      required_{std::clamp(cure_required, 0.0, 1.0)} {
  if (!(panel_length > 0.0)) throw std::invalid_argument{"Saw: the panel length must be positive"};
  if (!(kBehindPress < line.params().cooling_length)) {
    throw std::invalid_argument{"Saw: the line has no conveyor behind the press to stand on"};
  }
}

void Saw::set_panel_length(double metres) noexcept {
  if (metres > 0.0) next_length_ = metres;
}

void Saw::set_cure_required(double fraction) noexcept {
  required_ = std::clamp(fraction, 0.0, 1.0);
}

void Saw::step(const PanelLine& line, double dt) noexcept {
  if (!(dt > 0.0)) return;
  const bool chemistry = line.params().recipe.has_value();
  const double here = chemistry ? line.sample(position_).cure_min : 0.0;
  cure_ = std::min(cure_, here);
  strand_ += line.line_speed() * dt;
  // One cut per step is all a line can need: it moves millimetres in a step
  // and a panel is metres long. The loop only keeps the books right if
  // somebody builds a line for which that does not hold.
  // The strand is a sum of many small steps, which falls a hair short of a
  // length it should have reached exactly: the cut must not wait a step for it.
  while (strand_ >= length_ - kTolerance) {
    strand_ = std::max(0.0, strand_ - length_);
    const bool bad = chemistry && cure_ < required_;
    std::rotate(kept_.rbegin(), kept_.rbegin() + 1, kept_.rend());
    kept_[0] = {.length = length_, .cure_min = chemistry ? cure_ : 0.0, .rejected = bad};
    ++cut_;
    if (bad) ++rejected_;
    length_ = next_length_;
    cure_ = chemistry ? here : 1.0;
  }
}

}  // namespace panel

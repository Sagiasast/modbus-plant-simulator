#include "panel/column.hpp"

#include <cassert>
#include <stdexcept>

namespace panel {

PanelColumn::PanelColumn(const Layout& layout, double temperature)
    : nodes_{layout.nodes},
      dx_{layout.core_thickness / static_cast<double>(layout.nodes > 1 ? layout.nodes - 1 : 1)},
      conductance_{layout.core.conductivity / dx_},
      cell_capacity_{layout.core.density * layout.core.specific_heat * dx_},
      bottom_capacity_{layout.bottom_skin.areal_capacity()},
      top_capacity_{layout.top_skin.areal_capacity()} {
  if (layout.nodes < kMinNodes || layout.nodes > kMaxNodes) {
    throw std::invalid_argument{"PanelColumn: node count out of range"};
  }
  if (!(layout.core_thickness > 0.0) || !(layout.core.conductivity > 0.0) ||
      !(layout.core.density > 0.0) || !(layout.core.specific_heat > 0.0)) {
    throw std::invalid_argument{"PanelColumn: core geometry and material must be positive"};
  }
  if (!(bottom_capacity_ >= 0.0) || !(top_capacity_ >= 0.0)) {
    throw std::invalid_argument{"PanelColumn: skin heat capacity must not be negative"};
  }
  reset(temperature, temperature, temperature);
}

void PanelColumn::reset(double bottom_skin, double core, double top_skin) noexcept {
  const double half_cell = 0.5 * cell_capacity_;
  for (std::size_t i = 0; i < nodes_; ++i) t_[i] = core;
  t_[0] = (bottom_capacity_ * bottom_skin + half_cell * core) / (bottom_capacity_ + half_cell);
  t_[nodes_ - 1] = (top_capacity_ * top_skin + half_cell * core) / (top_capacity_ + half_cell);
}

ColumnHeat PanelColumn::step(double dt, FaceCondition bottom, FaceCondition top,
                             std::span<const double> source) noexcept {
  assert(source.empty() || source.size() == nodes_);

  // Energy balance of node i over the step, all temperatures at the new time:
  //   C_i (T_i - T_i_old) / dt = g (T_(i-1) - T_i) + g (T_(i+1) - T_i)
  //                              + h (T_ext - T_i)   [end nodes]
  //                              + S_i w_i           [source, w_i = cell width]
  // which is a tridiagonal system, solved in place with the Thomas algorithm.
  const std::size_t last = nodes_ - 1;
  const double g = conductance_;
  std::array<double, kMaxNodes> upper;  // modified super-diagonal
  double released = 0.0;

  for (std::size_t i = 0; i <= last; ++i) {
    const double inertia = capacity(i) / dt;
    const double lower = (i > 0) ? -g : 0.0;
    const double above = (i < last) ? -g : 0.0;
    double diagonal = inertia - lower - above;
    double rhs = inertia * t_[i];
    if (i == 0) {
      diagonal += bottom.coefficient;
      rhs += bottom.coefficient * bottom.temperature;
    }
    if (i == last) {
      diagonal += top.coefficient;
      rhs += top.coefficient * top.temperature;
    }
    if (!source.empty()) {
      const double width = (i == 0 || i == last) ? 0.5 * dx_ : dx_;
      rhs += source[i] * width;
      released += source[i] * width * dt;
    }

    if (i == 0) {
      upper[0] = above / diagonal;
      t_[0] = rhs / diagonal;
    } else {
      const double pivot = diagonal - lower * upper[i - 1];
      upper[i] = above / pivot;
      t_[i] = (rhs - lower * t_[i - 1]) / pivot;
    }
  }
  for (std::size_t i = last; i-- > 0;) t_[i] -= upper[i] * t_[i + 1];

  // The face fluxes of the implicit scheme use the new face temperatures.
  // Reporting exactly these keeps the energy books of the caller closed.
  return {.bottom = bottom.coefficient * (bottom.temperature - t_[0]) * dt,
          .top = top.coefficient * (top.temperature - t_[last]) * dt,
          .source = released};
}

double PanelColumn::heat_content(double reference) const noexcept {
  double sum = 0.0;
  for (std::size_t i = 0; i < nodes_; ++i) sum += capacity(i) * (t_[i] - reference);
  return sum;
}

}  // namespace panel

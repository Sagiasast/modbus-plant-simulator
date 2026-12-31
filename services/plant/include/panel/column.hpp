#pragma once

#include <array>
#include <cstddef>
#include <span>

namespace panel {

/// Constant thermophysical properties of a solid.
struct Material {
  double conductivity;   ///< W/(m K)
  double density;        ///< kg/m^3
  double specific_heat;  ///< J/(kg K)

  [[nodiscard]] constexpr double diffusivity() const noexcept {
    return conductivity / (density * specific_heat);
  }
};

/// A thin steel facing. Heat crosses 0.5 mm of steel in milliseconds, so the
/// facing is one lumped heat capacity with no resolved thickness.
struct Skin {
  double thickness;      ///< m
  double density;        ///< kg/m^3
  double specific_heat;  ///< J/(kg K)

  /// Heat capacity per unit face area [J/(m^2 K)].
  [[nodiscard]] constexpr double areal_capacity() const noexcept {
    return thickness * density * specific_heat;
  }
};

/// What a face of the panel touches: heat flux into the face is
/// coefficient * (temperature - face temperature). A zero coefficient is an
/// insulated face.
struct FaceCondition {
  double coefficient = 0.0;  ///< W/(m^2 K)
  double temperature = 0.0;  ///< K
};

/// Heat added to a column during one step [J per m^2 of panel].
struct ColumnHeat {
  double bottom = 0.0;  ///< through the bottom face
  double top = 0.0;     ///< through the top face
  double source = 0.0;  ///< released inside the core
};

/// Through-thickness model of a sandwich panel: bottom skin, foam core, top
/// skin.
///
/// The core carries 1D transient conduction on equally spaced nodes. The two
/// end nodes own half a core cell plus the lumped skin on that side, so each
/// skin temperature is a state. Time integration is backward Euler with the
/// face conditions taken implicitly: unconditionally stable for any contact
/// coefficient and any step size.
///
/// An optional volumetric source per node is the hook for the foam reaction
/// (roadmap step 1c). The object owns no heap memory and step() does a fixed
/// O(nodes) amount of work.
class PanelColumn {
 public:
  static constexpr std::size_t kMinNodes = 3;
  static constexpr std::size_t kMaxNodes = 64;

  struct Layout {
    Material core;
    double core_thickness;  ///< m
    std::size_t nodes;      ///< across the core, odd puts one on the mid-plane
    Skin bottom_skin;
    Skin top_skin;
  };

  /// @throws std::invalid_argument on non-physical parameters.
  PanelColumn(const Layout& layout, double temperature);

  /// Fresh panel: skins at their own temperatures, core at one temperature.
  /// Each end node takes the energy-conserving mix of its skin and half cell.
  void reset(double bottom_skin, double core, double top_skin) noexcept;

  /// Advance by dt [s]. `source` is W/m^3 per node, or empty for none.
  ColumnHeat step(double dt, FaceCondition bottom, FaceCondition top,
                  std::span<const double> source = {}) noexcept;

  [[nodiscard]] double bottom_temperature() const noexcept { return t_[0]; }
  [[nodiscard]] double top_temperature() const noexcept { return t_[nodes_ - 1]; }
  /// Temperature of the middle node.
  [[nodiscard]] double core_temperature() const noexcept { return t_[nodes_ / 2]; }

  /// Stored heat above `reference`, skins included [J per m^2 of panel].
  [[nodiscard]] double heat_content(double reference) const noexcept;

  [[nodiscard]] std::span<const double> temperatures() const noexcept {
    return {t_.data(), nodes_};
  }
  [[nodiscard]] double node_spacing() const noexcept { return dx_; }

 private:
  /// Heat capacity of node i per unit face area [J/(m^2 K)].
  [[nodiscard]] double capacity(std::size_t i) const noexcept {
    if (i == 0) return 0.5 * cell_capacity_ + bottom_capacity_;
    if (i == nodes_ - 1) return 0.5 * cell_capacity_ + top_capacity_;
    return cell_capacity_;
  }

  std::size_t nodes_;
  double dx_;
  double conductance_;      ///< k / dx between neighbouring nodes
  double cell_capacity_;    ///< rho c dx of a full core cell
  double bottom_capacity_;  ///< bottom skin
  double top_capacity_;     ///< top skin
  std::array<double, kMaxNodes> t_{};
};

}  // namespace panel

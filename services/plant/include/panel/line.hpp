#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "panel/chemistry.hpp"
#include "panel/column.hpp"

namespace panel {

/// Hot-air tunnel that warms both bare steel sheets before the foam arrives.
struct OvenParams {
  double length;            ///< m
  double heater_power;      ///< W at heater command 1
  double heat_capacity;     ///< J/K of air and internals
  double loss_conductance;  ///< W/K to ambient
  double sheet_htc;         ///< W/(m^2 K), air to one face of a sheet
};

/// One heated section of the double-belt press.
///
/// The slats of a real press circulate through its whole length. Here every
/// zone is one thermal mass at one temperature, pressed against both faces of
/// the panel. That is the main simplification to revisit with plant data.
struct PressZoneParams {
  double length;            ///< m
  double heater_power;      ///< W at heater command 1
  double heat_capacity;     ///< J/K of both belts in the zone
  double loss_conductance;  ///< W/K to ambient
  double contact_htc;       ///< W/(m^2 K), belt to steel facing
};

struct LineParams {
  double width;         ///< m of panel across the line
  double slice_length;  ///< m, spacing of the tracked cross-sections

  // Stations in the order the product passes them.
  OvenParams oven;
  double gap_length;  ///< m from oven exit to the foam lay-down
  std::vector<PressZoneParams> press;
  double cooling_length;  ///< m of open conveyor after the press

  double ambient_htc;  ///< W/(m^2 K), free surfaces, linearised radiation included

  Skin bottom_skin;
  Skin top_skin;
  Material foam;
  double core_thickness;  ///< m
  std::size_t core_nodes;
  /// Foam formulation the line starts with. Without one the foam is inert
  /// and only conducts, and no other can be laid later.
  std::optional<Recipe> recipe;
  /// A label for that formulation. The model does not interpret it: it
  /// travels with the foam and comes back in ProductSample.
  std::uint16_t recipe_id = 0;

  double ambient_temperature;            ///< K
  double sheet_entry_temperature;        ///< K, sheets arriving from profiling
  double mix_temperature;                ///< K, liquid foam at lay-down
  double initial_equipment_temperature;  ///< K, oven and belts at start

  double max_line_speed;  ///< m/s

  [[nodiscard]] double laydown_position() const noexcept { return oven.length + gap_length; }
  [[nodiscard]] double press_length() const noexcept;
  [[nodiscard]] double total_length() const noexcept;

  /// A generic continuous line: 6 m oven, 24 m press in three zones, 100 mm
  /// PUR panels 1.2 m wide, with the Recipe::pur() foam.
  [[nodiscard]] static LineParams reference();
};

enum class StationKind { Oven, Gap, Press, Cooling };

struct Station {
  StationKind kind;
  std::size_t press_zone;  ///< valid when kind is Press
};

/// Temperatures of the product at one place on the line.
struct ProductSample {
  bool foamed;    ///< false while the two sheets are still bare
  double bottom;  ///< K, bottom facing
  double top;     ///< K, top facing
  double core;    ///< K, mid-plane of the foam; equals `bottom` while bare
  double peak;    ///< K, hottest point through the thickness
  /// Gelling conversion, 0..1: at the mid-plane and at the least cured point
  /// through the thickness. Both are 0 for bare sheets and for inert foam.
  double cure_core;
  double cure_min;
  /// Label of the formulation this foam was laid with, 0 for bare sheets.
  /// Between two cross-sections it is that of the nearer one.
  std::uint16_t recipe_id = 0;
};

/// Oven or press zone after the latest step.
struct EquipmentState {
  double heater_command = 0.0;   ///< 0..1
  double temperature = 0.0;      ///< K
  double heater_power = 0.0;     ///< W
  double heat_to_product = 0.0;  ///< W, negative when the product heats the equipment
  double loss = 0.0;             ///< W to ambient
};

/// Cumulative energy flows since construction [J]. Product enthalpies are
/// relative to ambient.
struct EnergyLedger {
  // Equipment side.
  double heaters = 0.0;
  double equipment_loss = 0.0;
  double equipment_storage = 0.0;
  double to_product = 0.0;  ///< from oven and belts into steel and foam
  // Product side.
  double product_in = 0.0;            ///< carried in by sheets and foam mix
  double product_ambient_loss = 0.0;  ///< from free surfaces to the hall
  double product_out = 0.0;           ///< carried out by finished panel
  double reaction = 0.0;              ///< released by the foam, net of evaporation

  /// First law for oven and belts. Zero up to round-off.
  [[nodiscard]] constexpr double equipment_imbalance() const noexcept {
    return heaters - equipment_loss - equipment_storage - to_product;
  }
};

/// Thermal model of a continuous sandwich-panel line.
///
/// Cross-sections of the product are tracked as they travel: two bare sheets
/// up to the foam lay-down, a PanelColumn after it. Each one exchanges heat
/// with whatever station it is in, and every foam node carries the state of
/// the foam reactions, whose heat enters the column as a source. Heat
/// conduction along the line is ignored, transport by the moving product
/// dominates it by orders of magnitude.
///
/// All storage is allocated in the constructor. step() never touches the
/// heap, does a bounded amount of work, and is deterministic.
class PanelLine {
 public:
  /// @throws std::invalid_argument on non-physical parameters.
  explicit PanelLine(LineParams params);

  /// Commands are clamped to their valid range.
  void set_line_speed(double metres_per_second) noexcept;
  void set_oven_heater(double command) noexcept;
  void set_press_heater(std::size_t zone, double command);
  /// Change the foam that is laid from now on. What is already between the
  /// sheets keeps the formulation it was laid with and goes on reacting by
  /// it, so for one pass through the press the line holds both.
  /// @param id a label of the caller's choice, see LineParams::recipe_id
  /// @throws std::invalid_argument on a non-physical recipe
  /// @throws std::logic_error on a line that was built without a recipe
  void set_recipe(const Recipe& recipe, std::uint16_t id);

  /// Advance transport and heat exchange by dt [s].
  void step(double dt) noexcept;

  [[nodiscard]] double time() const noexcept { return time_; }
  [[nodiscard]] double line_speed() const noexcept { return speed_; }
  /// Label of the foam that is laid now, 0 on a line without a recipe.
  [[nodiscard]] std::uint16_t recipe_id() const noexcept { return laid_id_; }
  /// Metres of product that have left the line. It grows with every step of
  /// a running line, not with every cross-section that leaves.
  [[nodiscard]] double produced_length() const noexcept { return produced_ + offset_; }
  /// Where the foam on the line changes from one formulation to another [m],
  /// or 0 where it is all the same. With more than one change on the line it
  /// is the one that was laid last.
  [[nodiscard]] double foam_front() const noexcept;

  [[nodiscard]] const EquipmentState& oven() const noexcept { return oven_; }
  [[nodiscard]] std::size_t press_zone_count() const noexcept { return press_.size(); }
  [[nodiscard]] const EquipmentState& press_zone(std::size_t zone) const { return press_.at(zone); }

  [[nodiscard]] std::size_t slice_count() const noexcept { return slices_.size(); }
  /// Position of slice i [m]; slice 0 is the one that entered last.
  [[nodiscard]] double slice_position(std::size_t i) const noexcept;
  [[nodiscard]] ProductSample slice(std::size_t i) const;
  /// Product temperatures at a position, interpolated between slices. This is
  /// what a fixed sensor at that position reads.
  [[nodiscard]] ProductSample sample(double position) const noexcept;
  [[nodiscard]] Station station_at(double position) const noexcept;

  [[nodiscard]] const EnergyLedger& ledger() const noexcept { return ledger_; }
  /// Heat stored in the product on the line above ambient [J].
  [[nodiscard]] double product_heat_content() const noexcept;
  [[nodiscard]] const LineParams& params() const noexcept { return params_; }

 private:
  struct Slice {
    double bottom_sheet;
    double top_sheet;
    bool foamed;
    PanelColumn column;
    std::array<CureState, PanelColumn::kMaxNodes> cure;
    Recipe recipe;  ///< what this foam was laid with; unused without chemistry
    std::uint16_t recipe_id;
  };

  [[nodiscard]] Slice& at(std::size_t i) noexcept { return slices_[(head_ + i) % slices_.size()]; }
  [[nodiscard]] const Slice& at(std::size_t i) const noexcept {
    return slices_[(head_ + i) % slices_.size()];
  }
  [[nodiscard]] ProductSample view(const Slice& s) const noexcept;
  [[nodiscard]] double heat_content(const Slice& s) const noexcept;
  void feed_new_slice() noexcept;

  LineParams params_;
  double slice_area_;  ///< m^2 of one face of one slice
  double press_end_;   ///< m, end of the last press zone

  EquipmentState oven_;
  std::vector<EquipmentState> press_;
  std::vector<double> zone_end_;         ///< m, end position of each press zone
  std::vector<double> heat_to_product_;  ///< J per step, scratch, per press zone

  std::vector<Slice> slices_;  ///< ring buffer, see head_
  std::size_t head_ = 0;       ///< storage index of slice 0
  double offset_ = 0.0;        ///< m, position of slice 0

  Recipe laid_{};  ///< the foam laid at the moment; unused without chemistry
  std::uint16_t laid_id_ = 0;

  double speed_ = 0.0;
  double produced_ = 0.0;
  double time_ = 0.0;
  EnergyLedger ledger_;
};

}  // namespace panel

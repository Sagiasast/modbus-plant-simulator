#include "panel/line.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <stdexcept>
#include <utility>

namespace panel {
namespace {

void validate(const LineParams& p) {
  const auto require = [](bool ok, const char* what) {
    if (!ok) throw std::invalid_argument{what};
  };
  require(p.width > 0.0 && p.slice_length > 0.0,
          "PanelLine: width and slice length must be positive");
  require(p.oven.length > 0.0 && p.oven.heat_capacity > 0.0,
          "PanelLine: the oven needs length and heat capacity");
  require(p.oven.heater_power >= 0.0 && p.oven.loss_conductance >= 0.0 && p.oven.sheet_htc >= 0.0,
          "PanelLine: oven coefficients must not be negative");
  require(p.gap_length >= 0.0 && p.cooling_length >= 0.0 && p.ambient_htc >= 0.0,
          "PanelLine: gap, cooling length and ambient coefficient must not be negative");
  require(!p.press.empty(), "PanelLine: at least one press zone is required");
  for (const PressZoneParams& z : p.press) {
    require(z.length > 0.0 && z.heat_capacity > 0.0,
            "PanelLine: a press zone needs length and heat capacity");
    require(z.heater_power >= 0.0 && z.loss_conductance >= 0.0 && z.contact_htc >= 0.0,
            "PanelLine: press zone coefficients must not be negative");
  }
  require(p.bottom_skin.areal_capacity() > 0.0 && p.top_skin.areal_capacity() > 0.0,
          "PanelLine: both steel facings need a positive thickness");
  require(p.ambient_temperature > 0.0 && p.sheet_entry_temperature > 0.0 &&
              p.mix_temperature > 0.0 && p.initial_equipment_temperature > 0.0,
          "PanelLine: temperatures are absolute and must be positive");
  require(p.max_line_speed > 0.0, "PanelLine: maximum line speed must be positive");
  if (p.recipe) validate(*p.recipe);
  const double slices = p.total_length() / p.slice_length;
  require(std::abs(slices - std::round(slices)) < 1e-9 * slices,
          "PanelLine: the line length must be a whole number of slices");
}

/// Backward Euler step of a lumped body with heat capacity `capacity` towards
/// `environment` through `conductance`. Plain arithmetic, no library calls, so
/// the result is reproducible bit for bit on every platform.
constexpr double relax(double temperature, double environment, double conductance, double capacity,
                       double dt) noexcept {
  const double a = conductance * dt / capacity;
  return (temperature + a * environment) / (1.0 + a);
}

void advance_equipment(EquipmentState& s, double heater_power, double heat_capacity,
                       double loss_conductance, double heat_to_product, double ambient, double dt,
                       EnergyLedger& ledger) noexcept {
  s.heater_power = s.heater_command * heater_power;
  s.loss = loss_conductance * (s.temperature - ambient);
  s.heat_to_product = heat_to_product / dt;
  const double stored = (s.heater_power - s.loss) * dt - heat_to_product;
  s.temperature += stored / heat_capacity;

  ledger.heaters += s.heater_power * dt;
  ledger.equipment_loss += s.loss * dt;
  ledger.equipment_storage += stored;
  ledger.to_product += heat_to_product;
}

}  // namespace

double LineParams::press_length() const noexcept {
  double sum = 0.0;
  for (const PressZoneParams& z : press) sum += z.length;
  return sum;
}

double LineParams::total_length() const noexcept {
  return oven.length + gap_length + press_length() + cooling_length;
}

LineParams LineParams::reference() {
  const PressZoneParams zone{
      .length = 8.0,
      .heater_power = 40.0e3,
      .heat_capacity = 1.44e6,  // two slat belts, about 3 t of steel
      .loss_conductance = 100.0,
      .contact_htc = 300.0,
  };
  return LineParams{
      .width = 1.2,
      .slice_length = 0.5,
      .oven = {.length = 6.0,
               .heater_power = 30.0e3,
               .heat_capacity = 2.0e5,
               .loss_conductance = 50.0,
               .sheet_htc = 30.0},
      .gap_length = 2.0,
      .press = {zone, zone, zone},
      .cooling_length = 12.0,
      .ambient_htc = 10.0,
      .bottom_skin = {.thickness = 0.5e-3, .density = 7850.0, .specific_heat = 480.0},
      .top_skin = {.thickness = 0.4e-3, .density = 7850.0, .specific_heat = 480.0},
      .foam = {.conductivity = 0.024, .density = 40.0, .specific_heat = 1500.0},
      .core_thickness = 0.10,
      .core_nodes = 41,  // 2.5 mm, resolves the thin heated layer under the facings
      .recipe = Recipe::pur(),
      .ambient_temperature = 293.15,
      .sheet_entry_temperature = 293.15,
      .mix_temperature = 295.15,
      .initial_equipment_temperature = 293.15,
      .max_line_speed = 0.25,  // 15 m/min
  };
}

PanelLine::PanelLine(LineParams params) : params_{std::move(params)} {
  validate(params_);
  slice_area_ = params_.slice_length * params_.width;

  oven_.temperature = params_.initial_equipment_temperature;
  press_.resize(params_.press.size());
  heat_to_product_.assign(params_.press.size(), 0.0);
  double end = params_.laydown_position();
  for (std::size_t z = 0; z < press_.size(); ++z) {
    end += params_.press[z].length;
    zone_end_.push_back(end);
    press_[z].temperature = params_.initial_equipment_temperature;
  }
  press_end_ = end;

  const PanelColumn::Layout layout{
      .core = params_.foam,
      .core_thickness = params_.core_thickness,
      .nodes = params_.core_nodes,
      .bottom_skin = params_.bottom_skin,
      .top_skin = params_.top_skin,
  };
  const auto count =
      static_cast<std::size_t>(std::llround(params_.total_length() / params_.slice_length));
  const double entry = params_.sheet_entry_temperature;
  if (params_.recipe) {
    laid_ = *params_.recipe;
    laid_id_ = params_.recipe_id;
  }
  slices_.assign(count, Slice{.bottom_sheet = entry,
                              .top_sheet = entry,
                              .foamed = false,
                              .column = PanelColumn{layout, params_.mix_temperature},
                              .cure = {},
                              .recipe = laid_,
                              .recipe_id = 0});
  // The line starts threaded: everything past the lay-down is already panel,
  // fully cured and cold.
  for (std::size_t i = 0; i < count; ++i) {
    if (slice_position(i) >= params_.laydown_position()) {
      slices_[i].foamed = true;
      slices_[i].column.reset(entry, params_.mix_temperature, entry);
      slices_[i].recipe_id = laid_id_;
      if (params_.recipe) slices_[i].cure.fill(CureState::spent(laid_));
    }
  }
}

void PanelLine::set_line_speed(double metres_per_second) noexcept {
  speed_ = std::clamp(metres_per_second, 0.0, params_.max_line_speed);
}

void PanelLine::set_oven_heater(double command) noexcept {
  oven_.heater_command = std::clamp(command, 0.0, 1.0);
}

void PanelLine::set_press_heater(std::size_t zone, double command) {
  press_.at(zone).heater_command = std::clamp(command, 0.0, 1.0);
}

void PanelLine::set_recipe(const Recipe& recipe, std::uint16_t id) {
  if (!params_.recipe) {
    throw std::logic_error{"PanelLine: this line was built without foam chemistry"};
  }
  validate(recipe);
  laid_ = recipe;
  laid_id_ = id;
}

double PanelLine::slice_position(std::size_t i) const noexcept {
  return offset_ + static_cast<double>(i) * params_.slice_length;
}

ProductSample PanelLine::view(const Slice& s) const noexcept {
  if (!s.foamed) {
    return {.foamed = false,
            .bottom = s.bottom_sheet,
            .top = s.top_sheet,
            .core = s.bottom_sheet,
            .peak = std::max(s.bottom_sheet, s.top_sheet),
            .cure_core = 0.0,
            .cure_min = 0.0,
            .recipe_id = 0};
  }
  const auto temperatures = s.column.temperatures();
  double peak = temperatures[0];
  double cure_min = params_.recipe ? 1.0 : 0.0;
  for (std::size_t n = 0; n < temperatures.size(); ++n) {
    peak = std::max(peak, temperatures[n]);
    if (params_.recipe) cure_min = std::min(cure_min, s.cure[n].gel);
  }
  return {.foamed = true,
          .bottom = s.column.bottom_temperature(),
          .top = s.column.top_temperature(),
          .core = s.column.core_temperature(),
          .peak = peak,
          .cure_core = params_.recipe ? s.cure[temperatures.size() / 2].gel : 0.0,
          .cure_min = cure_min,
          .recipe_id = s.recipe_id};
}

ProductSample PanelLine::slice(std::size_t i) const {
  if (i >= slices_.size()) throw std::out_of_range{"PanelLine: slice index"};
  return view(at(i));
}

ProductSample PanelLine::sample(double position) const noexcept {
  const std::size_t last = slices_.size() - 1;
  const double u =
      std::clamp((position - offset_) / params_.slice_length, 0.0, static_cast<double>(last));
  const auto i = static_cast<std::size_t>(u);
  const double f = u - static_cast<double>(i);
  const ProductSample a = view(at(i));
  if (i == last || f == 0.0) return a;
  const ProductSample b = view(at(i + 1));
  if (a.foamed != b.foamed) return f < 0.5 ? a : b;
  const auto blend = [f](double from, double to) { return from + f * (to - from); };
  return {.foamed = a.foamed,
          .bottom = blend(a.bottom, b.bottom),
          .top = blend(a.top, b.top),
          .core = blend(a.core, b.core),
          .peak = blend(a.peak, b.peak),
          .cure_core = blend(a.cure_core, b.cure_core),
          .cure_min = blend(a.cure_min, b.cure_min),
          .recipe_id = f < 0.5 ? a.recipe_id : b.recipe_id};
}

double PanelLine::foam_front() const noexcept {
  for (std::size_t i = 0; i + 1 < slices_.size(); ++i) {
    const Slice& a = at(i);
    const Slice& b = at(i + 1);
    if (a.foamed && b.foamed && a.recipe_id != b.recipe_id) {
      return slice_position(i) + 0.5 * params_.slice_length;
    }
  }
  return 0.0;
}

Station PanelLine::station_at(double position) const noexcept {
  if (position < params_.oven.length) return {StationKind::Oven, 0};
  if (position < params_.laydown_position()) return {StationKind::Gap, 0};
  for (std::size_t z = 0; z < zone_end_.size(); ++z) {
    if (position < zone_end_[z]) return {StationKind::Press, z};
  }
  return {StationKind::Cooling, 0};
}

double PanelLine::heat_content(const Slice& s) const noexcept {
  const double ambient = params_.ambient_temperature;
  if (s.foamed) return s.column.heat_content(ambient) * slice_area_;
  return (params_.bottom_skin.areal_capacity() * (s.bottom_sheet - ambient) +
          params_.top_skin.areal_capacity() * (s.top_sheet - ambient)) *
         slice_area_;
}

double PanelLine::product_heat_content() const noexcept {
  double sum = 0.0;
  for (const Slice& s : slices_) sum += heat_content(s);
  return sum;
}

void PanelLine::feed_new_slice() noexcept {
  const std::size_t n = slices_.size();
  head_ = (head_ + n - 1) % n;
  // The storage of the slice that just left the line becomes the new slice 0.
  Slice& s = slices_[head_];
  ledger_.product_out += heat_content(s);
  produced_ += params_.slice_length;

  s.bottom_sheet = params_.sheet_entry_temperature;
  s.top_sheet = params_.sheet_entry_temperature;
  s.foamed = false;
  ledger_.product_in += heat_content(s);
}

void PanelLine::step(double dt) noexcept {
  if (!(dt > 0.0)) return;
  const double dx = params_.slice_length;
  const double ambient = params_.ambient_temperature;
  const double laydown = params_.laydown_position();
  const double bottom_capacity = params_.bottom_skin.areal_capacity();
  const double top_capacity = params_.top_skin.areal_capacity();

  // 1. Transport. Every slice moves with the line; when slice 0 has moved one
  //    slice length, the last one has left and a new one enters.
  offset_ += speed_ * dt;
  while (offset_ >= dx) {
    offset_ -= dx;
    feed_new_slice();
  }

  // 2. Heat exchange between each slice and the station it is in.
  double oven_heat = 0.0;
  for (double& q : heat_to_product_) q = 0.0;

  for (std::size_t i = 0; i < slices_.size(); ++i) {
    const double x = offset_ + static_cast<double>(i) * dx;
    Slice& s = at(i);

    if (!s.foamed && x >= laydown) {
      // Foam lay-down: the mix arrives between the two warm sheets.
      const double sheets = heat_content(s);
      s.column.reset(s.bottom_sheet, params_.mix_temperature, s.top_sheet);
      s.cure.fill(CureState{});
      s.recipe = laid_;
      s.recipe_id = laid_id_;
      s.foamed = true;
      ledger_.product_in += heat_content(s) - sheets;
    }

    if (!s.foamed) {
      // Two bare sheets, each exchanging heat through both of its faces.
      const bool in_oven = x < params_.oven.length;
      const double surroundings = in_oven ? oven_.temperature : ambient;
      const double conductance = 2.0 * (in_oven ? params_.oven.sheet_htc : params_.ambient_htc);
      const double bottom = relax(s.bottom_sheet, surroundings, conductance, bottom_capacity, dt);
      const double top = relax(s.top_sheet, surroundings, conductance, top_capacity, dt);
      const double gained =
          (bottom_capacity * (bottom - s.bottom_sheet) + top_capacity * (top - s.top_sheet)) *
          slice_area_;
      s.bottom_sheet = bottom;
      s.top_sheet = top;
      if (in_oven) {
        oven_heat += gained;
      } else {
        ledger_.product_ambient_loss -= gained;
      }
    } else {
      // Foam reactions at every node, from the temperatures before the step.
      // Their heat becomes the source term of the conduction step.
      std::array<double, PanelColumn::kMaxNodes> source;
      std::span<const double> reaction_heat;
      if (params_.recipe) {
        const auto temperatures = s.column.temperatures();
        for (std::size_t n = 0; n < temperatures.size(); ++n) {
          const double per_kg = advance(s.recipe, s.cure[n], temperatures[n], dt);
          source[n] = params_.foam.density * per_kg / dt;  // W/m^3
        }
        reaction_heat = {source.data(), temperatures.size()};
      }

      ColumnHeat heat;
      if (x < press_end_) {
        std::size_t z = 0;
        while (x >= zone_end_[z]) ++z;
        const FaceCondition belt{params_.press[z].contact_htc, press_[z].temperature};
        heat = s.column.step(dt, belt, belt, reaction_heat);
        heat_to_product_[z] += (heat.bottom + heat.top) * slice_area_;
      } else {
        const FaceCondition hall{params_.ambient_htc, ambient};
        heat = s.column.step(dt, hall, hall, reaction_heat);
        ledger_.product_ambient_loss -= (heat.bottom + heat.top) * slice_area_;
      }
      ledger_.reaction += heat.source * slice_area_;
    }
  }

  // 3. Oven and belts: heater in, losses and product heat out. The heat that
  //    went into the product is exactly the heat taken from the equipment.
  advance_equipment(oven_, params_.oven.heater_power, params_.oven.heat_capacity,
                    params_.oven.loss_conductance, oven_heat, ambient, dt, ledger_);
  for (std::size_t z = 0; z < press_.size(); ++z) {
    advance_equipment(press_[z], params_.press[z].heater_power, params_.press[z].heat_capacity,
                      params_.press[z].loss_conductance, heat_to_product_[z], ambient, dt, ledger_);
  }

  time_ += dt;
}

}  // namespace panel

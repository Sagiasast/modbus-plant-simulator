#include "panel/saw.hpp"

#include <gtest/gtest.h>

#include <stdexcept>

namespace {

using panel::LineParams;
using panel::PanelLine;
using panel::Saw;

// A line at 6 m/min, and its saw, stepped together as the runner does.
struct Rig {
  explicit Rig(const LineParams& params = LineParams::reference(), double length = 3.0,
               double required = 0.9)
      : line{params}, saw{line, length, required} {
    line.set_line_speed(0.1);
  }
  void run(double seconds) {
    const int steps = static_cast<int>(seconds / 0.1 + 0.5);
    for (int k = 0; k < steps; ++k) {
      line.step(0.1);
      saw.step(line, 0.1);
    }
  }
  PanelLine line;
  Saw saw;
};

TEST(Saw, StandsBehindThePressExit) {
  const Rig rig;
  EXPECT_DOUBLE_EQ(rig.saw.position(), 6.0 + 2.0 + 24.0 + Saw::kBehindPress);
  EXPECT_EQ(rig.saw.cut(), 0U);
  EXPECT_EQ(rig.saw.panel(0).length, 0.0);  // nothing cut yet
}

TEST(Saw, CutsAPanelEveryPanelLength) {
  Rig rig;
  rig.run(29.0);  // 2.9 m
  EXPECT_EQ(rig.saw.cut(), 0U);
  EXPECT_NEAR(rig.saw.strand_past(), 2.9, 1e-9);
  rig.run(2.0);  // 3.1 m
  EXPECT_EQ(rig.saw.cut(), 1U);
  EXPECT_NEAR(rig.saw.strand_past(), 0.1, 1e-9);
  rig.run(69.0);  // 10 m
  EXPECT_EQ(rig.saw.cut(), 3U);
  EXPECT_NEAR(rig.saw.strand_past(), 1.0, 1e-9);
  EXPECT_DOUBLE_EQ(rig.saw.panel(0).length, 3.0);
}

TEST(Saw, AStandingLineIsNotCut) {
  Rig rig;
  rig.line.set_line_speed(0.0);
  rig.run(600.0);
  EXPECT_EQ(rig.saw.cut(), 0U);
  EXPECT_EQ(rig.saw.strand_past(), 0.0);
}

TEST(Saw, ANewLengthIsCutFromTheNextPanelOn) {
  Rig rig;
  rig.run(10.0);  // 1 m into the first panel
  rig.saw.set_panel_length(2.0);
  rig.run(15.0);  // 2.5 m: a saw that took the new length at once would have cut
  EXPECT_EQ(rig.saw.cut(), 0U);
  rig.run(30.0);  // 5.5 m: the first of 3 m, the second of 2 m
  EXPECT_EQ(rig.saw.cut(), 2U);
  EXPECT_DOUBLE_EQ(rig.saw.panel(0).length, 2.0);
  EXPECT_DOUBLE_EQ(rig.saw.panel(1).length, 3.0);
  EXPECT_NEAR(rig.saw.strand_past(), 0.5, 1e-9);

  rig.saw.set_panel_length(0.0);  // not a length: ignored
  rig.saw.set_panel_length(-1.0);
  rig.run(20.0);
  EXPECT_EQ(rig.saw.cut(), 3U);
  EXPECT_DOUBLE_EQ(rig.saw.panel(0).length, 2.0);
}

TEST(Saw, RemembersTheLastPanelsTheNewestFirst) {
  Rig rig;
  rig.saw.set_panel_length(2.0);
  rig.run(31.0);  // one of 3 m
  rig.saw.set_panel_length(2.5);
  rig.run(200.0);  // 23.1 m in all: 3, 2, then 2.5 each
  EXPECT_EQ(rig.saw.cut(), 9U);
  for (std::size_t i = 0; i < Saw::kKept; ++i) EXPECT_DOUBLE_EQ(rig.saw.panel(i).length, 2.5);
  EXPECT_THROW((void)rig.saw.panel(Saw::kKept), std::out_of_range);
}

TEST(Saw, ThePanelThatWasOnTheLineAtStartIsGood) {
  // The line starts threaded with panel that is fully cured.
  Rig rig;
  rig.run(65.0);
  ASSERT_EQ(rig.saw.cut(), 2U);
  EXPECT_EQ(rig.saw.rejected(), 0U);
  EXPECT_DOUBLE_EQ(rig.saw.panel(0).cure_min, 1.0);
  EXPECT_FALSE(rig.saw.panel(0).rejected);
}

TEST(Saw, RejectsAPanelThatIsCutBelowTheRequiredCure) {
  // Cold belts: the first foam that was laid on this line reaches the saw
  // 255 s later, and it is far from cured at its faces.
  Rig rig;
  rig.run(240.0);
  EXPECT_EQ(rig.saw.rejected(), 0U);
  rig.run(125.0);  // 36.5 m: 12 panels, the last ones of fresh foam
  ASSERT_EQ(rig.saw.cut(), 12U);
  EXPECT_GT(rig.saw.rejected(), 0U);
  EXPECT_TRUE(rig.saw.panel(0).rejected);
  EXPECT_LT(rig.saw.panel(0).cure_min, 0.9);
  EXPECT_GT(rig.saw.panel(0).cure_min, 0.0);
  // The panel in which the fresh foam arrived is judged by its worst part.
  const std::uint32_t before = rig.saw.rejected();

  // With nothing required, the same foam passes.
  rig.saw.set_cure_required(0.0);
  rig.run(30.0);
  EXPECT_EQ(rig.saw.cut(), 13U);
  EXPECT_EQ(rig.saw.rejected(), before);
  EXPECT_FALSE(rig.saw.panel(0).rejected);
}

TEST(Saw, ALineWithoutFoamChemistryHasNothingToRejectFor) {
  LineParams p = LineParams::reference();
  p.recipe.reset();
  Rig rig{p, 3.0, 1.0};
  rig.run(400.0);
  EXPECT_EQ(rig.saw.cut(), 13U);
  EXPECT_EQ(rig.saw.rejected(), 0U);
  EXPECT_EQ(rig.saw.panel(0).cure_min, 0.0);
}

TEST(Saw, IsDeterministic) {
  Rig a, b;
  a.run(400.0);
  b.run(400.0);
  EXPECT_EQ(a.saw.cut(), b.saw.cut());
  EXPECT_EQ(a.saw.rejected(), b.saw.rejected());
  EXPECT_EQ(a.saw.strand_past(), b.saw.strand_past());
  EXPECT_EQ(a.saw.panel(0).cure_min, b.saw.panel(0).cure_min);
}

TEST(Saw, NeedsAConveyorToStandOnAndALength) {
  LineParams p = LineParams::reference();
  const PanelLine line{p};
  EXPECT_THROW((Saw{line, 0.0, 0.9}), std::invalid_argument);
  p.cooling_length = 1.0;
  const PanelLine short_line{p};
  EXPECT_THROW((Saw{short_line, 3.0, 0.9}), std::invalid_argument);
}

}  // namespace

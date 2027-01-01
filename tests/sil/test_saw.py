"""Scenarios for the saw behind the press, and for what is seen along the line.

    python3 -m unittest discover -s tests/sil -v

The saw stands 1.5 m behind the press exit and cuts the endless strand into
panels: one every panel length of travel. It judges each panel by the least
cured foam that passed it, so the panels of a cold start-up are rejected and
those of a line at temperature are taken. Length and required cure are part
of the recipe, with the setpoints and the foam.

The plant also reports the product at 23 places along the line, and where the
front between two foams is after a change.
"""
import unittest
import urllib.error

from harness import Gateway, Plant, eventually, modbus_probe, run_controller

SPEED = 100  # mm/s, 6 m/min: 0.01 m per step of 0.1 s
LAYDOWN = 8.0  # m from the oven entry to the foam head
PRESS_EXIT = 32.0
LINE = 44.0
SPACING = 2.0  # m between two points of a profile


def sample_at(gateway: Gateway, time: float) -> dict:
    return eventually(lambda: (s := gateway.sample()).get("sim_time_s") == time and s, f"the sample at {time} s")


class CuttingTheStrand(unittest.TestCase):
    """A line that only moves: no controller, the steps granted from here."""

    def test_a_panel_is_cut_every_panel_length_of_travel(self) -> None:
        with Plant() as plant:
            self.assertEqual(plant.holding("panel_length"), 300)
            self.assertEqual(plant.holding("cure_required"), 9000)
            start = plant.state()
            self.assertEqual((start["panels_cut"], start["panels"], start["strand_past_saw_m"]), (0, [], 0.0))

            plant.write("line_speed", SPEED)
            state = plant.run_steps(1350)  # 13.5 m: four panels and half of the fifth
            self.assertEqual(state["panels_cut"], 4)
            self.assertAlmostEqual(state["strand_past_saw_m"], 1.5, delta=0.02)
            self.assertEqual([panel["length_m"] for panel in state["panels"]], [3.0] * 4)

            state = plant.run_steps(3000)  # 30 m more
            self.assertEqual(state["panels_cut"], 14)
            self.assertAlmostEqual(state["strand_past_saw_m"], 1.5, delta=0.02)
            # It remembers the last four and no more.
            self.assertEqual(len(state["panels"]), 4)

    def test_the_produced_length_grows_with_every_step(self) -> None:
        with Plant() as plant:
            plant.write("line_speed", SPEED)
            lengths = [plant.run_steps(7)["produced_m"] for _ in range(40)]
            steps = [after - before for before, after in zip(lengths, lengths[1:])]
            # 0.07 m at a time, to the centimetre: not one slice of 0.5 m now and then.
            for step in steps:
                self.assertAlmostEqual(step, 0.07, delta=0.011)
            self.assertAlmostEqual(lengths[-1], 2.8, delta=0.011)

    def test_a_new_length_is_cut_from_the_next_panel_on(self) -> None:
        with Plant() as plant, Gateway(plant) as gateway:
            plant.write("line_speed", SPEED)
            plant.run_steps(1350)  # half of the fifth panel has passed the saw
            self.assertEqual(gateway.set_panel(4.5, 0.9), {"length_m": 4.5, "cure_required": 0.9})
            self.assertEqual(plant.holding("panel_length"), 450)
            eventually(lambda: gateway.sample()["panel_length_m"] == 4.5, "the gateway to show it")
            self.assertEqual(gateway.get("/api/panel"), {"length_m": 4.5, "cure_required": 0.9})

            # The panel that was begun at 3 m is finished at 3 m ...
            state = plant.run_steps(300)
            self.assertEqual(state["panels_cut"], 5)
            self.assertEqual(state["panels"][0]["length_m"], 3.0)
            self.assertAlmostEqual(state["strand_past_saw_m"], 1.5, delta=0.02)
            # ... and the one after it is the first of 4.5 m.
            state = plant.run_steps(350)
            self.assertEqual(state["panels_cut"], 6)
            self.assertEqual([panel["length_m"] for panel in state["panels"]], [4.5, 3.0, 3.0, 3.0])
            self.assertAlmostEqual(state["strand_past_saw_m"], 0.5, delta=0.02)

            sample = sample_at(gateway, state["sim_time_s"])
            self.assertEqual(sample["panels_cut"], 6)
            self.assertEqual([panel["length_m"] for panel in sample["panels"]], [4.5, 3, 3, 3])

    def test_a_panel_the_saw_cannot_cut_is_refused(self) -> None:
        with Plant() as plant, Gateway(plant) as gateway:
            eventually(gateway.sample, "the gateway to read the plant")
            # By the gateway, before it reaches the plant ...
            for length, cure in ((1.99, 0.9), (12.01, 0.9), (0, 0.9), (-3, 0.9), (3, 1.01), (3, -0.1), (3, 90)):
                with self.assertRaises(urllib.error.HTTPError) as refused:
                    gateway.set_panel(length, cure)
                self.assertEqual(refused.exception.code, 400, (length, cure))
            with self.assertRaises(urllib.error.HTTPError) as refused:
                gateway.put("/api/panel", {"length_m": 3})  # half a panel
            self.assertEqual(refused.exception.code, 400)
            # ... and by the plant itself, whoever writes.
            for name, value in (("panel_length", 199), ("panel_length", 1201), ("cure_required", 10001)):
                with self.assertRaisesRegex(modbus_probe.ModbusError, "exception 3"):
                    plant.write(name, value)
            self.assertEqual(plant.holding("panel_length"), 300)
            self.assertEqual(plant.holding("cure_required"), 9000)
            self.assertEqual(gateway.get("/api/panel"), {"length_m": 3, "cure_required": 0.9})

            # The ends of the range can be cut.
            self.assertEqual(gateway.set_panel(2, 0), {"length_m": 2, "cure_required": 0})
            self.assertEqual(gateway.set_panel(12, 1), {"length_m": 12, "cure_required": 1})
            self.assertEqual((plant.holding("panel_length"), plant.holding("cure_required")), (1200, 10000))


class PanelsOfAStartUp(unittest.TestCase):
    """A cold line brought to temperature by the controller, then a change of
    foam, seen through the gateway. The samples are taken between two cuts."""

    HOT = 1815

    @classmethod
    def setUpClass(cls) -> None:
        cls.plant = Plant()
        cls.gateway = Gateway(cls.plant)

        def at(time: float) -> dict:
            run_controller(cls.plant, time, via=cls.gateway)
            return sample_at(cls.gateway, time)

        cls.cold = at(615)
        cls.hot = at(cls.HOT)
        cls.later = at(cls.HOT + 600)

        # A saw that asks for more than the line gives.
        cls.answer = cls.gateway.set_panel(3, 0.95)
        cls.strict = at(cls.HOT + 670)  # 248.5 m: two more cuts, half a metre before the third
        cls.gateway.set_panel(3, 0.9)
        at(cls.HOT + 675)

        # Another foam: its front starts at the foam head and travels.
        cls.gateway.set_foam("pir")
        cls.changed = cls.HOT + 680
        cls.front = [at(cls.changed + after) for after in (100, 200, 300)]
        cls.gone = at(cls.changed + 400)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.gateway.stop()
        cls.plant.stop()

    def test_the_panels_of_a_cold_line_are_rejected(self) -> None:
        self.assertEqual(len(self.cold["panels"]), 4)
        for panel in self.cold["panels"]:
            self.assertTrue(panel["rejected"], panel)
            self.assertLess(panel["cure_min"], 0.9)
            self.assertGreater(panel["cure_min"], 0.3)  # foam, if not cured
        self.assertGreater(self.cold["panels_rejected"], 4)
        self.assertLess(self.cold["panels_rejected"], self.cold["panels_cut"])

    def test_the_panels_of_a_line_at_temperature_pass(self) -> None:
        for sample in (self.hot, self.later):
            for panel in sample["panels"]:
                self.assertFalse(panel["rejected"], panel)
                self.assertGreaterEqual(panel["cure_min"], sample["cure_required"])
                self.assertEqual(panel["length_m"], 3)
        # Ten minutes at 6 m/min are 60 m: twenty panels, and none of them bad.
        self.assertEqual(self.later["panels_cut"], self.hot["panels_cut"] + 20)
        self.assertEqual(self.later["panels_rejected"], self.hot["panels_rejected"])
        self.assertGreater(self.hot["panels_rejected"], self.cold["panels_rejected"])

    def test_a_panel_is_judged_by_the_cure_that_is_required(self) -> None:
        self.assertEqual(self.answer, {"length_m": 3, "cure_required": 0.95})
        self.assertEqual(self.strict["cure_required"], 0.95)
        cut = self.strict["panels_cut"] - self.later["panels_cut"]
        self.assertEqual(cut, 2)
        self.assertEqual(self.strict["panels_rejected"], self.later["panels_rejected"] + cut)
        # The same foam as before: it is the requirement that has changed.
        self.assertEqual([panel["rejected"] for panel in self.strict["panels"]], [True, True, False, False])
        for panel in self.strict["panels"]:
            self.assertAlmostEqual(panel["cure_min"], self.later["panels"][0]["cure_min"], delta=0.005)

    def test_the_counts_and_the_strand_add_up(self) -> None:
        for sample in (self.cold, self.hot, self.later):
            strand = sample["panels_cut"] * 3 + sample["strand_past_saw_m"]
            self.assertAlmostEqual(strand, sample["sim_time_s"] * 0.1, delta=0.05)
            self.assertAlmostEqual(sample["produced_m"], sample["sim_time_s"] * 0.1, delta=0.05)
            self.assertLess(sample["strand_past_saw_m"], sample["panel_length_m"] + 0.02)

    def test_a_profile_has_23_points_along_the_line(self) -> None:
        profile = self.hot["profile"]
        self.assertEqual(profile["spacing_m"], SPACING)
        for name in ("face_c", "core_c", "cure_min"):
            self.assertEqual(len(profile[name]), 23, name)
        self.assertEqual((len(profile["face_c"]) - 1) * SPACING, LINE)

        # Where the line has a sensor, the profile reads what the sensor reads.
        oven_exit, laydown, press_exit = 3, int(LAYDOWN / SPACING), int(PRESS_EXIT / SPACING)
        self.assertAlmostEqual(profile["face_c"][oven_exit], self.hot["sheet_oven_exit_c"], delta=0.5)
        self.assertAlmostEqual(profile["face_c"][press_exit], self.hot["face_bottom_press_exit_c"], delta=0.5)
        self.assertAlmostEqual(profile["core_c"][press_exit], self.hot["core_press_exit_c"], delta=0.5)
        self.assertAlmostEqual(profile["cure_min"][press_exit], self.hot["cure_min_press_exit"], delta=0.005)

        # Before the foam there is only the sheet, and nothing to cure.
        for point in range(laydown):
            self.assertEqual(profile["core_c"][point], profile["face_c"][point], point)
            self.assertEqual(profile["cure_min"][point], 0, point)
        # The sheet comes in cold and is heated by the oven.
        self.assertLess(profile["face_c"][0], 25)
        self.assertGreater(profile["face_c"][oven_exit], 50)
        # Behind the foam head the foam cures on its way, and heats itself.
        cure = profile["cure_min"][laydown:]
        self.assertEqual(cure, sorted(cure))
        self.assertGreater(cure[-1], 0.9)
        self.assertGreater(max(profile["core_c"]), 140)

    def test_a_line_with_one_foam_has_no_front(self) -> None:
        for sample in (self.cold, self.hot, self.later, self.strict):
            self.assertEqual(sample["foam_front_m"], 0)

    def test_the_front_of_a_new_foam_travels_with_the_product(self) -> None:
        for after, sample in zip((100, 200, 300), self.front):
            self.assertEqual(sample["foam_laydown"], "pir")
            # From the foam head, at the speed of the line. The plant knows
            # it to one cross-section of 0.5 m.
            self.assertAlmostEqual(sample["foam_front_m"], LAYDOWN + 0.1 * after, delta=0.6, msg=after)
        # In the press it is the front that says which foam is where.
        self.assertEqual(self.front[1]["foam_press_exit"], "pur")  # front at 28 m
        self.assertEqual(self.front[2]["foam_press_exit"], "pir")  # front at 38 m

        # PIR reacts hotter: behind the front the core is well above what PUR
        # reached at the same place.
        before, now = self.later["profile"]["core_c"], self.front[1]["profile"]["core_c"]
        self.assertGreater(now[10], before[10] + 10.0)  # 20 m: PIR
        self.assertAlmostEqual(now[15], before[15], delta=2.0)  # 30 m: still PUR

    def test_the_front_is_gone_when_the_old_foam_has_left_the_line(self) -> None:
        self.assertEqual(self.gone["foam_front_m"], 0)
        self.assertEqual(self.gone["foam_press_exit"], "pir")


if __name__ == "__main__":
    unittest.main()

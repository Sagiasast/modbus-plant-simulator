"""Scenarios for plant and controller together.

    python3 -m unittest discover -s tests/sil -v

Every scenario runs the plant in lockstep. The controller then grants the
plant its steps, so each run is repeatable and an hour of line time takes a
few seconds. The reference line: 100 mm PUR panel at 6 m/min, oven at 60 degC,
belts at 55, 60 and 60 degC.

The controller holds temperatures, because that is what a real line can
measure. The cure of the foam at the press exit is what those temperatures
are for, so here it is the criterion the scenarios are judged by.
"""
import signal
import time
import unittest

from harness import Controller, Plant, kelvin, run_controller

OVEN = 60.0
BELTS = [55.0, 60.0, 60.0]
MIN_CURE = 0.90  # least cured point through the thickness, at the press exit


class StartUp(unittest.TestCase):
    """Cold line to steady production: 1.5 h of line time."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.plant = Plant()
        cls.before = cls.plant.state()
        cls.output = run_controller(cls.plant, 5400)
        cls.state = cls.plant.state()

    @classmethod
    def tearDownClass(cls) -> None:
        cls.plant.stop()

    def test_line_starts_cold_and_switched_off(self) -> None:
        self.assertEqual(self.before["step_count"], 0)
        self.assertAlmostEqual(self.before["oven_C"], 20.0, delta=0.01)
        self.assertEqual(self.before["line_speed_mm_s"], 0)

    def test_plant_stands_at_the_requested_time(self) -> None:
        self.assertEqual(self.state["sim_time_s"], 5400.0)
        self.assertEqual(self.state["step_count"], 54000)
        self.assertEqual(self.state["steps_pending"], 0)

    def test_temperatures_are_on_their_setpoints(self) -> None:
        self.assertAlmostEqual(self.state["oven_C"], OVEN, delta=0.05)
        for zone, setpoint in enumerate(BELTS):
            self.assertAlmostEqual(self.state["belt_C"][zone], setpoint, delta=0.05, msg=f"belt {zone}")

    def test_foam_is_cured_at_the_press_exit(self) -> None:
        self.assertGreaterEqual(self.state["cure_min_press_exit"], MIN_CURE)
        self.assertGreaterEqual(self.state["cure_core_press_exit"], 0.999)

    def test_line_runs_at_the_recipe_speed(self) -> None:
        self.assertEqual(self.state["line_speed_mm_s"], 100)
        self.assertAlmostEqual(self.state["produced_m"], 540.0, delta=0.5)

    def test_no_heater_is_stuck_at_a_limit(self) -> None:
        # Steady state: every loop is inside its range and in control.
        oven, *belts = self.plant.commands()[1:]
        self.assertTrue(0 < oven < 10000, oven)
        for command in belts:
            self.assertLess(command, 10000)

    def test_plant_never_lost_the_controller(self) -> None:
        self.assertFalse(self.state["comm_timeout"])


class Repeatable(unittest.TestCase):
    """The reason for lockstep: two runs give the same registers, bit for bit."""

    @staticmethod
    def run_once() -> list[int]:
        with Plant() as plant:
            run_controller(plant, 1800)
            return plant.raw() + plant.commands()

    def test_two_runs_give_identical_registers(self) -> None:
        first = self.run_once()
        self.assertEqual(first, self.run_once())
        self.assertEqual(first, self.run_once())


class ControllerLoss(unittest.TestCase):
    """The controller dies in production. The plant must look after itself."""

    def test_plant_switches_its_heaters_off_and_takes_them_back(self) -> None:
        with Plant() as plant:
            # --until leaves the plant as a crash would: last commands standing.
            run_controller(plant, 1800, "--comm-timeout", "5")
            self.assertGreater(plant.state()["oven_power_kW"], 5.0)

            # 4 s without a command. Reading the registers is no sign of life.
            state = plant.run_steps(40)
            self.assertFalse(state["comm_timeout"])
            self.assertGreater(state["oven_power_kW"], 5.0)

            # 6 s: past the timeout.
            state = plant.run_steps(20)
            self.assertTrue(state["comm_timeout"])
            self.assertEqual(state["oven_power_kW"], 0.0)
            self.assertEqual(state["press_power_kW"], [0.0, 0.0, 0.0])
            self.assertEqual(state["line_speed_mm_s"], 100)  # the line keeps moving

            # Ten minutes on its own: the oven cools, nothing is heated.
            state = plant.run_steps(6000)
            self.assertLess(state["oven_C"], OVEN - 10.0)

            # A controller comes back and takes over.
            run_controller(plant, 4200, "--comm-timeout", "5")
            state = plant.state()
            self.assertFalse(state["comm_timeout"])
            self.assertAlmostEqual(state["oven_C"], OVEN, delta=0.05)
            for zone, setpoint in enumerate(BELTS):
                self.assertAlmostEqual(state["belt_C"][zone], setpoint, delta=0.05)


class RecipeChange(unittest.TestCase):
    """New setpoints in production, and what they do to the cure."""

    def production(self, plant: Plant) -> dict:
        run_controller(plant, 2400)
        return plant.state()

    def test_hotter_belts_cure_the_foam_further(self) -> None:
        with Plant() as plant:
            before = self.production(plant)
            run_controller(plant, 4200, "--belts", ",".join(kelvin(t + 5.0) for t in BELTS))
            after = plant.state()
            for zone, setpoint in enumerate(BELTS):
                self.assertAlmostEqual(after["belt_C"][zone], setpoint + 5.0, delta=0.05)
            self.assertGreater(after["cure_min_press_exit"], before["cure_min_press_exit"] + 0.01)

    def test_a_faster_line_cures_the_foam_less(self) -> None:
        with Plant() as plant:
            before = self.production(plant)
            run_controller(plant, 4200, "--speed", "0.15")  # 9 m/min
            after = plant.state()
            self.assertEqual(after["line_speed_mm_s"], 150)
            # The temperature loops hold against the larger load ...
            self.assertAlmostEqual(after["oven_C"], OVEN, delta=0.05)
            self.assertAlmostEqual(after["belt_C"][0], BELTS[0], delta=0.05)
            # ... and the foam still leaves the press less cured: less time in it.
            self.assertLess(after["cure_min_press_exit"], before["cure_min_press_exit"] - 0.02)
            self.assertLess(after["cure_min_press_exit"], MIN_CURE)


class FreeRunning(unittest.TestCase):
    """Against the clock, the controller follows the plant instead of leading."""

    def test_controller_follows_the_plant_and_stops_cleanly(self) -> None:
        with Plant("--time-scale", "20", lockstep=False) as plant:
            controller = Controller(plant)
            deadline = time.monotonic() + 20.0
            while plant.state()["sim_time_s"] < 30.0:
                self.assertLess(time.monotonic(), deadline, "the plant is not running")
                time.sleep(0.05)

            state = plant.state()
            self.assertFalse(state["lockstep"])
            self.assertEqual(state["steps_pending"], 0)  # nobody grants steps here
            self.assertEqual(plant.commands(), [100, 10000, 10000, 10000, 10000])
            self.assertGreater(state["oven_C"], 21.0)
            self.assertFalse(state["comm_timeout"])

            # An orderly stop switches the heaters off and leaves the line speed.
            self.assertEqual(controller.stop(signal.SIGTERM), 0)
            self.assertIn("heaters off", controller.output)
            self.assertEqual(plant.commands(), [100, 0, 0, 0, 0])


if __name__ == "__main__":
    unittest.main()

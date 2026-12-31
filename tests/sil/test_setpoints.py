"""Scenarios for changing the recipe while the line runs.

    python3 -m unittest discover -s tests/sil -v

The setpoints live in holding registers of the plant. The controller reads
them every cycle, and the gateway writes them on request. So a recipe changes
without restarting the controller, and its control loops carry on from where
they are.
"""
import signal
import unittest
import urllib.error

from harness import Controller, Gateway, Plant, eventually, run_controller

SPEED = 0.1
OVEN = 60.0
BELTS = [55.0, 60.0, 60.0]
REFERENCE = {"line_speed_m_s": SPEED, "oven_c": OVEN, "belt_c": BELTS}


class RecipeChangeInProduction(unittest.TestCase):
    def test_new_setpoints_are_followed_without_a_restart(self) -> None:
        with Plant() as plant, Gateway(plant) as gateway:
            first = eventually(gateway.sample, "the gateway to read the plant")
            self.assertIsNone(first["setpoints"])  # nobody has set any yet
            controller = Controller(plant, via=gateway)
            try:
                before = eventually(
                    lambda: (s := gateway.sample()).get("sim_time_s", 0) >= 1800 and s, "production"
                )
                # The controller has shown the recipe it started with.
                self.assertEqual(before["setpoints"], REFERENCE)
                self.assertEqual(gateway.get("/api/setpoints"), REFERENCE)

                hotter = [t + 5.0 for t in BELTS]
                answer = gateway.set_setpoints(SPEED, OVEN, hotter)
                self.assertEqual(answer["belt_c"], hotter)
                changed = gateway.sample()["sim_time_s"]

                after = eventually(
                    lambda: (s := gateway.sample())["sim_time_s"] >= changed + 1800 and s, "the new recipe to settle"
                )
                self.assertEqual(after["setpoints"]["belt_c"], hotter)
                for zone, setpoint in enumerate(hotter):
                    self.assertAlmostEqual(after["belt_c"][zone], setpoint, delta=0.1, msg=f"belt {zone}")
                self.assertGreater(after["cure_min_press_exit"], before["cure_min_press_exit"] + 0.01)

                # The oven loop was not disturbed: a restarted controller would
                # have lost its integrator and let the oven sag by more than 1 K.
                oven = [s["oven_c"] for s in gateway.history(since=changed, limit=100000)]
                self.assertGreater(len(oven), 10)
                self.assertGreater(min(oven), OVEN - 0.1)
                self.assertLess(max(oven), OVEN + 0.1)

                # A new line speed goes out with the controller's next commands.
                gateway.set_setpoints(0.15, OVEN, hotter)
                eventually(lambda: gateway.sample()["line_speed_m_s"] == 0.15, "the new line speed")
            finally:
                code = controller.stop(signal.SIGTERM)

            self.assertEqual(code, 0)
            self.assertEqual(controller.output.count("connected"), 1)  # one process, one connection
            self.assertEqual(controller.output.count("setpoints:"), 3)  # its own, then two changes
            self.assertFalse(plant.state()["comm_timeout"])


class RecipeOfTheLine(unittest.TestCase):
    """The setpoints belong to the line, not to one run of the controller."""

    def test_a_recipe_set_before_the_controller_starts_is_taken_over(self) -> None:
        with Plant() as plant, Gateway(plant) as gateway:
            gateway.set_setpoints(SPEED, 65.0, BELTS)
            run_controller(plant, 1200, via=gateway)  # no recipe on its command line
            self.assertAlmostEqual(plant.state()["oven_C"], 65.0, delta=0.05)

            # A controller that is restarted carries on with it.
            run_controller(plant, 1800, via=gateway)
            self.assertAlmostEqual(plant.state()["oven_C"], 65.0, delta=0.05)
            self.assertEqual(gateway.get("/api/setpoints")["oven_c"], 65.0)

            # A recipe given on the command line replaces it.
            run_controller(plant, 2400, "--oven", "333.15", via=gateway)
            self.assertAlmostEqual(plant.state()["oven_C"], OVEN, delta=0.05)
            eventually(lambda: gateway.get("/api/setpoints")["oven_c"] == OVEN, "the gateway to show it")

    def test_setpoints_are_no_sign_of_life(self) -> None:
        # Somebody keeps changing the recipe, but no controller is running:
        # the plant must still switch its heaters off.
        with Plant() as plant, Gateway(plant) as gateway:
            run_controller(plant, 600, "--comm-timeout", "5", via=gateway)
            self.assertGreater(plant.state()["oven_power_kW"], 5.0)
            for step in range(10):
                gateway.set_setpoints(SPEED, OVEN + step, BELTS)
                state = plant.run_steps(10)  # 1 s each
            self.assertTrue(state["comm_timeout"])
            self.assertEqual(state["oven_power_kW"], 0.0)

    def test_impossible_setpoints_are_refused(self) -> None:
        with Plant() as plant, Gateway(plant) as gateway:
            gateway.set_setpoints(SPEED, OVEN, BELTS)
            for line_speed, oven, belts in [
                (SPEED, 600.0, BELTS),  # too hot
                (-0.1, OVEN, BELTS),  # backwards
                (SPEED, OVEN, [55.0, 60.0]),  # a zone missing
            ]:
                with self.assertRaises(urllib.error.HTTPError) as refused:
                    gateway.set_setpoints(line_speed, oven, belts)
                self.assertEqual(refused.exception.code, 400)
            # Nothing of it reached the plant.
            self.assertEqual(plant.client.read_holding(9, 5), [100, 33315, 32815, 33315, 33315])


if __name__ == "__main__":
    unittest.main()

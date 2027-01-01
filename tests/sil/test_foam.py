"""Scenarios for changing the foam while the line runs.

    python3 -m unittest discover -s tests/sil -v

The foam is part of the recipe of the line, with the setpoints. The plant
lays the new one from its next step on. The panel already in the press keeps
the foam it was made with, so for one pass through the press the line holds
both, and the press exit shows the new foam only after that.
"""
import unittest
import urllib.error

from harness import Gateway, Plant, eventually, modbus_probe, run_controller

PASS = 240  # s through 24 m of press at 6 m/min


def sample_at(gateway: Gateway, time: float) -> dict:
    return eventually(lambda: (s := gateway.sample()).get("sim_time_s") == time and s, f"the sample at {time} s")


class FoamChangeInProduction(unittest.TestCase):
    """Half an hour of PUR, then PIR, seen through the gateway."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.plant = Plant()
        cls.gateway = Gateway(cls.plant)
        run_controller(cls.plant, 1800, via=cls.gateway)
        cls.pur = sample_at(cls.gateway, 1800)

        cls.answer = cls.gateway.set_foam("pir")
        run_controller(cls.plant, 1800 + PASS - 20, via=cls.gateway)
        cls.both = sample_at(cls.gateway, 1800 + PASS - 20)
        run_controller(cls.plant, 1800 + PASS + 20, via=cls.gateway)
        cls.pir = sample_at(cls.gateway, 1800 + PASS + 20)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.gateway.stop()
        cls.plant.stop()

    def test_the_line_starts_with_the_foam_of_the_plant(self) -> None:
        for where in ("foam_selected", "foam_laydown", "foam_press_exit"):
            self.assertEqual(self.pur[where], "pur", where)

    def test_the_new_foam_is_laid_at_once(self) -> None:
        self.assertEqual(self.answer, {"foam": "pir"})
        self.assertEqual(self.both["foam_selected"], "pir")
        self.assertEqual(self.both["foam_laydown"], "pir")

    def test_the_old_foam_leaves_the_press_for_one_more_pass(self) -> None:
        self.assertEqual(self.both["foam_press_exit"], "pur")
        # And it is still the old foam, cured as before: what is poured behind
        # it has not changed what it is.
        self.assertAlmostEqual(self.both["core_press_exit_c"], self.pur["core_press_exit_c"], delta=1.0)
        self.assertAlmostEqual(self.both["cure_min_press_exit"], self.pur["cure_min_press_exit"], delta=0.01)

    def test_then_the_new_foam_arrives(self) -> None:
        self.assertEqual(self.pir["foam_press_exit"], "pir")
        self.assertEqual(self.gateway.get("/api/foam"), {"selected": "pir", "laydown": "pir", "press_exit": "pir"})
        # PIR reacts hotter: the core leaves the press well above that of PUR.
        self.assertGreater(self.pir["core_press_exit_c"], self.pur["core_press_exit_c"] + 10.0)

    def test_the_setpoints_were_not_touched(self) -> None:
        self.assertEqual(self.pir["setpoints"], self.pur["setpoints"])
        self.assertFalse(self.pir["comm_timeout"])

    def test_a_foam_that_does_not_exist_never_reaches_the_plant(self) -> None:
        for foam in ("none", "PIR", "epoxy", 2):
            with self.assertRaises(urllib.error.HTTPError) as refused:
                self.gateway.set_foam(foam)
            self.assertEqual(refused.exception.code, 400, foam)
        self.assertEqual(self.gateway.sample()["foam_selected"], "pir")

    def test_the_plant_itself_refuses_a_foam_it_does_not_have(self) -> None:
        for value in (0, 3):
            with self.assertRaisesRegex(modbus_probe.ModbusError, "exception 3"):
                self.plant.write("foam", value)


class FoamOfThePlant(unittest.TestCase):
    def test_a_plant_started_with_pir_lays_pir(self) -> None:
        with Plant("--recipe", "pir") as plant, Gateway(plant) as gateway:
            sample = eventually(gateway.sample, "the gateway to read the plant")
            for where in ("foam_selected", "foam_laydown", "foam_press_exit"):
                self.assertEqual(sample[where], "pir", where)
            self.assertEqual(plant.state()["foam_laydown"], "pir")

    def test_a_plant_without_foam_chemistry_has_none_to_choose(self) -> None:
        with Plant("--recipe", "none") as plant, Gateway(plant) as gateway:
            sample = eventually(gateway.sample, "the gateway to read the plant")
            for where in ("foam_selected", "foam_laydown", "foam_press_exit"):
                self.assertEqual(sample[where], "none", where)
            # The gateway passes the request on, the plant refuses it.
            with self.assertRaises(urllib.error.HTTPError) as refused:
                gateway.set_foam("pur")
            self.assertEqual(refused.exception.code, 502)
            self.assertEqual(gateway.sample()["foam_selected"], "none")


if __name__ == "__main__":
    unittest.main()

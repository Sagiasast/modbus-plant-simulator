"""Scenarios with the gateway between the world and the line.

    python3 -m unittest discover -s tests/sil -v

The gateway watches the plant and serves what it sees. The controller reaches
the plant through the gateway's proxy, so the gateway can break that link.
"""
import signal
import unittest

from harness import Controller, Gateway, Plant, eventually, run_controller

OVEN = 60.0
BELTS = [55.0, 60.0, 60.0]


class Watching(unittest.TestCase):
    """Half an hour of production, seen through the gateway."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.plant = Plant()
        cls.gateway = Gateway(cls.plant)
        run_controller(cls.plant, 1800, via=cls.gateway)
        cls.sample = eventually(
            lambda: (s := cls.gateway.sample()).get("sim_time_s") == 1800 and s, "the last sample"
        )
        cls.state = cls.plant.state()

    @classmethod
    def tearDownClass(cls) -> None:
        cls.gateway.stop()
        cls.plant.stop()

    def test_serves_what_the_plant_measures(self) -> None:
        s, plant = self.sample, self.state
        self.assertEqual(s["step_count"], plant["step_count"])
        self.assertTrue(s["lockstep"])
        self.assertFalse(s["comm_timeout"])
        self.assertEqual(s["oven_c"], plant["oven_C"])
        self.assertEqual(s["belt_c"], plant["belt_C"])
        self.assertEqual(s["core_press_exit_c"], plant["core_press_exit_C"])
        self.assertEqual(s["cure_min_press_exit"], plant["cure_min_press_exit"])
        self.assertEqual(s["oven_power_kw"], plant["oven_power_kW"])
        self.assertEqual(s["press_power_kw"], plant["press_power_kW"])
        self.assertEqual(s["produced_m"], plant["produced_m"])

    def test_serves_the_commands_of_the_controller(self) -> None:
        speed, oven, *belts = self.plant.commands()
        commands = self.sample["commands"]
        self.assertEqual(commands["line_speed_m_s"], speed / 1000)
        self.assertEqual(commands["oven_heater"], oven / 10000)
        self.assertEqual(commands["press_heater"], [b / 10000 for b in belts])
        self.assertEqual(commands["comm_timeout_s"], 5.0)  # set by the controller

    def test_reports_its_link_to_the_plant(self) -> None:
        self.assertEqual(self.gateway.get("/api/state")["plant"], {"connected": True})
        self.assertEqual(self.gateway.get("/healthz")["status"], "ok")

    def test_history_runs_forward_in_simulated_time(self) -> None:
        history = self.gateway.history(limit=100000)
        times = [s["sim_time_s"] for s in history]
        self.assertGreater(len(times), 10)
        self.assertEqual(times, sorted(set(times)))  # ordered, none twice
        self.assertEqual(times[-1], 1800)
        # The heat-up is in there: the oven starts cold and ends on its setpoint.
        self.assertLess(history[0]["oven_c"], 30.0)
        self.assertAlmostEqual(history[-1]["oven_c"], OVEN, delta=0.05)

    def test_history_after_a_time(self) -> None:
        recent = self.gateway.history(since=1700)
        self.assertTrue(recent)
        self.assertTrue(all(s["sim_time_s"] > 1700 for s in recent))
        self.assertEqual(self.gateway.history(since=1800), [])

    def test_watching_and_the_proxy_do_not_change_the_run(self) -> None:
        # The same half hour with no gateway at all: identical registers. The
        # gateway only reads, and reads do not disturb a lockstep run.
        with Plant() as alone:
            run_controller(alone, 1800)
            self.assertEqual(self.plant.raw(), alone.raw())
            self.assertEqual(self.plant.commands(), alone.commands())


class LinkCut(unittest.TestCase):
    """The gateway cuts the link between controller and plant, then heals it."""

    def test_plant_protects_itself_and_the_controller_comes_back(self) -> None:
        with Plant() as plant, Gateway(plant) as gateway:
            controller = Controller(plant, via=gateway)
            try:
                # Production. In lockstep the controller grants the steps, so
                # simulated time advances for as long as its link is up.
                eventually(lambda: gateway.sample().get("sim_time_s", 0) >= 1500, "production")
                self.assertEqual(gateway.get("/api/fault")["connections"], 1)

                self.assertEqual(gateway.fault("cut")["mode"], "cut")
                # The plant runs out of granted steps and stands still.
                def stands_still():
                    first = plant.state()
                    return first["steps_pending"] == 0 and plant.state()["step_count"] == first["step_count"]
                eventually(stands_still, "the plant to stand still")
                before = plant.state()
                self.assertFalse(before["comm_timeout"])
                self.assertGreater(before["oven_power_kW"], 5.0)

                # Nobody commands the line now. Let time pass: 10 s, twice the
                # timeout the controller had set.
                state = plant.run_steps(100)
                self.assertTrue(state["comm_timeout"])
                self.assertEqual(state["oven_power_kW"], 0.0)
                self.assertEqual(state["press_power_kW"], [0.0, 0.0, 0.0])
                self.assertEqual(state["line_speed_mm_s"], 100)
                # The gateway sees it, although its own link is fine.
                eventually(lambda: gateway.sample()["comm_timeout"], "the gateway to show the timeout")
                self.assertTrue(gateway.get("/api/state")["plant"]["connected"])

                # Five more minutes without heat.
                cooled = plant.run_steps(3000)
                self.assertLess(cooled["oven_C"], OVEN - 5.0)

                # Heal the link. The controller has been retrying and takes over.
                gateway.fault("none")
                resumed = cooled["sim_time_s"]
                eventually(lambda: gateway.sample()["sim_time_s"] >= resumed + 1200, "the controller to resume")
                state = plant.state()
                self.assertFalse(state["comm_timeout"])
            finally:
                code = controller.stop(signal.SIGTERM)
            self.assertEqual(code, 0)
            self.assertIn("retrying", controller.output)
            self.assertEqual(controller.output.count("connected"), 2)

            # Back on its setpoints 20 minutes after the link returned.
            self.assertAlmostEqual(state["oven_C"], OVEN, delta=0.1)
            for zone, setpoint in enumerate(BELTS):
                self.assertAlmostEqual(state["belt_C"][zone], setpoint, delta=0.1, msg=f"belt {zone}")


if __name__ == "__main__":
    unittest.main()

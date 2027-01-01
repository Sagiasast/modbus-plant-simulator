"""Scenarios with the dashboard: the page the gateway serves to a browser.

    python3 -m unittest discover -s tests/sil -v

No browser runs here. What is checked is what a browser needs to find: every
file the page asks for, and samples in the shape the page reads.
"""
import json
import re
import unittest
from pathlib import Path

from harness import DASHBOARD, REPO, Gateway, Plant, eventually, run_controller

FIXTURE = REPO / "services" / "dashboard" / "tests" / "sample.json"


def shape(value):
    """What a reader of JSON relies on: the names, and the kind of each value."""
    if isinstance(value, dict):
        return {key: shape(inner) for key, inner in value.items()}
    if isinstance(value, list):
        return [shape(inner) for inner in value]
    if isinstance(value, bool):
        return "boolean"
    if isinstance(value, (int, float)):
        return "number"
    return type(value).__name__


class Dashboard(unittest.TestCase):
    """Two minutes of production, with the page served next to the API."""

    @classmethod
    def setUpClass(cls) -> None:
        if not (DASHBOARD / "index.html").is_file():
            raise FileNotFoundError(f"{DASHBOARD} is not built, see 'Build, test, run' in README.md")
        cls.plant = Plant()
        cls.gateway = Gateway(cls.plant, "-web", str(DASHBOARD))
        run_controller(cls.plant, 120, via=cls.gateway)
        cls.sample = eventually(
            lambda: (s := cls.gateway.sample()).get("sim_time_s") == 120 and s, "the last sample"
        )

    @classmethod
    def tearDownClass(cls) -> None:
        cls.gateway.stop()
        cls.plant.stop()

    def test_every_file_the_page_asks_for_is_served(self) -> None:
        status, kind, page = self.gateway.fetch("/")
        self.assertEqual(status, 200)
        self.assertTrue(kind.startswith("text/html"), kind)

        # From the page to its style sheet and script, and from each script
        # to the ones it imports, until nothing new is named.
        wanted = set(re.findall(r'(?:href|src)="([^"]+)"', page))
        self.assertIn("js/main.js", wanted)
        self.assertIn("style.css", wanted)
        seen: set[str] = set()
        while wanted - seen:
            path = (wanted - seen).pop()
            seen.add(path)
            status, kind, text = self.gateway.fetch("/" + path)
            self.assertEqual(status, 200, path)
            if path.endswith(".js"):
                self.assertIn("javascript", kind, path)
                folder = Path(path).parent
                for imported in re.findall(r'from "(\./[^"]+)"', text):
                    wanted.add((folder / imported).as_posix())
            else:
                self.assertTrue(kind.startswith("text/css"), f"{path}: {kind}")
        self.assertGreaterEqual(len(seen), 5, seen)  # the page is more than one script

    def test_a_real_sample_has_the_shape_the_page_reads(self) -> None:
        # The page's tests read this file as "what the gateway sends". Here the
        # real plant, controller and gateway say whether that is still true.
        fixture = json.loads(FIXTURE.read_text())
        # How many panels the saw has cut by now is not part of the shape:
        # one panel has the shape of every other.
        sample = dict(self.sample)
        panels, known = sample.pop("panels"), fixture.pop("panels")
        self.assertEqual(shape(sample), shape(fixture))
        self.assertGreater(len(panels), 0)
        for panel in panels:
            self.assertEqual(shape(panel), shape(known[0]))

    def test_the_api_is_still_the_api(self) -> None:
        self.assertEqual(self.gateway.get("/api/state")["plant"], {"connected": True})
        status, _kind, _text = self.gateway.fetch("/api/nothing")
        self.assertEqual(status, 404)
        status, _kind, _text = self.gateway.fetch("/js/nothing.js")
        self.assertEqual(status, 404)

    def test_a_thinned_history_ends_at_the_newest_sample(self) -> None:
        # How the page loads an hour of history without its full weight.
        # A lockstep run is over in a moment, so the gateway has seen only
        # some of it: enough to thin, however many that is.
        full = self.gateway.history(limit=100000)
        thin = self.gateway.history(limit=100000, every=3)
        self.assertGreater(len(full), 3)
        self.assertEqual(len(thin), (len(full) + 2) // 3)
        self.assertEqual(thin[-1], full[-1])
        self.assertEqual(thin, full[(len(full) - 1) % 3 :: 3])


class WithoutADashboard(unittest.TestCase):
    def test_a_gateway_started_without_the_page_serves_none(self) -> None:
        with Plant() as plant, Gateway(plant) as gateway:
            status, _kind, _text = gateway.fetch("/")
            self.assertEqual(status, 404)
            self.assertEqual(gateway.get("/healthz")["status"], "ok")


if __name__ == "__main__":
    unittest.main()

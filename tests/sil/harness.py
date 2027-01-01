"""Start the services as processes and look at what they do.

Software in the loop: the real `plant_server`, `controller` and `gateway`,
talking Modbus TCP and HTTP over the loopback interface. Standard library
only.

The binaries are taken from the default build directories, or from the
environment variables PLANT_SERVER, CONTROLLER and GATEWAY. The built page of
the dashboard is taken from services/dashboard/dist, or from DASHBOARD.
"""
import json
import os
import re
import signal
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))

import modbus_probe  # noqa: E402  (the Modbus client the tools already have)

PLANT_SERVER = Path(os.environ.get("PLANT_SERVER", REPO / "build" / "plant_server"))
CONTROLLER = Path(os.environ.get("CONTROLLER", REPO / "build-controller" / "controller"))
GATEWAY = Path(os.environ.get("GATEWAY", REPO / "build-gateway" / "gateway"))
DASHBOARD = Path(os.environ.get("DASHBOARD", REPO / "services" / "dashboard" / "dist"))

INPUT_COUNT = modbus_probe.INPUT_COUNT
HOLDING = modbus_probe.HOLDING
KELVIN = 273.15


def _binary(path: Path) -> str:
    if not path.is_file():
        raise FileNotFoundError(f"{path} is not built, see 'Build, test, run' in README.md")
    return str(path)


class Plant:
    """A `plant_server` on a free port, stopped when the block is left."""

    def __init__(self, *args: str, lockstep: bool = True) -> None:
        command = [_binary(PLANT_SERVER), "--port", "0", *args]
        if lockstep:
            command.append("--lockstep")
        self._process = subprocess.Popen(command, stdout=subprocess.PIPE, text=True)
        # Port 0 lets the system pick one. The first line of output names it.
        line = self._process.stdout.readline()
        match = re.search(r"port (\d+)", line)
        if not match:
            self._process.kill()
            raise RuntimeError(f"plant_server did not start: {line!r}")
        self.port = int(match.group(1))
        # Keep reading, so the plant never blocks on a full pipe.
        self._drain = threading.Thread(target=self._process.stdout.read, daemon=True)
        self._drain.start()
        self.client = modbus_probe.Client("127.0.0.1", self.port)

    def __enter__(self) -> "Plant":
        return self

    def __exit__(self, *_exc: object) -> None:
        self.stop()

    def stop(self) -> None:
        self.client.close()
        if self._process.poll() is None:
            self._process.send_signal(signal.SIGTERM)
            self._process.wait(timeout=10)
        self._process.stdout.close()

    # ---- registers ---------------------------------------------------------
    def raw(self) -> list[int]:
        """Every input register, as the plant sends them."""
        return self.client.read_input(0, INPUT_COUNT)

    def state(self) -> dict:
        """Input registers as engineering values, see modbus_probe.decode."""
        return modbus_probe.decode(self.raw())

    def holding(self, name: str) -> int:
        """One holding register by its name, as the plant holds it."""
        return self.client.read_holding(HOLDING[name], 1)[0]

    def commands(self) -> list[int]:
        """Holding registers 0 to 4: line speed and the four heater commands."""
        return self.client.read_holding(0, 5)

    def write(self, name: str, *values: int) -> None:
        self.client.write(HOLDING[name], list(values))

    def run_steps(self, steps: int) -> dict:
        """Grant steps from here, with no controller running, and wait for them."""
        return modbus_probe.run_lockstep(self.client, steps, poll=0.0005)


class Gateway:
    """A `gateway` process watching a plant, with its proxy for the controller."""

    def __init__(self, plant: Plant, *args: str) -> None:
        self._process = subprocess.Popen(
            [
                _binary(GATEWAY),
                "-plant", f"127.0.0.1:{plant.port}",
                "-listen", "127.0.0.1:0",
                "-proxy", "127.0.0.1:0",
                "-poll", "5ms",
                *args,
            ],
            stdout=subprocess.PIPE,
            text=True,
        )
        # Port 0 lets the system pick. The first lines of output name them.
        ports = {}
        while len(ports) < 2:
            line = self._process.stdout.readline()
            if not line:
                self._process.kill()
                raise RuntimeError("gateway did not start")
            match = re.match(r"gateway: (proxy|http) on \S*:(\d+)", line)
            if match:
                ports[match.group(1)] = int(match.group(2))
        self.proxy_port = ports["proxy"]
        self.url = f"http://127.0.0.1:{ports['http']}"
        self._drain = threading.Thread(target=self._process.stdout.read, daemon=True)
        self._drain.start()

    def __enter__(self) -> "Gateway":
        return self

    def __exit__(self, *_exc: object) -> None:
        self.stop()

    def stop(self) -> None:
        if self._process.poll() is None:
            self._process.send_signal(signal.SIGTERM)
            self._process.wait(timeout=10)
        self._process.stdout.close()

    def get(self, path: str):
        with urllib.request.urlopen(self.url + path, timeout=5) as response:
            return json.load(response)

    def fetch(self, path: str) -> tuple[int, str, str]:
        """Status, content type and text of any path, also of one that fails."""
        try:
            with urllib.request.urlopen(self.url + path, timeout=5) as response:
                return response.status, response.headers.get("Content-Type", ""), response.read().decode()
        except urllib.error.HTTPError as error:
            return error.code, error.headers.get("Content-Type", ""), error.read().decode()

    def sample(self) -> dict:
        """The newest sample, or an empty dict before the first one."""
        return self.get("/api/state")["sample"] or {}

    def history(self, **query: object) -> list[dict]:
        text = "&".join(f"{key}={value}" for key, value in query.items())
        return self.get("/api/history" + ("?" + text if text else ""))

    def put(self, path: str, body: dict) -> dict:
        """PUT a JSON body. A refusal raises urllib.error.HTTPError."""
        request = urllib.request.Request(self.url + path, data=json.dumps(body).encode(), method="PUT")
        with urllib.request.urlopen(request, timeout=5) as response:
            return json.load(response)

    def fault(self, mode: str, delay_ms: int = 0) -> dict:
        """Put a fault on the controller's link: "none", "cut" or "delay"."""
        return self.put("/api/fault", {"mode": mode, "delay_ms": delay_ms})

    def set_setpoints(self, line_speed: float, oven: float, belts: list[float]) -> dict:
        """A new recipe for the running line: m/s and degrees Celsius."""
        return self.put("/api/setpoints", {"line_speed_m_s": line_speed, "oven_c": oven, "belt_c": belts})

    def set_foam(self, foam: str) -> dict:
        """Choose the foam the plant lays from now on: "pur" or "pir"."""
        return self.put("/api/foam", {"foam": foam})

    def set_panel(self, length: float, cure_required: float) -> dict:
        """What the saw cuts from the next panel on: metres, and the cure a
        panel needs as a fraction."""
        return self.put("/api/panel", {"length_m": length, "cure_required": cure_required})


def eventually(condition, what: str, timeout: float = 30.0):
    """Wait for something another process brings about. Returns its value."""
    deadline = time.monotonic() + timeout
    while True:
        value = condition()
        if value:
            return value
        if time.monotonic() > deadline:
            raise TimeoutError(f"timed out waiting for {what}")
        time.sleep(0.01)


class Controller:
    """A `controller` process against a plant, directly or through the
    gateway's proxy (`via`)."""

    def __init__(self, plant: Plant, *args: str, via: "Gateway | None" = None) -> None:
        port = via.proxy_port if via else plant.port
        self._process = subprocess.Popen(
            [_binary(CONTROLLER), "--port", str(port), "--log-every", "0", *args],
            stdout=subprocess.PIPE,
            text=True,
        )
        self.output = ""

    def wait(self, timeout: float = 120.0) -> int:
        """Wait for a controller started with --until. Returns its exit code."""
        self.output, _ = self._process.communicate(timeout=timeout)
        return self._process.returncode

    def stop(self, sig: int = signal.SIGTERM) -> int:
        self._process.send_signal(sig)
        return self.wait(timeout=10)


def run_controller(plant: Plant, until: float, *args: str, via: "Gateway | None" = None) -> str:
    """Run the controller until the plant reaches `until` seconds of simulated
    time. In lockstep the controller grants the steps, so afterwards the plant
    stands at exactly that time. Returns the controller's output."""
    controller = Controller(plant, "--until", str(until), *args, via=via)
    code = controller.wait()
    if code != 0:
        raise RuntimeError(f"controller failed with {code}:\n{controller.output}")
    return controller.output


def kelvin(celsius: float) -> str:
    return f"{celsius + KELVIN:.2f}"

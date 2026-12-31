"""Start the plant and the controller as processes and look at the registers.

Software in the loop: the real `plant_server` and the real `controller`,
talking Modbus TCP over the loopback interface. Standard library only.

The binaries are taken from the default build directories, or from the
environment variables PLANT_SERVER and CONTROLLER.
"""
import os
import re
import signal
import subprocess
import sys
import threading
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))

import modbus_probe  # noqa: E402  (the Modbus client the tools already have)

PLANT_SERVER = Path(os.environ.get("PLANT_SERVER", REPO / "build" / "plant_server"))
CONTROLLER = Path(os.environ.get("CONTROLLER", REPO / "build-controller" / "controller"))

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

    def commands(self) -> list[int]:
        """Holding registers 0 to 4: line speed and the four heater commands."""
        return self.client.read_holding(0, 5)

    def write(self, name: str, *values: int) -> None:
        self.client.write(HOLDING[name], list(values))

    def run_steps(self, steps: int) -> dict:
        """Grant steps from here, with no controller running, and wait for them."""
        return modbus_probe.run_lockstep(self.client, steps, poll=0.0005)


class Controller:
    """A `controller` process against a plant."""

    def __init__(self, plant: Plant, *args: str) -> None:
        self._process = subprocess.Popen(
            [_binary(CONTROLLER), "--port", str(plant.port), "--log-every", "0", *args],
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


def run_controller(plant: Plant, until: float, *args: str) -> str:
    """Run the controller until the plant reaches `until` seconds of simulated
    time. In lockstep the controller grants the steps, so afterwards the plant
    stands at exactly that time. Returns the controller's output."""
    controller = Controller(plant, "--until", str(until), *args)
    code = controller.wait()
    if code != 0:
        raise RuntimeError(f"controller failed with {code}:\n{controller.output}")
    return controller.output


def kelvin(celsius: float) -> str:
    return f"{celsius + KELVIN:.2f}"

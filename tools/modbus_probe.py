#!/usr/bin/env python3
"""Talk to plant_server from the command line. Standard library only.

    python3 tools/modbus_probe.py status
    python3 tools/modbus_probe.py write line_speed 100
    python3 tools/modbus_probe.py write press_heater 5000 10000 10000
    python3 tools/modbus_probe.py write panel_length 450   # the saw cuts 4.5 m from the next panel on
    python3 tools/modbus_probe.py lockstep 600        # run 600 steps and wait for them

Register names, addresses and units follow docs/register-map.md. Values are
the raw register values, for example 100 for 100 mm/s.
"""
import argparse
import socket
import struct
import sys
import time

HOLDING = {
    "line_speed": 0,
    "oven_heater": 1,
    "press_heater": 2,  # three registers
    "run_mode": 5,
    "step_grant": 6,
    "time_scale": 7,
    "comm_timeout": 8,
    "setpoint_line_speed": 9,
    "setpoint_oven": 10,
    "setpoint_belt": 11,  # three registers
    "foam": 14,  # 1: PUR, 2: PIR
    "panel_length": 15,  # cm, 200 to 1200
    "cure_required": 16,  # 0.01 %
}
HOLDING_COUNT = 17
INPUT_COUNT = 116
FOAM = {0: "none", 1: "pur", 2: "pir"}
PANELS_KEPT = 4
PANEL_STATUS = {1: "good", 2: "rejected"}  # 0: no panel yet
PROFILE_POINTS = 23
PROFILE_SPACING_M = 2.0


class ModbusError(Exception):
    pass


class Client:
    """Modbus TCP client for the four function codes the plant serves."""

    def __init__(self, host: str, port: int, timeout: float = 5.0) -> None:
        self._socket = socket.create_connection((host, port), timeout=timeout)
        self._socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self._transaction = 0

    def close(self) -> None:
        self._socket.close()

    def _receive(self, count: int) -> bytes:
        data = b""
        while len(data) < count:
            chunk = self._socket.recv(count - len(data))
            if not chunk:
                raise ModbusError("the plant closed the connection")
            data += chunk
        return data

    def _exchange(self, pdu: bytes) -> bytes:
        self._transaction = (self._transaction + 1) & 0xFFFF
        # Header: transaction id, protocol id 0, bytes that follow, unit id.
        self._socket.sendall(struct.pack(">HHHB", self._transaction, 0, len(pdu) + 1, 1) + pdu)
        transaction, protocol, length, _unit = struct.unpack(">HHHB", self._receive(7))
        answer = self._receive(length - 1)
        if transaction != self._transaction or protocol != 0:
            raise ModbusError("response does not match the request")
        if answer[0] & 0x80:
            raise ModbusError(f"exception {answer[1]} for function {answer[0] & 0x7F}")
        return answer

    def _read(self, function: int, address: int, count: int) -> list[int]:
        answer = self._exchange(struct.pack(">BHH", function, address, count))
        return list(struct.unpack(f">{count}H", answer[2 : 2 + 2 * count]))

    def read_holding(self, address: int, count: int) -> list[int]:
        return self._read(0x03, address, count)

    def read_input(self, address: int, count: int) -> list[int]:
        return self._read(0x04, address, count)

    def write(self, address: int, values: list[int]) -> None:
        if len(values) == 1:
            self._exchange(struct.pack(">BHH", 0x06, address, values[0]))
        else:
            self._exchange(
                struct.pack(f">BHHB{len(values)}H", 0x10, address, len(values), 2 * len(values), *values)
            )


def decode(raw: list[int]) -> dict[str, object]:
    """Input registers as engineering values."""

    def word32(at: int) -> int:
        return (raw[at] << 16) | raw[at + 1]  # high word first

    def celsius(at: int) -> float:
        return round(raw[at] / 100.0 - 273.15, 2)

    # The panels the plant remembers, the last one cut first. A place it has
    # not filled yet is left out.
    panels = [
        {
            "length_m": raw[34 + i] / 100.0,
            "cure_min": raw[38 + i] / 10000.0,
            "status": PANEL_STATUS.get(raw[42 + i], raw[42 + i]),
        }
        for i in range(PANELS_KEPT)
        if raw[42 + i] != 0
    ]

    return {
        "map_version": raw[0],
        "lockstep": bool(raw[1] & 1),
        "comm_timeout": bool(raw[1] & 2),
        "sim_time_s": word32(2) / 1000.0,
        "step_count": word32(4),
        "steps_pending": raw[6],
        "oven_C": celsius(7),
        "belt_C": [celsius(8 + zone) for zone in range(3)],
        "sheet_oven_exit_C": celsius(11),
        "sheet_laydown_C": celsius(12),
        "face_bottom_press_exit_C": celsius(13),
        "face_top_press_exit_C": celsius(14),
        "core_press_exit_C": celsius(15),
        "cure_min_press_exit": raw[16] / 10000.0,
        "cure_core_press_exit": raw[17] / 10000.0,
        "oven_power_kW": raw[18] / 100.0,
        "press_power_kW": [raw[19 + zone] / 100.0 for zone in range(3)],
        "line_speed_mm_s": raw[22],
        "produced_m": word32(23) / 100.0,
        "overruns": raw[25],
        "worst_lateness_ms": raw[26] / 10.0,
        "foam_laydown": FOAM.get(raw[27], raw[27]),
        "foam_press_exit": FOAM.get(raw[28], raw[28]),
        "panels_cut": word32(29),
        "panels_rejected": word32(31),
        "strand_past_saw_m": raw[33] / 100.0,
        "panels": panels,
        # A point every PROFILE_SPACING_M, the first at the oven entry.
        "profile_face_C": [celsius(46 + i) for i in range(PROFILE_POINTS)],
        "profile_core_C": [celsius(69 + i) for i in range(PROFILE_POINTS)],
        "profile_cure_min": [raw[92 + i] / 10000.0 for i in range(PROFILE_POINTS)],
        "foam_front_m": raw[115] / 100.0,  # 0: one foam on the line
    }


def run_lockstep(client: Client, steps: int, poll: float = 0.005) -> dict[str, object]:
    """Grant `steps` and return the measurements once the plant has run them."""
    target = decode(client.read_input(0, INPUT_COUNT))["step_count"] + steps
    remaining = steps
    while remaining > 0:  # a grant is one 16-bit register
        grant = min(remaining, 60000)
        client.write(HOLDING["step_grant"], [grant])
        remaining -= grant
    while True:
        state = decode(client.read_input(0, INPUT_COUNT))
        if state["steps_pending"] == 0 and state["step_count"] >= target:
            return state
        time.sleep(poll)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=1502)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("status", help="print every measurement and command")
    write = commands.add_parser("write", help="write one or more holding registers")
    write.add_argument("name", choices=sorted(HOLDING))
    write.add_argument("values", type=int, nargs="+")
    lockstep = commands.add_parser("lockstep", help="switch to lockstep and run N steps")
    lockstep.add_argument("steps", type=int)
    args = parser.parse_args()

    client = Client(args.host, args.port)
    try:
        if args.command == "write":
            client.write(HOLDING[args.name], args.values)
        elif args.command == "lockstep":
            client.write(HOLDING["run_mode"], [1])
            run_lockstep(client, args.steps)
        for key, value in decode(client.read_input(0, INPUT_COUNT)).items():
            print(f"{key:26} {value}")
        holding = client.read_holding(0, HOLDING_COUNT)
        print(f"{'holding (raw registers)':26} {holding}")
    except ModbusError as error:
        print(f"modbus_probe: {error}", file=sys.stderr)
        return 1
    finally:
        client.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())

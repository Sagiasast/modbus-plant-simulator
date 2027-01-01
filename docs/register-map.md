# Register map

Version 3. Written by `plant_server --print-register-map`, do not edit by hand.

The plant is a Modbus TCP server. This map is the contract between the plant and
everything that talks to it: controller, gateway, test scenarios and the ESP32.

- A register holds an unsigned 16-bit integer: the value in the unit given below,
  rounded and saturated to 0 to 65535.
- A 32-bit value takes two registers, high word first.
- Temperatures are absolute. 0.01 K reaches 655.35 K, far above anything on the line.
- Addresses are zero-based, as they appear in the protocol.

## Holding registers: commands, settings and the recipe

Read with function code 03, written with 06 or 16. A write of a value outside the
stated range is refused with exception 03 and changes nothing.

- Registers 0 to 4 are the commands. The controller writes them every cycle, and
  only a write to them counts as a sign of life for `comm_timeout`.
- Registers 5 to 8 are settings of the plant service.
- Registers 9 to 13 are the setpoints. The plant does not use them. It keeps them
  for the controller, which reads them every cycle, so they can be changed while
  the controller runs. Writing them is not a sign of life.
- Register 14 is the foam. Together with the setpoints it is the recipe of the line,
  what its operator chooses. The plant acts on it itself: it is its foam head that
  lays the foam. Writing it is not a sign of life either.

| Address | Name | Unit | Description |
|---|---|---|---|
| 0 | `line_speed` | mm/s | Line speed command. The plant clamps it to its maximum. |
| 1 | `oven_heater` | 0.01 % | Oven heater command, 0 to 10000. |
| 2 to 4 | `press_heater[0..2]` | 0.01 % | Heater command of each press zone, 0 to 10000. |
| 5 | `run_mode` | - | 0: free running against the clock. 1: lockstep, the plant only runs granted steps. |
| 6 | `step_grant` | steps | Write N to let the plant run N more steps in lockstep mode. Grants add up. Reads 0. |
| 7 | `time_scale` | % | Speed of simulated time in free-running mode. 100: real time. 0: as fast as possible. |
| 8 | `comm_timeout` | 0.1 s | Simulated time without a write to `line_speed` or a heater command after which the heaters are forced off. Reads do not count. 0: never. |
| 9 | `setpoint_line_speed` | mm/s | Line speed the controller is asked to run. Kept by the plant, not used by it. |
| 10 | `setpoint_oven` | 0.01 K | Oven temperature the controller is asked to hold. 0: not set yet. |
| 11 to 13 | `setpoint_belt[0..2]` | 0.01 K | Belt temperature of each press zone the controller is asked to hold. 0: not set yet. |
| 14 | `foam` | - | Foam that is laid from now on. 1: PUR. 2: PIR. What is already in the press keeps its own. Reads 0 on a plant started without foam chemistry, which refuses 1 and 2. |

## Input registers: measurements

Read with function code 04. One read returns values from the same simulation step.

| Address | Name | Unit | Description |
|---|---|---|---|
| 0 | `map_version` | - | Version of this register map. |
| 1 | `status` | bits | Bit 0: lockstep mode. Bit 1: communication timeout, heaters forced off. |
| 2 to 3 | `sim_time` | ms | Simulated time since start. |
| 4 to 5 | `step_count` | steps | Simulation steps since start. |
| 6 | `steps_pending` | steps | Granted steps not yet run (lockstep mode). |
| 7 | `oven_temperature` | 0.01 K | Air temperature in the preheating oven. |
| 8 to 10 | `belt_temperature[0..2]` | 0.01 K | Belt temperature of each press zone. |
| 11 | `sheet_oven_exit` | 0.01 K | Bottom sheet at the oven exit. |
| 12 | `sheet_laydown` | 0.01 K | Bottom sheet just before the foam lay-down. |
| 13 | `face_bottom_press_exit` | 0.01 K | Bottom facing at the press exit. |
| 14 | `face_top_press_exit` | 0.01 K | Top facing at the press exit. |
| 15 | `core_press_exit` | 0.01 K | Foam mid-plane at the press exit. Simulator only: no sensor reaches it on a real line. |
| 16 | `cure_min_press_exit` | 0.01 % | Gelling conversion at the least cured point through the thickness, at the press exit. Simulator only. |
| 17 | `cure_core_press_exit` | 0.01 % | Gelling conversion at the mid-plane, at the press exit. Simulator only. |
| 18 | `oven_power` | 10 W | Oven heater power. |
| 19 to 21 | `press_power[0..2]` | 10 W | Heater power of each press zone. |
| 22 | `line_speed_actual` | mm/s | Line speed after clamping. |
| 23 to 24 | `produced_length` | cm | Panel that has left the line since start. |
| 25 | `overruns` | steps | Steps that finished after their deadline (free-running mode). |
| 26 | `worst_lateness` | 0.1 ms | Largest lateness of a step so far. |
| 27 | `foam_laydown` | - | Foam that is being laid. 0: none. 1: PUR. 2: PIR. |
| 28 | `foam_press_exit` | - | Foam of the panel at the press exit, same values. After a change it follows `foam_laydown` one pass through the press later. |

## Running a test in lockstep

1. Start the plant with `--lockstep`, so it stands at step 0. Writing `run_mode` = 1
   to a running plant also works, but it stops at whatever step it had reached.
2. Write the commands for the next interval.
3. Write `step_grant` = N.
4. Read the input registers until `steps_pending` is 0 and `step_count` has grown by N.

The plant then stands still at an exact step, so the same sequence of writes gives
the same measurements on every run.

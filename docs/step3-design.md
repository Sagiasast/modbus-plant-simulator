# Step 3 design: the controller

What was decided for the controller and the scenarios, and why. Read this
before changing `services/controller` or `tests/sil`, or starting the gateway.

## Shape

```
  PlantLink ─── Session ─── LineController ─── PiController x4
  (Modbus TCP)  (cycle)     (setpoints)        (control law)
```

- `PiController` and `LineController` are the control law: arithmetic on a
  few doubles, usable in a constant expression.
- `Session` is one control cycle against a plant: when a cycle is due, what
  is read and written, who grants steps. It reaches the plant through the
  `PlantLink` interface and never sees a socket or a clock.
- `modbus::TcpLink` is that interface over Modbus TCP. The protocol is pure
  functions, bytes in and bytes out, with the socket code around them.
- The register map is the plant's `panel/registers.hpp`. The controller is
  built against that header and nothing else of the plant.

Everything left of the socket has no heap, no clock and no I/O. That is the
part that moves to the ESP32 in step 5, behind a Modbus RTU `PlantLink`.

## Decisions

**Temperatures are controlled, cure is the criterion.** The controller feeds
back oven and belt temperatures, which a real line measures. The cure at the
press exit exists only in the simulator, and it answers a change in belt
temperature up to four minutes late: the press is 24 m long. A loop closed on
it could not move to hardware and would be slow or unstable. Cure is what the
setpoints are chosen for, and the scenarios assert it.

**Setpoints are a fixed recipe.** Line speed, oven and three belt
temperatures, given on the command line. Choosing them for a cure target, by a
slow outer loop or by a model of the foam, is a later step.

**PI with conditional integration.** A heat-up runs for 25 minutes at full
power. The integral only moves while the output is inside 0..1, or when the
error drives it back towards that range, so it does not charge during the
heat-up and the overshoot stays under 0.5 K. The gains follow the SIMC rule
for a process that is close to an integrator, see `Gains::reference()`.

**The controller takes its time from the plant.** It has no clock. A cycle is
due when the plant's `step_count` has advanced by the control period, 10 steps
by default, and the time step of the control law is the difference in
`sim_time`. A cycle that comes late integrates over the time that really
passed. Against the clock the controller polls the plant every 20 ms.

**In lockstep the controller owns time.** It writes its commands, then grants
the plant exactly one period of steps, then waits for them. Commands always
land on the same step, so plant and controller together are repeatable bit
for bit. A scenario bounds a run with `--until`: the controller stops at that
simulated time without a further write, and the plant stands at an exact
step. Nothing else may grant steps while a controller runs. With no
controller running, a scenario grants steps itself.

**Commands are written every cycle.** The plant's communication timeout only
counts command writes, so an unchanged command is still sent. The controller
sets `comm_timeout` when it connects, 5 s by default, and refuses a value
below two control periods.

**Two ways to stop.** On SIGTERM or SIGINT the controller writes all heaters
to 0 and leaves the line speed. With `--until` it leaves everything as it is,
which is what a crash looks like to the plant. The controller-loss scenario
uses the second.

**A lost link is retried.** Any failed request closes the connection and the
controller reconnects once a second. The integrators keep their state. After
a reconnect, or when the step count has gone backwards because the plant was
restarted, the next cycle runs at once with a time step of 0.

**The scenarios need no test framework.** `tests/sil` is `unittest` from the
standard library, with the Modbus client of `tools/modbus_probe.py`. It starts
the two binaries as processes on a free port.

## What was found

- Reference run, PUR at 6 m/min: every temperature on its setpoint within
  0.05 K after 30 minutes, least cured point 0.904 at the press exit.
- Belts 5 K hotter: 0.930. Line at 9 m/min: 0.839, below the 0.90 the
  scenarios ask for.
- At 9 m/min the last press zone is heated by the foam: heater at 0 %, belt
  0.65 K above its setpoint. With the PIR recipe zones 1 and 2 sit 0.2 K and
  2.95 K above theirs. The controller cannot cool, and the plant has no
  cooling to command.

## Known limits

- The controller cannot be given new setpoints while it runs. A recipe change
  is a restart, which resets the integrators.
- The line runs at recipe speed from the first second, also during heat-up.
  A real line would wait for its temperatures.
- One plant, one unit id, IPv4 only.
- The stand-in thermal masses in `line_controller_test.cpp` are not the plant
  model. The scenarios are the test against the real one.

## What the gateway can rely on

- Reads are free: they do not feed the plant's timeout and do not disturb a
  lockstep run.
- The gateway must not write commands or grant steps while a controller runs.
- `tests/sil/harness.py` starts a plant and a controller in a few lines.

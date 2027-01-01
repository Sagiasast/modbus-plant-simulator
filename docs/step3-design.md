# Step 3 design: controller, scenarios and gateway

What was decided for the controller, the scenarios and the gateway, and why.
Read this before changing `services/controller`, `services/gateway` or
`tests/sil`, or starting the dashboard.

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

**Setpoints are a recipe, chosen by hand.** Line speed, oven and three belt
temperatures. Choosing them for a cure target, by a slow outer loop or by a
model of the foam, is a later step.

**Setpoints live in the plant's registers.** Holding registers 9 to 13, new in
register map version 2. The plant does nothing with them: it is the one
Modbus server on the line, so it keeps them for the controller, which stays a
pure client. That matters for step 5, where the controller is the master on an
RS485 bus and could not be reached by anyone. On a real line they would sit in
the PLC; here the plant plays the part of its register store.

**The foam is the other half of the recipe.** Holding register 14, new in
register map version 3: 1 for PUR, 2 for PIR. Unlike the setpoints, the plant
acts on it itself, because the foam head is part of the plant. The model keeps
the formulation with every cross-section, so a change travels with the
product: input registers 27 and 28 report the foam that is laid and the foam
at the press exit, and they differ for one pass through the press. A plant
started with `--recipe none` has no chemistry, reports 0 and refuses both
foams. Like a setpoint, a foam write is no sign of life. The controller does
not read the foam yet: the setpoints stay as they are across a change, and
choosing them to suit the foam is part of the cure-target step.

**The panel is the third part.** Holding registers 15 and 16, new in register
map version 4: the length the saw cuts the panels to, in cm, and the cure a
panel needs at its least cured point. The plant acts on them itself, like the
foam: the saw is part of the plant. It starts with 3 m and 90 %, and refuses
a length outside 2 to 12 m and a cure above 100 % with exception 03. A new
length is cut from the next panel on, so a panel is never shorter or longer
than somebody asked for. Writing them is no sign of life.

The same version adds what the saw and the line have to show, input registers
29 to 115: the panels cut and rejected, the strand past the saw, the last
four panels with length, cure and status, three profiles of 23 points along
the line (sheet or facing, foam mid-plane, least cure), and the place of the
front between two foams. All 116 input registers still fit one read, so a
sample is still from one simulation step. `produced_length` now grows with
every step, to the centimetre, and not by one cross-section of 0.5 m at a
time.

- The controller reads them before every cycle. New ones take effect with the
  next cycle and the integrators keep their state, so a loop that is holding
  its temperature is not disturbed by a change somewhere else.
- The registers always show what the controller works to. It writes its own
  there when the plant holds none, which is all zeros, or impossible ones,
  outside 0 to 200 degC.
- A recipe on the command line is written once, when the controller first
  connects. After that, and after every reconnect, what the plant holds wins:
  the operator's change is not undone by a link that came back.
- A setpoint write is no sign of life. The plant's timeout only counts writes
  to the commands, registers 0 to 4.
- The controller works to the values as the registers hold them, 0.01 K and
  1 mm/s, not to the digits of its command line.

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

- A change of setpoints in a lockstep run is not repeatable to the step: it
  arrives when the gateway writes it, which is a matter of wall-clock time.
  The scenarios set a recipe before the controller starts, or allow for it.
- A setpoint steps to its new value. There is no ramp.
- The line runs at recipe speed from the first second, also during heat-up.
  A real line would wait for its temperatures.
- One plant, one unit id, IPv4 only.
- The stand-in thermal masses in `line_controller_test.cpp` are not the plant
  model. The scenarios are the test against the real one.

## The gateway

```
  dashboard, scenarios ──HTTP, WebSocket──> api ── store <── poller ──Modbus──> plant
  controller ──Modbus──> proxy ─────────────────────────────────────Modbus──> plant
```

- `poller` owns the gateway's connection to the plant and feeds the `store`.
- `store` is a ring of samples behind one mutex, with subscriptions for
  whoever wants every new sample.
- `api` serves the store, and the fault of the `proxy`.
- `proxy` forwards the controller's connection to the plant.

**The gateway cannot command the plant.** A command write would feed the
plant's communication timeout and hide a dead controller, and a step grant
would break a lockstep run. This is by construction, not by discipline: the
connection that polls the plant cannot write at all, and the one that writes
setpoints is opened with a range of registers and refuses every other address
before a byte is sent. A scenario checks that a run with the gateway attached
gives the same registers as one without it.

**Setpoints are changed as a whole.** `PUT /api/setpoints` needs line speed,
oven and all three belts, checks them, and writes the five registers in one
request, so the controller never sees half a recipe. The answer is what was
written; the controller takes it over with its next cycle.

**The foam has a request of its own.** `PUT /api/foam` takes `pur` or `pir`
by name and writes the one register through a client that can write nothing
else. It is kept apart from the setpoints so that `PUT /api/setpoints` means
what it meant before, and because the two are taken up by different parts of
the line: the setpoints by the controller, the foam by the plant.

**So has the panel.** `PUT /api/panel` needs both the length and the required
cure, checks them against the range the plant takes, and writes registers 15
and 16 in one request through a client that can write those two and nothing
else. The answer is what the registers now hold. `GET /api/panel` serves them
from the last sample.

**A sample says what became of the product.** Besides the counts it carries
`panels`, the panels the plant remembers, newest first, and only those that
exist: an empty list before the first cut, never `null`. A panel status the
gateway has no name for fails the whole sample, like an unknown foam: it is
not passed on as good or bad. `profile` has a fixed 23 points with their
spacing, so a reader needs no geometry of its own to place them. The CSV
record gets the counts and the panel length, not the profiles.

**Faults are injected on the controller's own connection.** The controller is
pointed at the proxy instead of the plant. "cut" closes the forwarded
connections and answers no new one; "delay" holds every request back. The
plant's timeout and the controller's reconnect then do their real work. In
docker compose the controller always goes through the proxy, so the gateway is
on the control path there: if it dies, the plant's timeout takes the heaters.

**In lockstep, a cut link stops time.** The controller grants the steps, so
with its link cut the plant stands still and the timeout, which counts
simulated time, never trips. A scenario that cuts the link grants steps itself
while the link is down, and stops when it heals the link.

**Samples follow the wall clock.** The poller reads every 200 ms and records
a sample when any register has changed. Against the clock that is five
samples a second. In a lockstep run at full speed it is a sample every few
minutes of line time, and none while the plant stands still. The history is
kept by simulated time.

**A slow client is dropped.** Adding a sample never waits. A subscriber whose
buffer of 64 samples is full is removed and its WebSocket closed.

**No dependencies.** The server side of WebSocket is written by hand from RFC
6455: handshake, unfragmented frames, ping and close. Its test has its own
client, also from the RFC, so the two are not checked against shared code.

**One register map, three languages.** `plant_server --print-register-map-go`
writes `services/gateway/internal/registers/registers_gen.go` from the C++
header, and a test of the plant fails when the file is out of date. The Python
tools still carry their own copy of the addresses.

### Known limits of the gateway

- No authentication. Anyone who reaches port 8080 can cut the controller's
  link. Fine for a simulator on a developer machine, not beyond it.
- The history is lost when the gateway restarts, unless `-csv` was given.
- WebSocket messages are not fragmented and not compressed, and there is no
  origin check.

## What the dashboard can rely on

- `GET /api/state` for the first paint, `GET /api/ws` for live values, and
  `GET /api/history` to fill the charts after a reconnect.
- `PUT /api/setpoints` to change the recipe. Every sample carries the
  setpoints the plant holds, `null` until somebody has set them.
- `PUT /api/foam` and `PUT /api/panel` for the rest of the recipe. Every
  sample carries the panels the saw has cut, the profile along the line and
  the front of a new foam.
- The field names of a sample are tested and are the interface.
- `sample` is `null` and `plant.connected` is false until the plant was read.
- `tests/sil/harness.py` starts a plant, a gateway and a controller in a few
  lines.

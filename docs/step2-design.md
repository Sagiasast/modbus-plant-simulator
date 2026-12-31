# Step 2 design: the plant as a service

What was decided for step 2, and why. Read this before changing
`services/plant` or starting step 3.

## Shape

```
            network thread                         main thread
  clients ── ModbusServer ── modbus::respond ── Exchange ── Runner ── PanelLine
             (sockets)       (bytes in/out)     (mutex)     (loop)    (model)
```

- `PanelLine` is the model. It is only ever touched by the thread that calls
  `Runner::iterate()`. It has no locks and must not get any.
- `Exchange` is the only shared object. It holds the two register images.
  The loop fetches a full image of commands before a step and publishes a full
  image of measurements after it. The mutex is held for those copies only.
- `modbus::respond` is the protocol as a pure function, bytes in and bytes
  out, with no sockets. It is tested without a network.
- `ModbusServer` is one thread with `poll()` over all clients. It collects
  bytes per connection until a frame is complete, because TCP has no message
  boundaries.

## Decisions

**Hand-written Modbus TCP subset, no library.** Function codes 03, 04, 06 and
16, which is all the map needs. It is about 100 lines of protocol and keeps the
service free of dependencies.

**The register map is a contract with its own file.** `registers.hpp` is the
source, `docs/register-map.md` is generated from it by
`plant_server --print-register-map`, and a test fails if the two differ.
Scales are fixed per value. 32-bit values take two registers, high word first.
Bump `kMapVersion` on any change to an existing register.

**Start-up state: everything off.** Heaters and line speed are 0 until a
client writes. `plant_headless` keeps its built-in thermostats and remains the
batch tool; `plant_server` has none.

**Two run modes.**

- Free running: an absolute schedule, deadline k = start + k · period, so
  sleep jitter does not add up to drift. A late step is counted. More than one
  period late, the schedule is re-anchored instead of bursting to catch up.
  `time_scale` changes the period, never the simulated step.
- Lockstep: the plant runs exactly the steps a client grants and then stands
  still. A simulated-time register alone would not make tests repeatable,
  because a write to a free-running plant lands on whichever step is next.
  Start with `--lockstep` to stand at step 0.

**A step grant is an event, not a level.** Writing N to `step_grant` adds N to
a budget and the register reads 0. Otherwise two quick writes of the same
value could not be told apart from one.

**The communication timeout is on the plant side.** A controller that has lost
the link cannot switch anything off, so the fail-safe has to sit where the
actuators are, as it does in real remote I/O. `comm_timeout` counts simulated
time since the last accepted write to `line_speed` or a heater command.
Reads, step grants and settings do not count: a gateway that polls the
measurements must not hide a dead controller, and a test that polls
`steps_pending` must not change when the timeout trips, or a lockstep run
would stop being repeatable. A controller therefore has to rewrite its
commands every cycle, even when they have not changed. Default 0: hold the
last command. When it trips, heater commands are forced to 0 and status bit 1
is set. The line speed is left alone. The stored commands are kept, and the
next command write brings the heaters back.

**Timing is tested with an injected clock.** `Runner` takes a `Clock`
interface. The tests use one they move by hand, so schedule, overruns and
re-anchoring are checked exactly and never depend on how busy the machine is.
One loose test uses the real clock.

**No `std::jthread`, no `std::format`.** Apple's standard library lags on
both, and the code has to build with it. Threads are `std::thread` with a
`std::atomic<bool>` stop flag.

## Known limits

- The mutex in `Exchange` is held for well under a microsecond, but a mutex is
  not a hard real-time primitive. Good for this simulator, not a pattern for a
  control loop with a deadline in microseconds.
- No unit-id filtering and no per-connection idle timeout. Up to 8 clients.
- IPv4 only.
- The server answers a request before the loop has seen it. A write is
  acknowledged first and takes effect on the next step.
- Simulated sensors are ideal: no lag, no noise. Real pyrometers and
  thermocouples would add both, and the controller in step 3 should not be
  tuned against perfect signals for long.

## What step 3 can rely on

- `tools/modbus_probe.py` is an independent client in about 150 lines of
  standard-library Python. Its `Client` and `run_lockstep` are the seed for
  the pytest scenarios.
- A lockstep run is repeatable across processes: two servers given the same
  writes return the same input registers.
- One step costs about 0.1 ms of CPU for 100 ms of simulated time, so a
  lockstep test covers an hour of line time in a few seconds.
- `cure_min_press_exit` is the quality output. With cold belts it stays near
  0.56 after five minutes; with the belts at 60 °C it reaches about 0.91.

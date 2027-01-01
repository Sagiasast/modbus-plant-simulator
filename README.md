# panel-line-sim

A real-time thermal simulator of a continuous sandwich-panel line: two steel
sheets are preheated, polyurethane foam is laid between them, and the panel
cures in a heated double-belt press.

It is built as a set of small services: a C++20 plant model, a controller that
only sees the plant over the network, a Go gateway, Python test scenarios and
a dashboard in the browser.

Status: **step 4 of 5**. The plant model with its foam chemistry runs as a
service on Modbus TCP, the controller holds the oven and belt temperatures
over that link, and the gateway serves what happens on the line as REST and
WebSocket, and as a dashboard. Scenarios run them together.

![The dashboard: state of the system, the line from the side with its live values, temperatures over time, and the setpoints](docs/dashboard.jpg)

![Side view of the line: coils, preheating oven, foam lay-down, double-belt press, saw](docs/line.svg)

The line is a generic one. Dimensions, coefficients and reaction rates are
typical values, not those of a particular manufacturer or foam system.

## Services

| Service | Language | Role | Status |
|---|---|---|---|
| `services/plant` | C++20 | Line model, fixed-rate loop, Modbus TCP server | done |
| `services/controller` | C++20 | Temperature loops for oven and belts, line speed, Modbus TCP client | done |
| `services/gateway` | Go | Records telemetry, serves REST and WebSocket to the dashboard and the tests, injects faults | done |
| `tests/sil` | Python | Software-in-the-loop: scenarios against the three services as running processes | done |
| `services/dashboard` | TypeScript | The operator's page: the line live, its history, setpoints and faults. Served by the gateway | done |
| `firmware/esp32` | C++ | The controller on hardware, Modbus RTU over RS485 | step 5 |

The plant and the controller stay in C++ because they run the timed loops. Go
is used where the work is concurrent I/O with no deadline.

## The model

**Tracked cross-sections.** The product is followed as it travels: a
cross-section enters every 0.5 m, moves with the line speed and exchanges heat
with whatever station it is in. Conduction along the line is ignored, the
moving product carries heat orders of magnitude faster.

**Before the foam: two bare sheets.** A 0.5 mm sheet is uniform through its
thickness, so each one is a single heat capacity $C = \rho c d$ per unit area,
heated from both faces:

$$
C \frac{dT}{dt} = 2 h \, (T_{air} - T)
$$

**After the foam: a 1D column through the panel.** Conduction in the foam core
on 41 nodes, with each steel facing lumped into its end node:

$$
\rho c \frac{\partial T}{\partial t} = k \frac{\partial^2 T}{\partial z^2} + S,
\qquad
C_{skin} \frac{dT_{face}}{dt} = h \, (T_{ext} - T_{face}) - q_{foam}
$$

$T_{ext}$ is the belt temperature inside the press and the hall temperature
after it. $S$ is the heat of the foam reactions.

**Foam chemistry.** Every foam node carries four numbers: the conversion of
the polyol $X_g$, of the water $X_w$, the trimerised share of the isocyanate
$X_t$, and the share of the blowing agent that has boiled off. Three reactions
compete for the isocyanate groups, each with an Arrhenius rate constant
$k = A \, e^{-E/RT}$:

$$
\frac{dX_g}{dt} = k_g \, c_{NCO} \, (1 - X_g), \qquad
\frac{dX_w}{dt} = k_w \, c_{NCO} \, (1 - X_w), \qquad
\frac{dn_t}{dt} = k_t \, n_{NCO}
$$

| Reaction | Chemistry | In the recipe |
|---|---|---|
| Gelling | isocyanate + polyol → urethane | builds the polymer, main heat source |
| Blowing | isocyanate + water → urea + CO₂ | gas and heat |
| Trimerisation | 3 isocyanate → isocyanurate | PIR only, starts once the foam is hot |

The pentane does not react. It boils off across a temperature range and takes
its latent heat out of the foam. Catalysts are not species, they are what sets
the prefactors $A$. Surfactant and flame retardant only count as mass.

Two recipes are built in: `Recipe::pur()` (polyether polyol, index 1.2) and
`Recipe::pir()` (polyester polyol, index 2.5, with trimerisation). In an
adiabatic cup test from 22 °C they gel after about 50 s and end at 151 °C and
181 °C. **The rate constants are illustrative.** They give realistic times and
temperatures but belong to no real product, and have to be fitted to a cup
test of the actual foam system.

**Equipment.** The oven and each of the three press zones are one thermal mass
with a heater, a loss to the hall and the heat exchanged with the product.

Conduction and the equipment are integrated with backward Euler and are stable
for any step. The reactions take the temperature from the start of the step,
which is accurate for steps well below a second, the range a real-time loop
runs at.

Assumptions to know about: radiation is folded into the heat-transfer
coefficients (it is small at these temperatures), the foam has its final
thickness and properties from the lay-down on (the rise is roadmap step 1d),
and a press zone is one temperature although real slat belts circulate through
the whole press.

## Reference run

100 mm PUR panel at 6 m/min, oven at 60 °C, belts at 55, 60 and 60 °C, started
from a cold line. `plant_headless` is the batch tool: it has proportional
thermostats built in and needs no controller.

![Equipment heat-up, product temperatures and cure along the line](docs/run.png)

- The sheets leave the oven at 54 to 56 °C and reach the foam at about 47 °C.
- The foam mid-plane heats itself to 151 °C within the first 10 m of the press
  and stays there. Almost none of that heat reaches the facings during the
  4 minutes in the press, the foam insulates its own core.
- The mid-plane is fully cured early. The foam next to the facings sits at
  belt temperature, reacts more slowly and is 91 % cured at the press exit.
  That layer is what the belt temperature and the line speed have to get right.
- From the second press zone on the panel heats the belts. Their heaters drop
  below 1 kW, and with the PIR recipe the last zone drifts above its setpoint
  with the heater off: it would need cooling.

Start with the PIR foam with `--recipe pir`, or with the conduction-only model
with `--recipe none`.

**The foam can be changed while the line runs.** Every cross-section keeps the
formulation it was laid with and goes on reacting by it. After a change from
PUR to PIR the foam head lays PIR at once, and for one pass through the press,
4 minutes at 6 m/min, the press holds both: PUR ahead, PIR behind it. The
first PUR panels leave as they would have without the change.

**A saw cuts the strand into panels.** It stands 1.5 m behind the press exit
and cuts every panel length of travel, 3 m unless another length between 2
and 12 m is chosen. A new length is cut from the next panel on. Each panel is
judged by the least cured foam that passed the saw in it: below the required
cure, 0.90 unless chosen otherwise, it is counted as rejected. So the panels
of a cold start-up are rejected and those of a line at temperature are taken.
The plant remembers the last four panels, and it reports the product at 23
places along the line, 2 m apart, and where the front between two foams is
after a change.

## The plant service

`plant_server` steps the model every 100 ms and serves Modbus TCP on port 1502.
The [register map](docs/register-map.md) is the contract for everything that
talks to it, and [the design note](docs/step2-design.md) explains the choices.

Two threads share one small object. The main thread runs the loop and is the
only one that touches the model. The network thread serves the clients. They
meet in an exchange of two register images and nowhere else.

There are two run modes:

- **Free running.** The plant follows the clock on an absolute schedule, so
  sleep jitter does not add up to drift. Late steps are counted and reported.
  `time_scale` runs simulated time faster or slower.
- **Lockstep.** The plant runs exactly the steps a client grants and then
  stands still. Tests use this: the same writes give the same measurements on
  every run, and an hour of line time takes a few seconds.

Everything starts switched off. If the controller writes no command for longer
than `comm_timeout`, the plant forces its heaters off by itself, as remote I/O
does on a real line. Reads do not count as a sign of life.

```sh
./build/plant_server --lockstep &
python3 tools/modbus_probe.py write line_speed 100
python3 tools/modbus_probe.py write press_heater 10000 10000 10000
python3 tools/modbus_probe.py lockstep 3000      # five simulated minutes
```

The Modbus protocol is written by hand on plain sockets: four function codes,
one `poll()` loop for all clients, no library.

## The controller

`controller` is a Modbus TCP client of the plant. Once per second of simulated
time it reads the equipment temperatures, runs one PI loop for the oven and
one for each press zone, and writes the heater commands and the line speed.
[The design note](docs/step3-design.md) explains the choices.

- **It controls temperatures, not cure.** Oven and belt temperatures are what
  a real line measures. No sensor reaches into the foam, so the cure at the
  press exit is not a feedback signal. It is what the setpoints are chosen
  for, and what the scenarios judge a run by.
- **It has no clock of its own.** The plant's step count says when a cycle is
  due, and the time step of the control law is the simulated time that
  passed. So it follows the plant at any time scale.
- **In lockstep it owns time.** After writing its commands it grants the plant
  one control period of steps and waits for them. Plant and controller
  together are then repeatable bit for bit.
- **It writes its commands every cycle**, changed or not. That is the sign of
  life the plant's communication timeout watches. The controller sets that
  timeout to 5 s when it connects.
- **The control law is separate from the sockets.** PI loops, register codec
  and cycle logic use no heap, no clock and no I/O, so the same code can run
  on the ESP32 in step 5.

The heaters can only heat. Where the curing foam warms a belt above its
setpoint, the loop sits at 0 % and the belt stays warmer: the last zone runs
0.65 K high at 9 m/min, and 2.95 K high with the PIR recipe.

```sh
./build/plant_server --lockstep &
./build-controller/controller --until 5400      # 1.5 h of line time in seconds
python3 tools/modbus_probe.py status
```

**Setpoints can be changed while the controller runs.** They live in five
holding registers of the plant. The controller reads them before every cycle,
and its loops carry on from where they are: a restart is not needed and no
integrator is reset. The gateway writes them on request, see below.

A recipe can also be given at start, in the units of `plant_headless`:
`--speed 0.1 --oven 333.15 --belts 328.15,333.15,333.15`. It is then written to
the plant. Without one the controller takes over what the plant holds, or
writes its defaults if nobody has set any. Setpoints outside 0 to 200 °C are
refused, and the controller writes back the ones it uses.

## The gateway

`gateway` is how everything that is not the controller reaches the line. It
reads the plant over Modbus TCP five times a second, keeps the recent history
in memory, and serves it over HTTP on port 8080.

| Request | Answer |
|---|---|
| `GET /api/state` | The newest sample and whether the plant can be reached |
| `GET /api/history?since=S&limit=N` | The newest N samples after simulated time S, oldest first |
| `GET /api/ws` | WebSocket: the newest sample at once, then every new one |
| `GET /api/fault` | The fault on the controller's link |
| `PUT /api/fault` | Set it: `{"mode":"none"}`, `{"mode":"cut"}` or `{"mode":"delay","delay_ms":500}` |
| `GET /api/setpoints` | The setpoints the plant holds |
| `PUT /api/setpoints` | A new recipe: `{"line_speed_m_s":0.1,"oven_c":60,"belt_c":[55,60,60]}` |
| `GET /api/foam` | The foam that was chosen, the one being laid and the one leaving the press |
| `PUT /api/foam` | Another foam from now on: `{"foam":"pur"}` or `{"foam":"pir"}` |
| `GET /api/panel` | What the saw is asked to cut: the length of a panel and the cure it needs |
| `PUT /api/panel` | Another panel from the next cut on: `{"length_m":3.0,"cure_required":0.9}`, 2 to 12 m and 0 to 1 |
| `GET /healthz` | The gateway is up |

A sample is every measurement and command in engineering units: degrees
Celsius, kW, heater commands and cure as fractions. It also carries what the
saw has cut (`panels_cut`, `panels_rejected`, and the last four `panels`,
newest first), the `profile` of the product along the line, and the place of
the front between two foams, `foam_front_m`.

- **It never commands the plant.** The only registers it can write are the
  recipe of the line, which is what an operator chooses: the five setpoints,
  the foam, and the panel the saw cuts. Each has a Modbus client of its own that refuses any other
  address before a byte is sent. A command write would look like a live
  controller to the plant's timeout, and a step grant would break a lockstep
  run. The recipe is neither.
- **Faults happen on the real path.** The controller connects to the plant
  through a proxy in the gateway, on port 1503. Cutting or delaying that link
  makes the real failure happen: the plant's timeout and the controller's
  reconnect are tested as they work, not simulated.
- **A stuck client is dropped, not waited for.** Each WebSocket client has a
  small buffer. One that stops reading loses its connection, and neither the
  recording nor the other clients are held up.
- **No dependencies.** Modbus and the server side of WebSocket are written by
  hand on the standard library, and the image is one static binary and the
  files of the dashboard, 9 MB together.
- **The register map is generated.** `registers_gen.go` is written by
  `plant_server --print-register-map-go`, and a test of the plant fails if it
  differs from the C++ header.

`-csv FILE` records every sample to a file. A plant that stands still in
lockstep gives no new samples. `-web FOLDER` serves the dashboard from that
folder at `/`. `GET /api/history` also takes `every=K` and then keeps each
K-th sample, ending at the newest: a long history for a chart.

```sh
./build/plant_server &
./build-gateway/gateway &
./build-controller/controller --port 1503 &      # through the gateway's proxy
curl localhost:8080/api/state
curl -X PUT -d '{"line_speed_m_s":0.1,"oven_c":60,"belt_c":[60,65,65]}' localhost:8080/api/setpoints
curl -X PUT -d '{"foam":"pir"}' localhost:8080/api/foam      # PIR from now on
curl -X PUT -d '{"length_m":4.5,"cure_required":0.9}' localhost:8080/api/panel   # 4.5 m panels
curl -X PUT -d '{"mode":"cut"}' localhost:8080/api/fault     # heaters drop after 5 s
curl -X PUT -d '{"mode":"none"}' localhost:8080/api/fault    # the controller comes back
```

## The dashboard

`http://localhost:8080` shows the line in a browser. It is a page of static
files that the gateway serves, and it uses nothing but the gateway's API.

- **The state of the system** in four signs: the stream from the gateway, the
  plant, the controller's link and the heaters. When the plant forces its
  heaters off, a banner says so.
- **The line from the side**, to scale along its length: coils, oven, foam
  head, the double-belt press with its three zones, the saw and its table.
  Each heated unit carries its temperature, setpoint, heater and power; the
  sheets and the panel carry their temperatures where they are measured.
- **The drawing runs with the line.** Sheets, coils and belts move at the
  line speed over the length produced, the saw cuts where the plant's saw
  does, and the cut panels leave on the table. A heater glows as it works,
  the foam rises behind the foam head, a change of foam travels through the
  press as a front, and a panel that was cut below the required cure is
  marked with its cure. A fault on the controller's link is written under
  the press. With reduced motion asked for, nothing moves between samples.
- **The panel coloured by foam, temperature or cure**, from the profile the
  plant reports every 2 m. Pointing at a place on the line tells what the
  product is like there, and on the table what became of that panel.
- **Three charts** over the last 5, 15 or 60 minutes of line time:
  temperatures with their setpoints, cure at the press exit, and heaters.
  They show the values under the pointer, can be read with the arrow keys,
  and each opens as a table.
- **Setpoints**: a form that writes the whole recipe, the foam (PUR or PIR)
  included. It shows what the plant stored, which for the line speed is in
  steps of 0.06 m/min. After a change of foam the drawing names the foam at
  the foam head and the one at the press exit, which differ for one pass.
- **Panel**: the length the saw cuts to, and the cure a panel needs to pass.
- **Fault on the controller's link**: none, cut or delay.

It is written in TypeScript with no framework and no library at run time: the
charts are drawn as SVG by hand. The TypeScript compiler is the only
dependency, and only for building.

- **Line time, not clock time.** The charts run on the time of the line, so a
  plant that runs at ten times real time or in lockstep still gives a true
  picture.
- **What comes in is checked once.** The page reads each sample by the names
  of its fields. `services/dashboard/tests/sample.json` is one real sample:
  the page's tests read it, a test of the gateway compares it with what the
  gateway writes, and a scenario compares it with what the running services
  send. A renamed field fails a test and not a chart.
- **A heater that is forced off is shown as off.** The plant keeps the last
  command in its registers while its timeout holds the heaters down. The page
  shows what the heater does.
- **Old values step back.** Without the gateway or the plant the last values
  stay on screen, dimmed.

```sh
npm --prefix services/dashboard ci           # once: the TypeScript compiler
npm --prefix services/dashboard run build    # writes services/dashboard/dist
./build/plant_server --time-scale 10 &       # ten times real time, to see something soon
./build-gateway/gateway -web services/dashboard/dist &
./build-controller/controller --port 1503 &
open http://localhost:8080
```

## Build, test, run

```sh
cmake -S services/plant -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure

cmake -S services/controller -B build-controller -G Ninja
cmake --build build-controller
ctest --test-dir build-controller --output-on-failure

go test -C services/gateway -race ./...
go build -C services/gateway -o ../../build-gateway/gateway ./cmd/gateway

npm --prefix services/dashboard ci
npm --prefix services/dashboard test
npm --prefix services/dashboard run build

python3 -m unittest discover -s tests/sil -v   # the services together

./build/plant_headless --out out        # batch run with built-in thermostats
python3 tools/plot_run.py out
```

Or in containers:

```sh
docker compose build     # compiles and runs the unit tests inside the images
docker compose up        # plant on localhost:1502, gateway on localhost:8080
open http://localhost:8080                       # the dashboard
curl localhost:8080/api/state

TIME_SCALE=10 docker compose up                  # the line at ten times real time
RECIPE=pir docker compose up                     # start with the PIR foam
```

## What the tests check

| Test | Reference |
|---|---|
| Column, convective faces | series solution, within 0.02 K |
| Column, steady state | series resistance of contact, foam and air |
| Column, steel facing | lumped exponential response |
| Column, source term | uniform heating at the rate $S / \rho c$ |
| Column, convergence | first order in time, second order in space |
| Chemistry, isothermal gelling | closed-form second-order kinetics, within 1e-4 |
| Chemistry, cup test | ends at the adiabatic temperature, within 0.05 K for PUR |
| Chemistry, heat | returned heat equals the enthalpy of what reacted and boiled |
| Chemistry, bounds | conversions and isocyanate stay valid for any step size |
| Line, sheets in oven and gap | analytic profile along the line, within 0.05 K |
| Line, first law | equipment and product budgets close to 1e-9, reaction heat included |
| Line, determinism | two runs give bit-identical states |
| Line, real time | `step()` makes zero heap allocations |
| Line, foam change | the new foam travels with the product, the old one in the press reacts on unchanged, the energy budgets still close |
| Registers | scaling, saturation, word order; the generated document matches the code |
| Modbus protocol | byte-exact responses, every exception path, refused writes change nothing |
| Runner, schedule | exact deadlines with an injected clock: no drift, overruns, re-anchoring |
| Runner, lockstep | exactly the granted steps; the same script gives identical registers |
| Runner, timeout | heaters drop out when requests stop and return with the next one |
| Runner, foam | a new foam is laid at once and reaches the press exit one pass later; a plant without chemistry has none to choose |
| Saw | a panel every panel length, a new length from the next panel on; a panel is judged by its least cured part; deterministic |
| Runner, saw and profile | panels, rejects and the strand behind the saw in the registers; the product along the line; the foam front; produced length in centimetres |
| Server | real TCP: split and merged frames, garbage, vanishing clients, client limit |
| Service, real time | loop and protocol handler make zero heap allocations |
| PI loop | proportional and integral action, output limits, no wind-up at either limit |
| Line controller | setpoints reached with under 0.5 K overshoot, held against load changes, heater off where the product heats |
| Controller cycle | one cycle per period of plant steps, time step from the plant, grants in lockstep, restart and shutdown |
| Controller setpoints | taken over from the plant, changed while running with integrators kept, impossible ones refused |
| Modbus client | byte-exact requests, every refused response; real TCP against a stand-in server, timeouts |
| Scenario, start-up | cold line to setpoints within 0.05 K, least cured point at least 0.90 at the press exit |
| Scenario, repeatability | three runs of plant and controller give identical registers |
| Scenario, controller loss | plant drops its heaters after the timeout, a new controller takes over |
| Scenario, recipe change | hotter belts cure further, a faster line cures less |
| Scenario, free running | controller follows the plant against the clock and stops with heaters off |
| Gateway, Modbus | byte-exact requests, refused and missing responses, timeouts; writes only inside the range it was given |
| Gateway, samples | every register decoded, panels and profiles included; another map version, a short image or an unknown foam or panel status is refused |
| Gateway, store | ring order, history by time and limit, a stuck subscriber is dropped without waiting |
| Gateway, poller | one sample per change, a lost plant is reported and found again |
| Gateway, proxy | passes through unchanged, cut drops and refuses, delay holds requests back |
| Gateway, API | field names, history queries with thinning, fault, setpoint, foam and panel requests; WebSocket handshake, stream, ping, close |
| Gateway, page | the dashboard is served next to the API with its headers, and not without `-web` |
| Dashboard, samples | a real sample is read field by field; a gateway that speaks differently is named |
| Dashboard, history | order by line time, repeats left out, a restarted plant starts anew, merged with the gateway's history |
| Dashboard, charts | thinning keeps every peak; axis and time marks on round numbers; a share stays within 0 to 100 % |
| Dashboard, recipe | units of the form, decimal comma, limits; what cannot be meant is named and not sent |
| Dashboard, line | a heater forced off counts as off; time in the press from its length and the speed |
| Dashboard, motion | the drawing runs at line speed between samples and never backwards; it rests when the line is not heard from |
| Dashboard, saw and product | the blade, the strand and the panels on the table from what the plant reports; the product between two places of the profile; colour scales; which foam lies where; the fault in words |
| Scenario, watching | the gateway serves what the plant measures and does not change a lockstep run |
| Scenario, link cut | the gateway cuts the link, the plant drops its heaters, the controller reconnects |
| Scenario, recipe in production | new setpoints through the gateway are followed without a restart, the oven loop is not disturbed |
| Scenario, recipe of the line | setpoints survive a controller restart, are no sign of life, impossible ones are refused |
| Scenario, foam change | PIR chosen through the gateway during PUR production: laid at once, at the press exit one pass later and hotter; foams that do not exist are refused |
| Scenario, saw | a panel every panel length of travel, a new length from the next panel on; start-up panels rejected, hot ones taken; impossible panels refused; the profile along the line, and the front of a new foam travelling with the product |
| Scenario, dashboard | every file the page asks for is served; a sample of the running services has the shape the page reads |

CI builds with GCC and Clang, runs the tests again under AddressSanitizer,
UBSan and ThreadSanitizer, drives the running service with the Python client,
tests the gateway with the Go race detector, type-checks and tests the
dashboard, runs the scenarios with the services as processes, and builds the
container images.

## Roadmap

1. Plant model and unit tests. **Done.**
   - 1b. Elmer reference: 2D cross-sections that the 1D model cannot resolve,
     the ribs of a profiled roof panel and the side joint. Fit the effective
     coefficients to it and keep the curves as regression data for CI.
   - 1c. Foam chemistry at fixed foam thickness. **Done.**
   - 1d. Foam rise: density, thickness and conductivity follow the gas that
     the blowing reaction and the pentane produce. Fit the rate constants to
     cup-test data of a real foam system.
2. Fixed-rate loop and Modbus TCP server in the plant. **Done.**
3. Controller, Go gateway, Python SIL scenarios in CI.
   - 3a. Controller: PI loops on oven and belt temperatures. **Done.**
   - 3b. Scenarios for plant and controller. **Done.**
   - 3c. Go gateway: telemetry, REST and WebSocket, fault injection. **Done.**
   - 3d. Setpoints that can be changed while the controller runs. **Done.**
   - 3e. Foam chosen while the line runs, PUR or PIR. **Done.**
   - 3f. A saw that cuts the strand into panels and rejects the uncured
     ones; the product seen along the whole line. **Done.**
   - 3g. Setpoints chosen for a cure target instead of by hand.
4. Dashboard.
   - 4a. Web page in TypeScript, served by the gateway. **Done.**
   - 4b. Qt/QML operator panel that runs natively, on the same API.
5. ESP32 controller over RS485, hardware in the loop.

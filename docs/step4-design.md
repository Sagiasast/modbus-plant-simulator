# Step 4a: the dashboard in the browser

What was built in `services/dashboard`, and why it is built this way. The
README says how to use it.

## Shape

```
browser ──GET /, /style.css, /js/*.js──────────> gateway   (static files, -web)
browser ──GET /api/ws (WebSocket)──────────────> gateway   one sample per change
browser ──GET /api/history, /api/state, /api/fault
browser ──PUT /api/setpoints, /api/fault───────> gateway ──> plant, proxy
```

| File | What it holds | Tested by |
|---|---|---|
| `src/model.ts` | Shape of the gateway's answers and their checks, the history, chart arithmetic, the recipe form's rules, the lengths of the line, the foam. No browser needed | 35 unit tests under Node |
| `src/api.ts` | The requests and the reconnecting stream | types, scenarios on the gateway's side |
| `src/chart.ts` | A line chart as SVG: axes, lines, setpoints, pointer and keyboard readout, table | types, by hand in a browser |
| `src/line-view.ts` | The line from the side as SVG, with the live values on it | types, by hand in a browser |
| `src/main.ts` | The page: chips, tiles, the line, charts, the two forms | types, by hand in a browser |
| `static/` | `index.html` and `style.css` | scenario: every file the page asks for is served |

## Decisions

**The gateway serves the page.** One address is the whole system, and
`docker compose up` brings the dashboard with it. The page and the API have
the same origin, so no cross-origin rule is needed and none is granted. The
gateway gets the folder by a flag, `-web`, and serves no page without it: the
Go build does not depend on Node, and the scenarios that do not need a page
run without one.

**TypeScript, the compiler and nothing else.** `tsc` turns each source file
into one JavaScript module that the browser loads as it is. There is no
bundler, no framework and no chart library. The whole page, five modules with
the style sheet, is about 70 kB, and the only packages to keep up to date are
`typescript` and the type definitions of Node for the tests, both pinned by
the lock file.

**The compiler is set strict.** `strict`, `noUncheckedIndexedAccess` and
`exactOptionalPropertyTypes`: an index into an array may be missing, and a
missing field is not the same as one set to `undefined`. Where the code knows
better, it says so at that place.

**Types are a promise, so the data is checked where it comes in.** A type in
TypeScript says nothing about the JSON another program sends. Every sample
goes through `parseSample`, which reads each field by name and kind and
throws with the name of the first one that is wrong. After that the rest of
the page can trust its types.

**One sample is the contract between the gateway and the page.**
`tests/sample.json` is a sample taken from a running system. Three tests hold
on to it from three sides:

- the page's tests parse it and get every field back, none dropped, none
  made up;
- a Go test compares its shape with what the gateway's `Sample` encodes to;
- a scenario compares its shape with a sample of the running plant,
  controller and gateway.

This is the same idea as the register map: two programs in two languages, one
file that both are tested against.

**The charts run on line time.** The x axis is the plant's simulated time. At
ten times real time, or in lockstep, the charts are still true. A step count
that goes back means the plant was started again, and the page starts a new
history.

**History comes in two densities.** On connecting, the page asks the gateway
for the last 3000 samples in full (ten minutes at five a second) and for
every twelfth of what is older. That is an hour of history in about 4 MB of
JSON where the full hour would be 12 MB. `GET /api/history?every=K` was added
to the gateway for this. For drawing, each line is thinned again to the width
of the chart, keeping the lowest and the highest point of every column, so a
short peak is never lost.

**Colours belong to things.** The oven is blue and the three press zones are
orange, aqua and yellow, on the station, in every chart and in every legend.
Cure has two colours of its own. Status colours (green, amber, red) mean a
state and are not used for a line, and a state is always shown with a sign
and words too. The palette and its order are chosen so that neighbours stay
apart for colour-blind readers, in the light and in the dark version.

**The line is drawn as it is built.** The view of the line is a side view:
the sheets come off two coils, pass the oven, meet at the foam head and run
between the two belts. Lengths along the line are to scale, so the three
press zones of 8 m each are visibly most of the line; heights are not, since
a panel of 0.1 m on 32 m would be a hairline. Each heated unit has the colour
of its lines on the charts. What is measured on the product is written where
it is measured: the sheets between oven and foam, faces and core at the exit.

**Each chart has one axis.** Temperatures, cure and heaters have different
units and get a chart each. The unit is named once, in the title.

**Every value can be reached without a pointer.** The legend shows the newest
values, the arrow keys walk the crosshair, and each chart opens as a table.

**The recipe form does not fight the user.** While nothing is typed, the form
follows the setpoints in use. Once something is typed, it is left alone until
Apply or Reset, and a note says if the recipe in use has changed meanwhile.
After Apply the form shows what the plant stored.

**The foam is chosen in the recipe form and shown where it is.** Apply sends
the foam first and the setpoints after it: if the plant does not take the
foam, the temperatures meant for it are not sent either. The drawing names
the foam at the foam head and the foam of the panel at the press exit, and a
line in the form says when the two differ and how long a pass takes. On a
plant without foam chemistry the choice is disabled.

**A heater forced off is shown as off.** The holding registers keep the last
command while the plant's timeout holds the heaters down. The station and the
heater chart show 0 in that time, and the power next to it is the measured
one.

**The page may reach only the gateway.** The static files are sent with a
content security policy of `default-src 'self'`: no script, style or request
from or to anywhere else. Values are written to the page as text, never as
HTML.

## Known limits

- **No login.** Whoever reaches port 8080 can change the setpoints and cut
  the controller's link. That fits a simulator on a desk or a lab network and
  nothing more.
- **No test runs a browser.** The arithmetic is unit tested; the drawing and
  the wiring of the page are checked by the compiler and by looking. A
  browser test (Playwright) would be the next step, at the cost of a large
  download in CI.
- **A gap in the stream stays a gap.** After the connection to the gateway
  was lost, the page continues with new samples and does not fetch what it
  missed. A reload does.
- **State that is not in the stream lags.** The plant's link and the fault
  are asked for every two seconds.
- **Setpoint lines that are equal lie on top of each other.** With the
  reference recipe the oven and two press zones share 60 °C; the legend and
  the stations tell them apart.
- **The drawing has the lengths of the reference line.** The plant does not
  send its geometry, so the page holds 6 m of oven, 2 m to the foam and three
  zones of 8 m as constants. A plant started with other lengths would still
  be drawn like this.
- **The drawing needs 1100 pixels.** On a narrower window it scrolls
  sideways inside its card.
- **The drawing guesses between two samples.** Samples come five times a
  second; in between the drawing runs at the reported line speed and leans
  towards the reported length, so it is never more than a few centimetres
  off and never steps back. In lockstep and at full speed the plant has no
  pace, and the drawing takes the one the samples show.
- **Three things in the drawing are not in the plant.** The foam rising
  behind the foam head is drawn over half a minute of travel; the plant's
  foam fills the gap at once. The blade takes a metre of travel to go
  through the strand; the plant counts the panel when it starts. And the
  table takes a cut panel away a little faster than the strand follows, to
  show a gap; in the plant the panel goes on at line speed.
- **The colours along the line are coarse.** The profile has a point every
  2 m and the drawing fades between them. A front of foam is sharp, because
  the plant reports where it is.
- **One front of foam.** After two changes in one pass the plant reports the
  one laid last, and the drawing shows the foam before it as the other of
  the two.
- **Cure means less for PIR.** The cure figure is the share of the polyol
  that has reacted. PIR has isocyanate in excess, so that share is nearly
  complete early, and the trimerisation that gives PIR its properties is not
  in the figure.
- **Light or dark follows the system setting.** There is no switch on the
  page.

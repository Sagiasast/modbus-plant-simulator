// The operator's page of the panel line: what the line does now, how it got
// there, and the two things an operator may change, the recipe and, for
// testing, the link between controller and plant.
//
// Everything comes from the gateway and goes through it. The page keeps no
// state of its own that the line does not have: after a reload it shows the
// same.

import { ApiError, getFault, getHistory, getState, putFault, putFoam, putPanel, putSetpoints, stream } from "./api.js";
import { LineChart, type Series } from "./chart.js";
import { LineView } from "./line-view.js";
import {
  CURE_COLORS,
  type FaultMode,
  type FaultStatus,
  type Foam,
  HEAT_COLORS,
  HEAT_RANGE_C,
  History,
  OVEN,
  PRESS_ZONES,
  type PanelText,
  type RecipeText,
  type Sample,
  type Tint,
  clock,
  foamNote,
  heating,
  metresPerMinute,
  panelText,
  pressTime,
  readPanel,
  readRecipe,
  recipeText,
  sameRecipe,
} from "./model.js";

function el<T extends HTMLElement = HTMLElement>(id: string): T {
  const found = document.getElementById(id);
  if (found === null) {
    throw new Error(`the page has no element #${id}`);
  }
  return found as T;
}

function make<K extends keyof HTMLElementTagNameMap>(name: K, className = "", text = ""): HTMLElementTagNameMap[K] {
  const element = document.createElement(name);
  if (className !== "") {
    element.className = className;
  }
  if (text !== "") {
    element.textContent = text;
  }
  return element;
}

const fixed =
  (decimals: number) =>
  (value: number): string =>
    value.toFixed(decimals);
const percent = (fraction: number): number => fraction * 100;
const zones = Array.from({ length: PRESS_ZONES }, (_, zone) => zone);

// ---- what the page knows --------------------------------------------------

const history = new History(40_000);
let streamOpen = false;
let plantConnected = false;
let plantError = "";
let fault: FaultStatus | null = null;
let windowSeconds = 900;
let dirty = true; // something on the page is older than what is known

// ---- the state chips ------------------------------------------------------

type Status = "good" | "warning" | "critical" | "idle";
// A state is never told by colour alone: each has its own sign and words.
const SIGN: Record<Status, string> = { good: "✓", warning: "!", critical: "✕", idle: "–" };

function chip(id: string, status: Status, text: string): void {
  const element = el(id);
  element.dataset["status"] = status;
  (element.querySelector(".icon") as HTMLElement).textContent = SIGN[status];
  (element.querySelector(".label") as HTMLElement).textContent = text;
}

function drawChips(sample: Sample | undefined): void {
  chip("chip-stream", streamOpen ? "good" : "critical", streamOpen ? "Gateway: live" : "Gateway: no connection");
  if (!streamOpen) {
    chip("chip-plant", "idle", "Plant: unknown");
  } else if (plantConnected) {
    chip("chip-plant", "good", "Plant: connected");
  } else {
    chip("chip-plant", "critical", "Plant: not reachable");
  }
  el("chip-plant").title = plantConnected ? "" : plantError;

  if (fault === null) {
    chip("chip-link", "idle", "Controller link: not through the gateway");
  } else if (fault.mode === "cut") {
    chip("chip-link", "critical", "Controller link: cut");
  } else if (fault.mode === "delay") {
    chip("chip-link", "warning", `Controller link: delayed ${fault.delay_ms} ms`);
  } else if (fault.connections === 0) {
    chip("chip-link", "warning", "Controller link: no controller");
  } else {
    chip("chip-link", "good", "Controller link: normal");
  }

  if (sample === undefined) {
    chip("chip-heaters", "idle", "Heaters: unknown");
  } else if (sample.comm_timeout) {
    chip("chip-heaters", "critical", "Heaters: forced off");
  } else {
    chip("chip-heaters", "good", "Heaters: enabled");
  }

  const alarm = el("alarm");
  alarm.hidden = sample === undefined || !sample.comm_timeout;
  if (sample?.comm_timeout) {
    alarm.textContent =
      `The plant has heard no command for ${sample.commands.comm_timeout_s.toFixed(0)} s of line time ` +
      "and has switched its heaters off. They come back when the controller does.";
  }
}

function pace(sample: Sample): string {
  if (sample.lockstep) {
    return "lockstep";
  }
  const scale = sample.commands.time_scale;
  if (scale === 0) {
    return "as fast as possible";
  }
  return scale === 1 ? "real time" : `${scale} × real time`;
}

// ---- the line, from the side ---------------------------------------------

// The colour of a unit is the colour of its lines on every chart.
const OVEN_COLOR = "--series-1";
const zoneColor = (zone: number): string => `--series-${zone + 2}`;

const lineView = new LineView(el("line-view"));

// What the panel in the drawing is coloured by, and what the colours mean.
let tint: Tint = "foam";
const tintButtons = Array.from(el("tint").querySelectorAll<HTMLButtonElement>("button"));

function drawTint(): void {
  for (const button of tintButtons) {
    button.setAttribute("aria-pressed", String(button.dataset["tint"] === tint));
  }
  const legend = el("tint-legend");
  legend.replaceChildren();
  const scale = (colors: string[], from: string, to: string): void => {
    const bar = make("span", "bar");
    bar.style.background = `linear-gradient(to right, ${colors.join(", ")})`;
    legend.append(make("span", "", from), bar, make("span", "", to));
  };
  if (tint === "temperature") {
    scale(HEAT_COLORS, `${HEAT_RANGE_C[0]} °C`, `${HEAT_RANGE_C[1]} °C, foam at its core, steel at its face`);
  } else if (tint === "cure") {
    scale(CURE_COLORS, "liquid", "cured, at the weakest point");
  } else {
    for (const [name, color] of [
      ["PUR", "var(--foam)"],
      ["PIR", "var(--foam-pir)"],
    ] as const) {
      const swatch = make("span", "swatch");
      swatch.style.background = color;
      legend.append(swatch, make("span", "", name));
    }
  }
}

for (const button of tintButtons) {
  button.addEventListener("click", () => {
    tint = button.dataset["tint"] as Tint;
    lineView.setTint(tint);
    drawTint();
  });
}
drawTint();

function drawTiles(sample: Sample): void {
  el("line-time").textContent = clock(sample.sim_time_s);
  el("pace").textContent = pace(sample);

  el("speed").textContent = metresPerMinute(sample.line_speed_m_s).toFixed(2);
  const inPress = pressTime(sample.line_speed_m_s);
  el("speed-sub").textContent =
    (sample.setpoints === null
      ? "no setpoint"
      : `setpoint ${metresPerMinute(sample.setpoints.line_speed_m_s).toFixed(2)} m/min`) +
    (inPress === null ? " · standing" : ` · ${clock(inPress)} min in the press`);

  el("cure").textContent = percent(sample.cure_min_press_exit).toFixed(1);
  el("cure-sub").textContent = `at the weakest point · core ${percent(sample.cure_core_press_exit).toFixed(1)} %`;

  const pressPower = sample.press_power_kw.reduce((sum, kw) => sum + kw, 0);
  el("power").textContent = (sample.oven_power_kw + pressPower).toFixed(1);
  el("power-sub").textContent = `oven ${sample.oven_power_kw.toFixed(1)} · press ${pressPower.toFixed(1)} kW`;

  el("produced").textContent = sample.produced_m.toFixed(1);
  el("produced-sub").textContent =
    `${sample.panels_cut} ${sample.panels_cut === 1 ? "panel" : "panels"} cut` +
    (sample.panels_rejected > 0 ? `, ${sample.panels_rejected} rejected` : "") +
    " since the plant was started";
}

// ---- the charts -----------------------------------------------------------

const heatedSeries = (value: (sample: Sample, zone: number) => number, withSetpoints: boolean): Series[] => [
  {
    name: "Oven",
    color: OVEN_COLOR,
    value: (s) => value(s, OVEN),
    ...(withSetpoints ? { setpoint: (s: Sample) => s.setpoints?.oven_c ?? null } : {}),
  },
  ...zones.map(
    (zone): Series => ({
      name: `Press zone ${zone + 1}`,
      color: zoneColor(zone),
      value: (s) => value(s, zone),
      ...(withSetpoints ? { setpoint: (s: Sample) => s.setpoints?.belt_c[zone] ?? null } : {}),
    }),
  ),
];

const chartsRoot = el("charts");
const charts = [
  new LineChart(chartsRoot, {
    title: "Temperatures",
    unit: "°C",
    series: heatedSeries((s, zone) => (zone === OVEN ? s.oven_c : (s.belt_c[zone] as number)), true),
    least: 2,
    format: fixed(1),
  }),
  new LineChart(chartsRoot, {
    title: "Cure at the press exit",
    unit: "%",
    series: [
      { name: "Weakest point", color: "--series-5", value: (s) => percent(s.cure_min_press_exit) },
      { name: "Core", color: "--series-6", value: (s) => percent(s.cure_core_press_exit) },
    ],
    bounds: [0, 100],
    least: 2,
    format: fixed(1),
  }),
  new LineChart(chartsRoot, {
    title: "Heaters",
    unit: "% of full power",
    series: heatedSeries(heating, false),
    range: [0, 100],
    least: 100,
    format: fixed(0),
  }),
];

const WINDOWS: Array<[string, number]> = [
  ["5 min", 300],
  ["15 min", 900],
  ["1 h", 3600],
];
const windowButtons = WINDOWS.map(([label, seconds]) => {
  const button = make("button", "", label);
  button.type = "button";
  button.addEventListener("click", () => {
    windowSeconds = seconds;
    drawWindowButtons();
    dirty = true;
  });
  el("window").append(button);
  return { button, seconds };
});

function drawWindowButtons(): void {
  for (const { button, seconds } of windowButtons) {
    button.setAttribute("aria-pressed", String(seconds === windowSeconds));
  }
}

function drawCharts(): void {
  const samples = history.window(windowSeconds);
  const t1 = history.latest()?.sim_time_s ?? windowSeconds;
  for (const chart of charts) {
    chart.update(samples, t1 - windowSeconds, t1);
  }
}

// ---- the recipe -----------------------------------------------------------

const recipeForm = el<HTMLFormElement>("recipe");
const recipeMessage = el("recipe-message");
const recipeInputs = {
  speed: el<HTMLInputElement>("sp-speed"),
  oven: el<HTMLInputElement>("sp-oven"),
  belts: zones.map((zone) => el<HTMLInputElement>(`sp-belt-${zone}`)),
};
const foamSelect = el<HTMLSelectElement>("sp-foam");
/** What the line works to, as the form would show it. */
let inUse: RecipeText | null = null;
/** The foam that is chosen on the line. */
let foamInUse: Foam | null = null;
/** The user has typed or chosen something that is not applied yet. */
let editing = false;

const typed = (): RecipeText => ({
  speed: recipeInputs.speed.value,
  oven: recipeInputs.oven.value,
  belts: recipeInputs.belts.map((input) => input.value),
});

function fill(text: RecipeText): void {
  recipeInputs.speed.value = text.speed;
  recipeInputs.oven.value = text.oven;
  for (const zone of zones) {
    (recipeInputs.belts[zone] as HTMLInputElement).value = text.belts[zone] as string;
  }
}

function say(where: HTMLElement, text: string, kind: "" | "error" | "done" = ""): void {
  where.textContent = text;
  where.dataset["kind"] = kind;
}

function drawRecipe(sample: Sample): void {
  const note = el("foam-note");
  note.textContent = foamNote(sample);
  note.hidden = note.textContent === "";
  // A plant without foam chemistry has no foam to choose.
  foamSelect.disabled = sample.foam_selected === "none";

  const foamChanged = sample.foam_selected !== foamInUse;
  foamInUse = sample.foam_selected;
  if (foamChanged && !editing) {
    foamSelect.value = foamInUse;
  }
  if (sample.setpoints === null) {
    return;
  }
  const now = recipeText(sample.setpoints);
  const first = inUse === null;
  const changed = first || !sameRecipe(now, inUse as RecipeText) || foamChanged;
  inUse = now;
  if (first) {
    // The first setpoints the page learns of go into the fields even if the
    // foam was already chosen: until now there was nothing in them to keep.
    fill(now);
  } else if (!editing) {
    if (changed) {
      fill(now);
    }
  } else if (changed) {
    // Somebody else changed the recipe. What is typed here is not thrown
    // away, but the user should know what Apply will now replace.
    say(recipeMessage, "The recipe in use has changed while you were editing. Reset shows it.");
  }
}

recipeForm.addEventListener("input", () => {
  editing = inUse === null || !sameRecipe(typed(), inUse) || foamSelect.value !== foamInUse;
  say(recipeMessage, editing ? "Not applied yet." : "");
});

el("recipe-reset").addEventListener("click", () => {
  editing = false;
  if (inUse !== null) {
    fill(inUse);
  }
  if (foamInUse !== null) {
    foamSelect.value = foamInUse;
  }
  say(recipeMessage, "");
});

recipeForm.addEventListener("submit", (event) => {
  event.preventDefault();
  const result = readRecipe(typed());
  if (!result.ok) {
    say(recipeMessage, result.error, "error");
    return;
  }
  const apply = el<HTMLButtonElement>("recipe-apply");
  apply.disabled = true;
  // The foam first: if the plant does not take it, the temperatures that
  // were meant for it are not sent either.
  const chosen = foamSelect.value as Foam;
  const foamFirst = chosen !== foamInUse && chosen !== "none" ? putFoam(chosen) : Promise.resolve();
  foamFirst
    .then(() => {
      if (chosen !== "none") {
        foamInUse = chosen;
      }
      return putSetpoints(result.setpoints);
    })
    .then((stored) => {
      // What the plant holds now, which may be rounded to its resolution.
      inUse = recipeText(stored);
      editing = false;
      fill(inUse);
      const at = history.latest();
      say(recipeMessage, at === undefined ? "Applied." : `Applied at line time ${clock(at.sim_time_s)}.`, "done");
    })
    .catch((error: unknown) => {
      say(recipeMessage, `Not applied: ${error instanceof Error ? error.message : String(error)}`, "error");
    })
    .finally(() => {
      apply.disabled = false;
    });
});

// ---- the panel ------------------------------------------------------------

const panelForm = el<HTMLFormElement>("panel");
const panelMessage = el("panel-message");
const panelInputs = { length: el<HTMLInputElement>("panel-length"), cure: el<HTMLInputElement>("panel-cure") };
/** What the saw works to, as the form would show it. */
let panelInUse: PanelText | null = null;
let panelEditing = false;

const panelTyped = (): PanelText => ({ length: panelInputs.length.value, cure: panelInputs.cure.value });
const samePanel = (a: PanelText, b: PanelText): boolean => a.length === b.length && a.cure === b.cure;

function fillPanel(values: PanelText): void {
  panelInputs.length.value = values.length;
  panelInputs.cure.value = values.cure;
}

function drawPanel(sample: Sample): void {
  const now = panelText({ length_m: sample.panel_length_m, cure_required: sample.cure_required });
  const changed = panelInUse === null || !samePanel(now, panelInUse);
  panelInUse = now;
  if (!panelEditing) {
    if (changed) {
      fillPanel(now);
    }
  } else if (changed) {
    say(panelMessage, "The panel in use has changed while you were editing. Reset shows it.");
  }
}

panelForm.addEventListener("input", () => {
  panelEditing = panelInUse === null || !samePanel(panelTyped(), panelInUse);
  say(panelMessage, panelEditing ? "Not applied yet." : "");
});

el("panel-reset").addEventListener("click", () => {
  panelEditing = false;
  if (panelInUse !== null) {
    fillPanel(panelInUse);
  }
  say(panelMessage, "");
});

panelForm.addEventListener("submit", (event) => {
  event.preventDefault();
  const result = readPanel(panelTyped());
  if (!result.ok) {
    say(panelMessage, result.error, "error");
    return;
  }
  const apply = el<HTMLButtonElement>("panel-apply");
  apply.disabled = true;
  putPanel(result.panel)
    .then((stored) => {
      panelInUse = panelText(stored);
      panelEditing = false;
      fillPanel(panelInUse);
      say(panelMessage, "Applied. The panel that is being cut keeps its length.", "done");
    })
    .catch((error: unknown) => {
      say(panelMessage, `Not applied: ${error instanceof Error ? error.message : String(error)}`, "error");
    })
    .finally(() => {
      apply.disabled = false;
    });
});

// ---- the fault ------------------------------------------------------------

const faultForm = el<HTMLFormElement>("fault");
const faultMessage = el("fault-message");
const faultDelay = el<HTMLInputElement>("fault-delay");
const faultButtons = Array.from(el("fault-mode").querySelectorAll<HTMLButtonElement>("button"));

function drawFault(): void {
  faultForm.hidden = fault === null;
  if (fault === null) {
    return;
  }
  for (const button of faultButtons) {
    button.setAttribute("aria-pressed", String(button.dataset["mode"] === fault.mode));
  }
  if (fault.mode === "delay" && document.activeElement !== faultDelay) {
    faultDelay.value = String(fault.delay_ms);
  }
}

function setFault(mode: FaultMode): void {
  const delay = Number(faultDelay.value);
  if (mode === "delay" && !(Number.isInteger(delay) && delay >= 1 && delay <= 60_000)) {
    say(faultMessage, "Delay must be 1 to 60000 ms", "error");
    return;
  }
  putFault(mode, delay)
    .then((status) => {
      fault = status;
      say(faultMessage, "");
      dirty = true;
    })
    .catch((error: unknown) => {
      say(faultMessage, `Not set: ${error instanceof Error ? error.message : String(error)}`, "error");
    });
}

for (const button of faultButtons) {
  button.addEventListener("click", () => setFault(button.dataset["mode"] as FaultMode));
}
faultDelay.addEventListener("change", () => {
  if (fault?.mode === "delay") {
    setFault("delay");
  }
});
faultForm.addEventListener("submit", (event) => event.preventDefault());

// ---- keeping it current ---------------------------------------------------

function draw(): void {
  const sample = history.latest();
  // What is shown is old when the stream or the plant is gone: say so by
  // dimming it, and keep it on screen, since the last values are still the
  // best there are.
  document.body.classList.toggle("stale", !streamOpen || !plantConnected);
  drawChips(sample);
  drawFault();
  if (sample !== undefined) {
    drawTiles(sample);
    lineView.update(sample, fault);
    drawRecipe(sample);
    drawPanel(sample);
  }
  drawCharts();
}

/** What does not come with the stream: the plant's link and the fault. */
async function poll(): Promise<void> {
  try {
    const [state, status] = await Promise.all([getState(), getFault()]);
    plantConnected = state.plant.connected;
    plantError = state.plant.error ?? "";
    fault = status;
  } catch (error) {
    plantConnected = false;
    plantError = error instanceof ApiError ? error.message : "the gateway does not answer";
  }
  dirty = true;
}

/**
 * The past, from the gateway's memory: the last minutes in full, and what is
 * older thinned out, which is all a chart of an hour can show anyway.
 */
async function loadHistory(): Promise<void> {
  try {
    history.prepend(await getHistory(3000, 1));
    history.prepend(await getHistory(3000, 12));
    dirty = true;
  } catch (error) {
    console.error("history not loaded:", error);
  }
}

stream(
  (sample) => {
    history.add(sample);
    dirty = true;
  },
  (open) => {
    streamOpen = open;
    dirty = true;
    if (open) {
      void poll();
      void loadHistory();
    }
  },
);

drawWindowButtons();
setInterval(() => void poll(), 2000);
// The stream brings five samples a second. Four redraws a second are as many
// as anyone can read, and none happen while the tab is not looked at.
setInterval(() => {
  if (dirty && !document.hidden) {
    dirty = false;
    requestAnimationFrame(draw);
  }
}, 250);

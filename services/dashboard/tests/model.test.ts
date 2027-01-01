import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";

import {
  COAST_S,
  CUT_M,
  END_M,
  EXIT_M,
  PANEL_M,
  SAW_M,
  follow,
  pace,
  panelsCut,
  panelsOnTable,
  saw,
  strandEnd,
  travelled,
  History,
  LAYDOWN_M,
  OVEN,
  type Point,
  type Sample,
  clock,
  extent,
  foamNote,
  parseFault,
  parseSample,
  heating,
  parseState,
  pressTime,
  readRecipe,
  recipeText,
  sameRecipe,
  thin,
  ticks,
  timeTicks,
} from "../src/model.js";

// A sample as the gateway really sends it. A test of the gateway checks that
// it still has this shape: tests/sample.json is the contract between the two.
const fixture: unknown = JSON.parse(
  readFileSync(new URL("../../tests/sample.json", import.meta.url), "utf8"),
);

function at(time: number, change: Partial<Sample> = {}): Sample {
  return { ...parseSample(fixture), sim_time_s: time, step_count: Math.round(time * 10), ...change };
}

const times = (samples: Sample[]): number[] => samples.map((s) => s.sim_time_s);

// ---- reading what the gateway sends ---------------------------------------

test("a sample of the gateway is understood, field by field", () => {
  const sample = parseSample(fixture);
  assert.equal(sample.sim_time_s, 1237.6);
  assert.deepEqual(sample.belt_c, [54.39, 54.85, 53.2]);
  assert.equal(sample.commands.oven_heater, 0.5423);
  assert.deepEqual(sample.setpoints, { line_speed_m_s: 0.1, oven_c: 60, belt_c: [58, 60, 60] });
  assert.equal(sample.comm_timeout, false);
});

test("every field the page reads is in the fixture, and none is guessed", () => {
  // Parsing and writing back gives the fixture again: no field of the
  // gateway is dropped, and none is made up.
  assert.deepEqual(JSON.parse(JSON.stringify(parseSample(fixture))), fixture);
});

test("a sample without setpoints has none", () => {
  const raw = { ...(fixture as object), setpoints: null };
  assert.equal(parseSample(raw).setpoints, null);
});

test("a gateway that speaks differently is named, not shown", () => {
  const broken = (change: object): unknown => ({ ...(fixture as object), ...change });
  assert.throws(() => parseSample(broken({ oven_c: "60" })), /oven_c is not a number/);
  assert.throws(() => parseSample(broken({ oven_c: undefined })), /oven_c is not a number/);
  assert.throws(() => parseSample(broken({ belt_c: [1, 2] })), /belt_c is not one number per press zone/);
  assert.throws(() => parseSample(broken({ lockstep: 1 })), /lockstep is not true or false/);
  assert.throws(() => parseSample(broken({ commands: null })), /commands is not an object/);
  assert.throws(() => parseSample([]), /sample is not an object/);
  assert.throws(() => parseSample(null), /sample is not an object/);
});

test("the state before the first sample and with a lost plant", () => {
  assert.deepEqual(parseState({ plant: { connected: false, error: "refused" }, sample: null }), {
    plant: { connected: false, error: "refused" },
    sample: null,
  });
  assert.deepEqual(parseState({ plant: { connected: true }, sample: fixture }).plant, { connected: true });
});

test("a fault is one of three modes", () => {
  assert.deepEqual(parseFault({ mode: "delay", delay_ms: 500, connections: 1 }), {
    mode: "delay",
    delay_ms: 500,
    connections: 1,
  });
  assert.throws(() => parseFault({ mode: "slow", delay_ms: 0, connections: 0 }), /mode/);
});

// ---- the history ----------------------------------------------------------

test("the history keeps samples in the order of line time", () => {
  const history = new History(10);
  assert.equal(history.latest(), undefined);
  assert.deepEqual(history.window(60), []);
  for (const time of [1, 2, 3]) {
    history.add(at(time));
  }
  assert.deepEqual(times(history.window(60)), [1, 2, 3]);
  assert.equal(history.latest()?.sim_time_s, 3);
});

test("a repeated sample is left out", () => {
  const history = new History(10);
  history.add(at(1));
  history.add(at(2));
  history.add(at(2));
  assert.equal(history.length, 2);
});

test("a plant that was started again begins a new history", () => {
  const history = new History(10);
  history.add(at(100));
  history.add(at(101));
  history.add(at(0.5));
  history.add(at(0.6));
  assert.deepEqual(times(history.window(60)), [0.5, 0.6]);
});

test("the oldest samples make room", () => {
  const history = new History(3);
  for (const time of [1, 2, 3, 4, 5]) {
    history.add(at(time));
  }
  assert.deepEqual(times(history.window(60)), [3, 4, 5]);
});

test("the window is the last seconds of line time", () => {
  const history = new History(100);
  for (let time = 1; time <= 20; time++) {
    history.add(at(time));
  }
  assert.deepEqual(times(history.window(3)), [17, 18, 19, 20]);
  assert.deepEqual(times(history.window(0)), [20]);
  assert.equal(history.window(1000).length, 20);
});

test("the gateway's history goes in front of what the stream brought", () => {
  const history = new History(100);
  history.add(at(10));
  history.add(at(11));
  history.prepend([at(7), at(8), at(9), at(10), at(11)]);
  assert.deepEqual(times(history.window(60)), [7, 8, 9, 10, 11]);
  // A second, thinner history only adds what is older still.
  history.prepend([at(2), at(5), at(8), at(11)]);
  assert.deepEqual(times(history.window(60)), [2, 5, 7, 8, 9, 10, 11]);
});

test("a history into an empty page is taken whole", () => {
  const history = new History(100);
  history.prepend([at(1), at(2)]);
  assert.deepEqual(times(history.window(60)), [1, 2]);
  history.prepend([]);
  assert.equal(history.length, 2);
});

test("a history that still holds an earlier run gives only the last run", () => {
  const history = new History(100);
  history.add(at(3));
  history.prepend([at(500), at(501), at(1), at(2), at(3)]);
  assert.deepEqual(times(history.window(1000)), [1, 2, 3]);
});

test("a history longer than the page keeps is cut at its old end", () => {
  const history = new History(3);
  history.add(at(9));
  history.prepend([at(5), at(6), at(7), at(8)]);
  assert.deepEqual(times(history.window(60)), [7, 8, 9]);
});

// ---- the arithmetic of a chart --------------------------------------------

test("a short line is not thinned", () => {
  const points: Point[] = [
    { t: 0, v: 1 },
    { t: 1, v: 2 },
  ];
  assert.equal(thin(points, 0, 1, 10), points);
});

test("a thinned line keeps every peak and the order of time", () => {
  const points: Point[] = [];
  for (let i = 0; i < 1000; i++) {
    points.push({ t: i, v: i === 437 ? 99 : i === 438 ? -99 : Math.sin(i / 50) });
  }
  const thinned = thin(points, 0, 1000, 20);
  assert.ok(thinned.length <= 40, `${thinned.length} points`);
  assert.ok(thinned.some((p) => p.v === 99));
  assert.ok(thinned.some((p) => p.v === -99));
  for (let i = 1; i < thinned.length; i++) {
    assert.ok((thinned[i] as Point).t > (thinned[i - 1] as Point).t);
  }
  assert.equal(thinned[0], points[0]);
});

test("axis marks fall on round numbers", () => {
  assert.deepEqual(ticks(0, 100, 4), [0, 50, 100]);
  assert.deepEqual(ticks(0, 100, 5), [0, 20, 40, 60, 80, 100]);
  assert.deepEqual(ticks(54.2, 60.9, 4), [56, 58, 60]);
  assert.deepEqual(ticks(0, 1, 4), [0, 0.5, 1]);
  assert.deepEqual(ticks(0.1, 0.35, 5), [0.1, 0.15, 0.2, 0.25, 0.3, 0.35]);
  assert.deepEqual(ticks(5, 5, 4), [5]);
});

test("an axis shows all values with room, on round numbers", () => {
  assert.deepEqual(extent([20, 60], 2), [0, 80]);
  assert.deepEqual(extent([59.9, 60.1], 2), [58, 62]);
  assert.deepEqual(extent([], 2), [0, 2]);
  const [low, high] = extent([54.39, 60.01, 58], 2);
  assert.ok(low <= 54.39 && high >= 60.01 && high - low <= 10, `${low} to ${high}`);
});

test("an axis with bounds stays inside them", () => {
  assert.deepEqual(extent([100, 100], 2, [0, 100]), [97, 100]);
  assert.deepEqual(extent([0, 0], 2, [0, 100]), [0, 3]);
  assert.deepEqual(extent([53, 100], 2, [0, 100]), [40, 100]);
  assert.deepEqual(extent([0, 100], 2, [0, 100]), [0, 100]);
});

test("time marks fall on round seconds, minutes and hours", () => {
  assert.deepEqual(timeTicks(0, 300, 5), [0, 60, 120, 180, 240, 300]);
  assert.deepEqual(timeTicks(130, 1030, 8), [240, 360, 480, 600, 720, 840, 960]);
  assert.deepEqual(timeTicks(0, 3600, 6), [0, 600, 1200, 1800, 2400, 3000, 3600]);
  assert.deepEqual(timeTicks(-600, 300, 3), [-600, -300, 0, 300]);
  assert.deepEqual(timeTicks(5, 5, 3), []);
});

test("line time reads as a clock", () => {
  assert.equal(clock(0), "0:00");
  assert.equal(clock(65.9), "1:05");
  assert.equal(clock(3599), "59:59");
  assert.equal(clock(3845), "1:04:05");
  assert.equal(clock(-3), "0:00");
});

// ---- the recipe form ------------------------------------------------------

test("setpoints are shown in the units of the line", () => {
  assert.deepEqual(recipeText({ line_speed_m_s: 0.1, oven_c: 60, belt_c: [55, 60.5, 60] }), {
    speed: "6",
    oven: "60",
    belts: ["55", "60.5", "60"],
  });
  assert.equal(recipeText({ line_speed_m_s: 0.108, oven_c: 60, belt_c: [55, 60, 60] }).speed, "6.48");
});

test("the form is read back to what the gateway takes", () => {
  const result = readRecipe({ speed: "9", oven: "62.5", belts: ["55", "60", " 60 "] });
  assert.ok(result.ok);
  assert.ok(Math.abs(result.setpoints.line_speed_m_s - 0.15) < 1e-12);
  assert.equal(result.setpoints.oven_c, 62.5);
  assert.deepEqual(result.setpoints.belt_c, [55, 60, 60]);
});

test("a decimal comma is a decimal point", () => {
  const result = readRecipe({ speed: "7,5", oven: "60", belts: ["55", "60", "60"] });
  assert.ok(result.ok);
  assert.ok(Math.abs(result.setpoints.line_speed_m_s - 0.125) < 1e-12);
});

test("what cannot be meant is named and not sent", () => {
  const good = { speed: "6", oven: "60", belts: ["55", "60", "60"] };
  const error = (change: object): string => {
    const result = readRecipe({ ...good, ...change });
    assert.ok(!result.ok);
    return result.error;
  };
  assert.equal(error({ speed: "" }), "Line speed needs a number");
  assert.equal(error({ speed: "fast" }), "Line speed needs a number");
  assert.equal(error({ speed: "61" }), "Line speed must be 0 to 60 m/min");
  assert.equal(error({ speed: "-1" }), "Line speed must be 0 to 60 m/min");
  assert.equal(error({ oven: "201" }), "Oven must be 0 to 200 °C");
  assert.equal(error({ oven: "Infinity" }), "Oven needs a number");
  assert.equal(error({ belts: ["55", "60", "x"] }), "Press zone 3 needs a number");
  assert.equal(error({ belts: ["55", "60"] }), "one belt temperature per press zone is needed");
});

test("the limits are allowed", () => {
  assert.ok(readRecipe({ speed: "0", oven: "0", belts: ["200", "0", "200"] }).ok);
  assert.ok(readRecipe({ speed: "60", oven: "200", belts: ["0", "0", "0"] }).ok);
});

test("two recipes are compared as the form shows them", () => {
  const a = { speed: "6", oven: "60", belts: ["55", "60", "60"] };
  assert.ok(sameRecipe(a, { ...a, belts: [...a.belts] }));
  assert.ok(!sameRecipe(a, { ...a, belts: ["55", "60", "61"] }));
  assert.ok(!sameRecipe(a, { ...a, speed: "6.5" }));
});

// ---- the line itself ------------------------------------------------------

test("the stations are where the reference line has them", () => {
  // 6 m of oven, 2 m to the foam, three press zones of 8 m.
  assert.equal(LAYDOWN_M, 8);
  assert.equal(EXIT_M, 32);
});

test("a heater works as it is commanded, within 0 to 100 %", () => {
  const sample = at(1);
  assert.ok(Math.abs(heating(sample, OVEN) - 54.23) < 1e-9);
  assert.equal(heating(sample, 0), 100);
  const odd = at(1, { commands: { ...sample.commands, oven_heater: 1.2, press_heater: [-0.1, 0.5, 1] } });
  assert.equal(heating(odd, OVEN), 100);
  assert.equal(heating(odd, 0), 0);
  assert.equal(heating(odd, 1), 50);
});

test("a heater that the plant forces off is off, whatever the command says", () => {
  const forced = at(1, { comm_timeout: true });
  assert.equal(forced.commands.oven_heater, 0.5423);
  assert.equal(heating(forced, OVEN), 0);
  assert.equal(heating(forced, 2), 0);
});

test("the time in the press follows from its length and the line speed", () => {
  assert.equal(pressTime(0.1), 240); // 24 m at 6 m/min
  assert.equal(pressTime(0.15), 160);
  assert.equal(pressTime(0), null);
});

// ---- the foam -------------------------------------------------------------

test("the foam of a sample is one the page knows", () => {
  const sample = parseSample(fixture);
  assert.equal(sample.foam_selected, "pir");
  assert.equal(sample.foam_laydown, "pir");
  assert.equal(sample.foam_press_exit, "pur");
  const broken = (change: object): unknown => ({ ...(fixture as object), ...change });
  assert.throws(() => parseSample(broken({ foam_laydown: "epoxy" })), /foam_laydown is not a foam/);
  assert.throws(() => parseSample(broken({ foam_selected: 2 })), /foam_selected is not a foam/);
  assert.throws(() => parseSample(broken({ foam_press_exit: undefined })), /foam_press_exit is not a foam/);
});

test("a change of foam is told while the press holds both", () => {
  // The fixture is such a moment: 24 m of press at 6 m/min.
  assert.equal(foamNote(at(1)), "PIR is laid, PUR still leaves the press: a pass takes 4:00 min.");
  assert.equal(foamNote(at(1, { line_speed_m_s: 0 })), "PIR is laid, PUR still leaves the press.");
  assert.equal(foamNote(at(1, { foam_press_exit: "pir" })), "");
});

test("a plant without foam chemistry is told as that", () => {
  const inert = at(1, { foam_selected: "none", foam_laydown: "none", foam_press_exit: "none" });
  assert.equal(foamNote(inert), "This plant runs without foam chemistry.");
});

// ---- the line in motion ---------------------------------------------------

test("between two samples the line goes on at its speed and its pace", () => {
  // 6 m/min at 10 × real time is 1 m in a second of the clock.
  const sample = at(1, { produced_m: 50, line_speed_m_s: 0.1 });
  const fast = { ...sample, commands: { ...sample.commands, time_scale: 10 } };
  assert.equal(travelled(fast, 0), 50);
  assert.ok(Math.abs(travelled(fast, 0.5) - 50.5) < 1e-9);
  assert.equal(travelled({ ...fast, line_speed_m_s: 0 }, 0.5), 50);
});

test("a line that is not heard from comes to rest", () => {
  const sample = at(1, { produced_m: 50, line_speed_m_s: 0.1 });
  const fast = { ...sample, commands: { ...sample.commands, time_scale: 10 } };
  assert.equal(travelled(fast, 60), travelled(fast, COAST_S));
  assert.equal(travelled(fast, -1), 50);
});

test("a line in lockstep does not move with the clock", () => {
  const stepped = at(1, { produced_m: 50, line_speed_m_s: 0.1, lockstep: true });
  assert.equal(travelled(stepped, 0.5), 50);
  assert.equal(pace(stepped, 0.5), 0);
});

test("the pace is the speed past the eye, while the line is heard from", () => {
  const sample = at(1, { line_speed_m_s: 0.1 });
  const fast = { ...sample, commands: { ...sample.commands, time_scale: 10 } };
  assert.ok(Math.abs(pace(fast, 0.1) - 1) < 1e-9);
  assert.equal(pace(fast, COAST_S + 0.1), 0);
});

test("a running line is drawn at its speed, leaning towards where it is", () => {
  // On the spot: exactly the speed of the line.
  assert.ok(Math.abs(follow(10, 10, 1, 0.016) - 10.016) < 1e-9);
  // Behind: a little faster. Ahead: slower, and never backwards.
  const behind = follow(10, 10.1, 1, 0.016) - 10;
  assert.ok(behind > 0.016 && behind <= 0.024 + 1e-9);
  const ahead = follow(10, 9.9, 1, 0.016) - 10;
  assert.ok(ahead > 0 && ahead < 0.016);
  assert.ok(Math.abs(follow(10, 8, 1, 0.016) - 10.008) < 1e-9);
  assert.ok(Math.abs(follow(10, 12, 1, 0.016) - 10.024) < 1e-9);
});

test("a standing line is moved to where it is, and another run is taken at once", () => {
  const next = follow(10, 10.2, 0, 0.016);
  assert.ok(next > 10 && next < 10.2);
  assert.equal(follow(10, 10.2, 0, 0), 10);
  assert.ok(Math.abs(follow(10, 10.2, 0, 5) - 10.2) < 1e-6);
  assert.equal(follow(NaN, 7, 1, 0.016), 7);
  assert.equal(follow(400, 0.5, 1, 0.016), 0.5);
});

test("the saw cuts while it travels with the strand, and is back for the next cut", () => {
  assert.deepEqual(saw(2 * PANEL_M), { offset_m: 0, cutting: true });
  assert.deepEqual(saw(2 * PANEL_M + 0.5), { offset_m: 0.5, cutting: true });
  assert.deepEqual(saw(2 * PANEL_M + CUT_M + 0.25), { offset_m: CUT_M - 0.25, cutting: false });
  assert.deepEqual(saw(3 * PANEL_M - 0.1), { offset_m: 0, cutting: false });
});

test("a panel is cut when the saw is through, and the strand then ends at the saw", () => {
  assert.equal(panelsCut(0), 0);
  assert.equal(panelsCut(PANEL_M + CUT_M - 0.01), 0);
  assert.equal(panelsCut(PANEL_M + CUT_M), 1);
  assert.equal(panelsCut(93.5), 30);
  // Until the cut is through the strand still carries the panel in front.
  assert.ok(Math.abs(strandEnd(PANEL_M + CUT_M - 0.01) - (SAW_M + PANEL_M + CUT_M - 0.01)) < 1e-9);
  assert.equal(strandEnd(PANEL_M + CUT_M), SAW_M + CUT_M);
});

test("cut panels leave the strand behind and then the table", () => {
  assert.deepEqual(panelsOnTable(PANEL_M), []);
  // Just cut: the panel begins where the strand ends.
  const produced = 5 * PANEL_M + CUT_M;
  const justCut = panelsOnTable(produced);
  assert.equal(justCut[0], strandEnd(produced));
  // Later there is a gap, and it is in front of the strand.
  const later = panelsOnTable(produced + 1);
  assert.ok((later[0] as number) > strandEnd(produced + 1));
  for (const rears of [justCut, later, panelsOnTable(93.5)]) {
    assert.ok(rears.length <= 3);
    rears.forEach((rear, k) => {
      assert.ok(rear >= SAW_M && rear < END_M);
      // No panel lies on the one before it.
      assert.ok(k === 0 || (rears[k - 1] as number) + PANEL_M < rear);
    });
  }
});

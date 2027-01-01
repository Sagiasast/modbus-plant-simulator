// What the page knows about the line, without a browser: the shape of the
// gateway's answers, the history it keeps, and the arithmetic of the charts
// and the recipe form. Everything here runs under Node too, which is how it
// is tested.

export const PRESS_ZONES = 3;

/** The recipe of the line, as the gateway serves and takes it. */
export interface Setpoints {
  line_speed_m_s: number;
  oven_c: number;
  belt_c: number[];
}

/** A foam formulation, by the name the gateway uses. */
export type Foam = "none" | "pur" | "pir";

/** How a foam is written on the page. */
export const FOAM_NAME: Record<Foam, string> = { none: "no foam chemistry", pur: "PUR", pir: "PIR" };

/** What the controller has last written to the plant. */
export interface Commands {
  line_speed_m_s: number;
  oven_heater: number;
  press_heater: number[];
  run_mode: number;
  time_scale: number;
  comm_timeout_s: number;
}

/** The state of the line at one moment: one message of the gateway's stream. */
export interface Sample {
  wall_time: string;
  sim_time_s: number;
  step_count: number;
  steps_pending: number;
  lockstep: boolean;
  comm_timeout: boolean;
  oven_c: number;
  belt_c: number[];
  sheet_oven_exit_c: number;
  sheet_laydown_c: number;
  face_bottom_press_exit_c: number;
  face_top_press_exit_c: number;
  core_press_exit_c: number;
  cure_min_press_exit: number;
  cure_core_press_exit: number;
  oven_power_kw: number;
  press_power_kw: number[];
  line_speed_m_s: number;
  produced_m: number;
  overruns: number;
  worst_lateness_ms: number;
  commands: Commands;
  setpoints: Setpoints | null;
  /** The foam that was chosen, the one being laid, and the one leaving the press. */
  foam_selected: Foam;
  foam_laydown: Foam;
  foam_press_exit: Foam;
}

/** Whether the gateway reaches the plant. */
export interface Link {
  connected: boolean;
  error?: string;
}

export interface State {
  plant: Link;
  sample: Sample | null;
}

export type FaultMode = "none" | "cut" | "delay";

/** The fault on the controller's link, and how many connections it carries. */
export interface FaultStatus {
  mode: FaultMode;
  delay_ms: number;
  connections: number;
}

// ---- reading what the gateway sends ---------------------------------------
//
// The types above are a promise about JSON that another program writes. They
// are checked once, where the data comes in, so that a gateway that speaks
// differently is reported as that and not as a chart full of NaN.

type Json = Record<string, unknown>;

function object(value: unknown, what: string): Json {
  if (typeof value !== "object" || value === null || Array.isArray(value)) {
    throw new Error(`${what} is not an object`);
  }
  return value as Json;
}

function number(from: Json, key: string): number {
  const value = from[key];
  if (typeof value !== "number" || !Number.isFinite(value)) {
    throw new Error(`${key} is not a number`);
  }
  return value;
}

function boolean(from: Json, key: string): boolean {
  const value = from[key];
  if (typeof value !== "boolean") {
    throw new Error(`${key} is not true or false`);
  }
  return value;
}

function foam(from: Json, key: string): Foam {
  const value = from[key];
  if (value !== "none" && value !== "pur" && value !== "pir") {
    throw new Error(`${key} is not a foam this page knows`);
  }
  return value;
}

function perZone(from: Json, key: string): number[] {
  const value = from[key];
  if (
    !Array.isArray(value) ||
    value.length !== PRESS_ZONES ||
    !value.every((v) => typeof v === "number" && Number.isFinite(v))
  ) {
    throw new Error(`${key} is not one number per press zone`);
  }
  return value as number[];
}

export function parseSetpoints(value: unknown): Setpoints {
  const from = object(value, "setpoints");
  return {
    line_speed_m_s: number(from, "line_speed_m_s"),
    oven_c: number(from, "oven_c"),
    belt_c: perZone(from, "belt_c"),
  };
}

export function parseSample(value: unknown): Sample {
  const from = object(value, "sample");
  const commands = object(from["commands"], "commands");
  const wallTime = from["wall_time"];
  return {
    wall_time: typeof wallTime === "string" ? wallTime : "",
    sim_time_s: number(from, "sim_time_s"),
    step_count: number(from, "step_count"),
    steps_pending: number(from, "steps_pending"),
    lockstep: boolean(from, "lockstep"),
    comm_timeout: boolean(from, "comm_timeout"),
    oven_c: number(from, "oven_c"),
    belt_c: perZone(from, "belt_c"),
    sheet_oven_exit_c: number(from, "sheet_oven_exit_c"),
    sheet_laydown_c: number(from, "sheet_laydown_c"),
    face_bottom_press_exit_c: number(from, "face_bottom_press_exit_c"),
    face_top_press_exit_c: number(from, "face_top_press_exit_c"),
    core_press_exit_c: number(from, "core_press_exit_c"),
    cure_min_press_exit: number(from, "cure_min_press_exit"),
    cure_core_press_exit: number(from, "cure_core_press_exit"),
    oven_power_kw: number(from, "oven_power_kw"),
    press_power_kw: perZone(from, "press_power_kw"),
    line_speed_m_s: number(from, "line_speed_m_s"),
    produced_m: number(from, "produced_m"),
    overruns: number(from, "overruns"),
    worst_lateness_ms: number(from, "worst_lateness_ms"),
    commands: {
      line_speed_m_s: number(commands, "line_speed_m_s"),
      oven_heater: number(commands, "oven_heater"),
      press_heater: perZone(commands, "press_heater"),
      run_mode: number(commands, "run_mode"),
      time_scale: number(commands, "time_scale"),
      comm_timeout_s: number(commands, "comm_timeout_s"),
    },
    setpoints: from["setpoints"] == null ? null : parseSetpoints(from["setpoints"]),
    foam_selected: foam(from, "foam_selected"),
    foam_laydown: foam(from, "foam_laydown"),
    foam_press_exit: foam(from, "foam_press_exit"),
  };
}

export function parseLink(value: unknown): Link {
  const from = object(value, "plant");
  const error = from["error"];
  return typeof error === "string" && error !== ""
    ? { connected: boolean(from, "connected"), error }
    : { connected: boolean(from, "connected") };
}

export function parseState(value: unknown): State {
  const from = object(value, "state");
  return {
    plant: parseLink(from["plant"]),
    sample: from["sample"] == null ? null : parseSample(from["sample"]),
  };
}

export function parseFault(value: unknown): FaultStatus {
  const from = object(value, "fault");
  const mode = from["mode"];
  if (mode !== "none" && mode !== "cut" && mode !== "delay") {
    throw new Error("mode is not none, cut or delay");
  }
  return { mode, delay_ms: number(from, "delay_ms"), connections: number(from, "connections") };
}

// ---- the history ----------------------------------------------------------

/**
 * The samples the page has seen, oldest first, ordered by the time of the
 * line. The time of the line is what the charts run on: a plant that runs
 * faster or slower than the clock still gives a true picture.
 */
export class History {
  private samples: Sample[] = [];

  constructor(private readonly capacity: number) {}

  get length(): number {
    return this.samples.length;
  }

  latest(): Sample | undefined {
    return this.samples[this.samples.length - 1];
  }

  /**
   * Takes a new sample from the stream. A sample that is not newer than the
   * last one is a repeat and is left out. One that is much older means the
   * plant has started again: what was seen before belongs to another run.
   */
  add(sample: Sample): void {
    const last = this.latest();
    if (last !== undefined) {
      if (sample.step_count < last.step_count) {
        this.samples = [];
      } else if (sample.sim_time_s <= last.sim_time_s) {
        return;
      }
    }
    this.samples.push(sample);
    if (this.samples.length > this.capacity) {
      this.samples.splice(0, this.samples.length - this.capacity);
    }
  }

  /**
   * Puts samples from the gateway's history in front of what the stream has
   * delivered since. Those that overlap with the stream are left out, and so
   * is what belongs to another run of the plant.
   */
  prepend(older: Sample[]): void {
    // The gateway may still hold a run from before the plant was started
    // again: only the last stretch in which time moves forward counts.
    let start = older.length - 1;
    while (start > 0 && (older[start - 1] as Sample).sim_time_s < (older[start] as Sample).sim_time_s) {
      start--;
    }
    const run = older.slice(Math.max(start, 0));
    const first = this.samples[0];
    const fits =
      first === undefined
        ? run
        : run.filter((s) => s.sim_time_s < first.sim_time_s && s.step_count < first.step_count);
    this.samples = [...fits, ...this.samples];
    if (this.samples.length > this.capacity) {
      this.samples.splice(0, this.samples.length - this.capacity);
    }
  }

  /** The samples of the last `seconds` of line time. */
  window(seconds: number): Sample[] {
    const last = this.latest();
    if (last === undefined) {
      return [];
    }
    const from = last.sim_time_s - seconds;
    let low = 0;
    let high = this.samples.length;
    while (low < high) {
      const middle = (low + high) >> 1;
      if ((this.samples[middle] as Sample).sim_time_s < from) {
        low = middle + 1;
      } else {
        high = middle;
      }
    }
    return this.samples.slice(low);
  }
}

// ---- the arithmetic of a chart --------------------------------------------

export interface Point {
  t: number;
  v: number;
}

/**
 * Thins a line to what a chart of `buckets` columns can show. Each column
 * keeps its lowest and its highest point, in the order they came, so a short
 * peak stays on the chart however far it is zoomed out.
 */
export function thin(points: Point[], t0: number, t1: number, buckets: number): Point[] {
  if (points.length <= 2 * buckets || !(t1 > t0)) {
    return points;
  }
  const out: Point[] = [];
  let column = -1;
  let low: Point | undefined;
  let high: Point | undefined;
  const flush = (): void => {
    if (low === undefined || high === undefined) {
      return;
    }
    if (low === high) {
      out.push(low);
    } else if (low.t < high.t) {
      out.push(low, high);
    } else {
      out.push(high, low);
    }
  };
  for (const point of points) {
    const at = Math.min(buckets - 1, Math.max(0, Math.floor(((point.t - t0) / (t1 - t0)) * buckets)));
    if (at !== column) {
      flush();
      column = at;
      low = high = point;
    } else {
      if (point.v < (low as Point).v) {
        low = point;
      }
      if (point.v > (high as Point).v) {
        high = point;
      }
    }
  }
  flush();
  return out;
}

/** Round values for an axis from `low` to `high`, about `count` of them. */
export function ticks(low: number, high: number, count: number): number[] {
  if (!(high > low) || count < 1) {
    return [low];
  }
  const rough = (high - low) / count;
  const magnitude = 10 ** Math.floor(Math.log10(rough));
  const step = [1, 2, 5, 10].map((m) => m * magnitude).find((s) => s >= rough) ?? 10 * magnitude;
  const out: number[] = [];
  for (let i = Math.ceil(low / step - 1e-9); i * step <= high + step * 1e-9; i++) {
    out.push(Number((i * step).toPrecision(12)));
  }
  return out;
}

/**
 * The range of an axis that shows all of `values` with some room, ending on
 * round numbers. Flat data still gets a range, `least` wide. With `bounds`
 * the range stays inside them: a share does not go above 100 %.
 */
export function extent(values: number[], least: number, bounds?: [number, number]): [number, number] {
  let low = Infinity;
  let high = -Infinity;
  for (const value of values) {
    low = Math.min(low, value);
    high = Math.max(high, value);
  }
  if (low > high) {
    return [0, least];
  }
  if (high - low < least) {
    const middle = (low + high) / 2;
    low = middle - least / 2;
    high = middle + least / 2;
  }
  const room = (high - low) * 0.08;
  low -= room;
  high += room;
  if (bounds !== undefined) {
    // Push the range back inside, keeping its width where there is space.
    const [floor, ceiling] = bounds;
    if (high > ceiling) {
      low -= high - ceiling;
      high = ceiling;
    }
    if (low < floor) {
      high = Math.min(ceiling, high + (floor - low));
      low = floor;
    }
  }
  const marks = ticks(low, high, 4);
  const step = marks.length > 1 ? (marks[1] as number) - (marks[0] as number) : least;
  const round = (value: number): number => Number(value.toPrecision(12));
  const out: [number, number] = [
    round(Math.floor(low / step + 1e-9) * step),
    round(Math.ceil(high / step - 1e-9) * step),
  ];
  return bounds === undefined ? out : [Math.max(bounds[0], out[0]), Math.min(bounds[1], out[1])];
}

const TIME_STEPS = [1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 14400];

/** Marks for a time axis in seconds, on round seconds, minutes or hours. */
export function timeTicks(t0: number, t1: number, count: number): number[] {
  if (!(t1 > t0) || count < 1) {
    return [];
  }
  const rough = (t1 - t0) / count;
  const step = TIME_STEPS.find((s) => s >= rough) ?? 86400;
  const out: number[] = [];
  for (let t = Math.ceil(t0 / step) * step; t <= t1; t += step) {
    out.push(t);
  }
  return out;
}

/** Line time as 4:05 or 1:04:05. */
export function clock(seconds: number): string {
  const whole = Math.max(0, Math.floor(seconds));
  const h = Math.floor(whole / 3600);
  const m = Math.floor((whole % 3600) / 60);
  const s = whole % 60;
  const two = (n: number): string => String(n).padStart(2, "0");
  return h > 0 ? `${h}:${two(m)}:${two(s)}` : `${m}:${two(s)}`;
}

// ---- units and the recipe form --------------------------------------------

/** The line speed is shown in m/min, the way it is said on a panel line. */
export const metresPerMinute = (metresPerSecond: number): number => metresPerSecond * 60;

/** The limits of the gateway, in the units of the form. */
export const LIMITS = {
  speedMPerMin: { min: 0, max: 60 },
  temperatureC: { min: 0, max: 200 },
} as const;

export interface RecipeText {
  speed: string;
  oven: string;
  belts: string[];
}

export type RecipeResult = { ok: true; setpoints: Setpoints } | { ok: false; error: string };

/** What the form shows for these setpoints. */
export function recipeText(setpoints: Setpoints): RecipeText {
  return {
    speed: String(Number(metresPerMinute(setpoints.line_speed_m_s).toFixed(2))),
    oven: String(Number(setpoints.oven_c.toFixed(1))),
    belts: setpoints.belt_c.map((belt) => String(Number(belt.toFixed(1)))),
  };
}

function field(text: string, name: string, limit: { min: number; max: number }, unit: string): number {
  const trimmed = text.trim().replace(",", ".");
  const value = trimmed === "" ? NaN : Number(trimmed);
  if (!Number.isFinite(value)) {
    throw new Error(`${name} needs a number`);
  }
  if (value < limit.min || value > limit.max) {
    throw new Error(`${name} must be ${limit.min} to ${limit.max} ${unit}`);
  }
  return value;
}

/**
 * Reads the form. The gateway checks again; checking here means a typing
 * mistake is named next to the field and never leaves the page.
 */
export function readRecipe(text: RecipeText): RecipeResult {
  try {
    if (text.belts.length !== PRESS_ZONES) {
      throw new Error("one belt temperature per press zone is needed");
    }
    const speed = field(text.speed, "Line speed", LIMITS.speedMPerMin, "m/min");
    const oven = field(text.oven, "Oven", LIMITS.temperatureC, "°C");
    const belts = text.belts.map((belt, zone) =>
      field(belt, `Press zone ${zone + 1}`, LIMITS.temperatureC, "°C"),
    );
    // The plant keeps the speed in mm/s, which is steps of 0.06 m/min. The
    // gateway answers with what was stored, and the form then shows that.
    return { ok: true, setpoints: { line_speed_m_s: speed / 60, oven_c: oven, belt_c: belts } };
  } catch (error) {
    return { ok: false, error: error instanceof Error ? error.message : String(error) };
  }
}

/** Whether two recipes are the same at the resolution of the form. */
export function sameRecipe(a: RecipeText, b: RecipeText): boolean {
  return a.speed === b.speed && a.oven === b.oven && a.belts.join("|") === b.belts.join("|");
}

// ---- the line itself ------------------------------------------------------

/**
 * Where the stations are along the line, in metres from the oven entry.
 * These are the lengths of the plant's reference line (LineParams::reference
 * in services/plant/src/line.cpp). The plant does not send them, so a plant
 * built with other lengths would be drawn with these.
 */
export const LINE = {
  oven: 6,
  gap: 2, // from the oven exit to where the foam is laid
  zone: 8, // each of the press zones
} as const;

/** Where the foam is laid and the press begins. */
export const LAYDOWN_M = LINE.oven + LINE.gap;
export const PRESS_M = LINE.zone * PRESS_ZONES;
/** Where the panel leaves the press. */
export const EXIT_M = LAYDOWN_M + PRESS_M;

/** The oven, where a press zone is asked for by its number from 0. */
export const OVEN = -1;

/**
 * What a heater does, in percent of its full power. The plant keeps the last
 * command in its registers while it forces the heaters off, so the command
 * alone would show a heater at work that is not.
 */
export function heating(sample: Sample, zone: number): number {
  if (sample.comm_timeout) {
    return 0;
  }
  const command = zone === OVEN ? sample.commands.oven_heater : (sample.commands.press_heater[zone] ?? 0);
  return Math.min(100, Math.max(0, command * 100));
}

/** Seconds a panel spends between the belts at this speed, or null at standstill. */
export function pressTime(lineSpeedMPerS: number): number | null {
  return lineSpeedMPerS > 0 ? PRESS_M / lineSpeedMPerS : null;
}

/**
 * What the foam on the line is doing, in words, or "" when there is nothing
 * to say. After a change the press holds two foams for one pass: the old one
 * ahead, the new one behind it.
 */
export function foamNote(sample: Sample): string {
  if (sample.foam_laydown === "none") {
    return "This plant runs without foam chemistry.";
  }
  if (sample.foam_laydown !== sample.foam_press_exit) {
    const pass = pressTime(sample.line_speed_m_s);
    return (
      `${FOAM_NAME[sample.foam_laydown]} is laid, ${FOAM_NAME[sample.foam_press_exit]} still leaves the press` +
      (pass === null ? "." : `: a pass takes ${clock(pass)} min.`)
    );
  }
  return "";
}

// ---- the line in motion ---------------------------------------------------
//
// The plant reports how much panel it has made and how fast it runs. From
// these two the page moves the drawing: the sheets, the coils, the belts.
//
// What comes after the press is not in the plant: it has no saw. The saw and
// the cut panels are drawn from the length produced alone, with the lengths
// below, so that the strand is seen to end up as panels. They show nothing
// that is measured.

/** Length of a cut panel, as the page draws it. */
export const PANEL_M = 3;
/** Where the saw waits, in metres from the oven entry. */
export const SAW_M = EXIT_M + 1.5;
/** How far the saw travels with the strand while it cuts. */
export const CUT_M = 1;
/** Length of the drawing behind the press: the saw and the table. */
export const RUNOUT_M = 8;
/** Where the drawing of the line ends. */
export const END_M = EXIT_M + RUNOUT_M;
/** The table takes a cut panel away a little faster than the strand follows. */
const TABLE_LEAD = 0.15;

/**
 * The longest the page goes on moving the line without word from it, in
 * seconds of the clock. The gateway sends five samples in this time.
 */
export const COAST_S = 1;

/**
 * How fast the line runs past the eye `elapsedS` seconds after a sample, in
 * metres per second of the clock. A line in lockstep moves when it is
 * stepped, not with the clock, and one that is not heard from is taken to
 * stand.
 */
export function pace(sample: Sample, elapsedS: number): number {
  if (sample.lockstep || elapsedS > COAST_S) {
    return 0;
  }
  return Math.max(0, sample.line_speed_m_s * sample.commands.time_scale);
}

/** The length produced, `elapsedS` seconds of the clock after a sample said it. */
export function travelled(sample: Sample, elapsedS: number): number {
  return sample.produced_m + pace(sample, 0) * Math.min(Math.max(elapsedS, 0), COAST_S);
}

/** How much of what the drawing is off it makes up in a second, while running. */
const LEAN = 0.3;

/**
 * Where the drawing should be, `dt` seconds after it showed `shown`, when
 * the line is at `target` and runs at `rate` metres per second.
 *
 * The drawing runs at the speed of the line and only leans towards the
 * target: samples come unevenly and in steps of the register, and a drawing
 * that chased each one would stutter and step back (the plant counts the
 * length produced in steps of half a metre). So a running line is
 * drawn between half and one and a half times its speed, never backwards.
 * Only a line that stands is moved straight to where it is. A jump of more
 * than a panel is another run of the plant and is taken at once.
 */
export function follow(shown: number, target: number, rate: number, dt: number): number {
  const off = target - shown;
  if (!Number.isFinite(shown) || Math.abs(off) > PANEL_M) {
    return target;
  }
  const time = Math.max(dt, 0);
  if (!(rate > 0)) {
    return shown + off * (1 - Math.exp(-time * 4));
  }
  return shown + Math.min(1.5 * rate, Math.max(0.5 * rate, rate + LEAN * off)) * time;
}

export interface Saw {
  /** Metres from where it waits, in the direction of travel. */
  offset_m: number;
  /** Whether the blade is in the panel. */
  cutting: boolean;
}

/**
 * The saw after `produced` metres: it starts a cut every PANEL_M, travels
 * with the strand for CUT_M while it cuts, and is back before the next.
 */
export function saw(produced: number): Saw {
  const since = ((produced % PANEL_M) + PANEL_M) % PANEL_M;
  if (since < CUT_M) {
    return { offset_m: since, cutting: true };
  }
  return { offset_m: Math.max(0, 2 * CUT_M - since), cutting: false };
}

/** How many panels have been cut off the strand. */
export function panelsCut(produced: number): number {
  return Math.max(0, Math.floor((produced - CUT_M) / PANEL_M));
}

/** Where the uncut strand ends, in metres from the oven entry. */
export function strandEnd(produced: number): number {
  return SAW_M + produced - panelsCut(produced) * PANEL_M;
}

/**
 * The rear ends of the cut panels that are still on the table, the last one
 * cut first, in metres from the oven entry.
 */
export function panelsOnTable(produced: number): number[] {
  const rears: number[] = [];
  for (let cut = panelsCut(produced); cut >= 1; cut--) {
    const sinceCut = produced - cut * PANEL_M;
    const rear = SAW_M + sinceCut + TABLE_LEAD * (sinceCut - CUT_M);
    if (rear >= END_M) {
      break;
    }
    rears.push(rear);
  }
  return rears;
}

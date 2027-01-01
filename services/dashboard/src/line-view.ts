// The line from the side, in the direction of travel: coils, preheating
// oven, foam head, the double-belt press with its three zones, the saw and
// the table that takes the cut panels away.
//
// The drawing moves with the line: the sheets, the coils and the belts run
// at the speed the plant reports, over the length it says it has produced.
// The saw and the cut panels follow from that length alone, see model.ts.
//
// Lengths along the line are to scale, heights are not: a panel 0.1 m thick
// on a line of 32 m would be a hairline. Every unit that the controller
// heats carries its colour, the same as on the charts, and its values above
// it. What is measured on the product is written where it is measured.

import {
  COAST_S,
  CUT_M,
  END_M,
  EXIT_M,
  FOAM_NAME,
  LAYDOWN_M,
  LINE,
  OVEN,
  PANEL_M,
  PRESS_ZONES,
  SAW_M,
  type Sample,
  follow,
  heating,
  pace,
  panelsCut,
  panelsOnTable,
  saw,
  strandEnd,
  travelled,
} from "./model.js";

const SVG = "http://www.w3.org/2000/svg";
const HEIGHT = 330;
/** Room left of the oven for the coils, and a margin right of the table. */
const LEFT = 92;
const RIGHT = 24;
/** Below this the labels of neighbours would run into each other. */
const MIN_WIDTH = 1100;
/** The sheets are profiled: a rib every half metre shows them travel. */
const RIB_M = 0.5;
const RIB = 2.5;
/** The slats of a belt, about this far apart. */
const SLAT = 9;
const COIL = 15;
const BLADE = 13;
/** The teeth of the blade: fifteen around it. */
const TOOTH = (2 * Math.PI * BLADE) / 15;
/** More panels than the table can hold at once. */
const PANELS = 4;
/** Where the drawing rests for who asked for no motion: the saw at home. */
const REST_M = 2 * CUT_M;

// Heights of the drawing, top to bottom.
const Y = {
  name: 18,
  figure: 44,
  setpoint: 62,
  meter: 72,
  heater: 94,
  ovenTop: 116,
  sheetTop: 140, // the top sheet through the oven
  faceTop: 164, // the top face of the panel in the press
  faceBottom: 206, // the bottom sheet, all along
  ovenBottom: 232,
  beltHeight: 34,
  axis: 272,
  product: 296,
  productNote: 312,
} as const;

type Attributes = Record<string, string | number>;

const mod = (value: number, by: number): number => ((value % by) + by) % by;
const turned = (radians: number): number => mod((radians * 180) / Math.PI, 360);

/** A part that turns, and which way for a line that runs to the right. */
interface Wheel {
  spokes: SVGGElement;
  cx: number;
  cy: number;
  radius: number;
  turn: 1 | -1;
}

/** What moves in the drawing, to be placed anew for every frame. */
interface Moving {
  foam: SVGRectElement;
  sheets: Array<{ line: SVGPathElement; ribs: SVGPathElement; path: (end: number) => string; length: number }>;
  wheels: Wheel[];
  belts: Array<{ slats: SVGRectElement; pitch: number; turn: 1 | -1 }>;
  drops: SVGCircleElement[];
  panels: SVGGElement[];
  carriage: SVGGElement;
  arm: SVGLineElement;
  blade: SVGCircleElement;
  hub: SVGCircleElement;
}

function svg<K extends keyof SVGElementTagNameMap>(name: K, attributes: Attributes = {}): SVGElementTagNameMap[K] {
  const element = document.createElementNS(SVG, name);
  for (const [key, value] of Object.entries(attributes)) {
    element.setAttribute(key, String(value));
  }
  return element;
}

function text(content: string, className: string, attributes: Attributes): SVGTextElement {
  const element = svg("text", { class: className, ...attributes });
  element.textContent = content;
  return element;
}

/** The colour of a heated unit, and a light wash of it for its body. */
const colorOf = (zone: number): string => `var(--series-${zone === OVEN ? 1 : zone + 2})`;
const washOf = (zone: number): string => `color-mix(in srgb, ${colorOf(zone)} 14%, var(--surface))`;

export class LineView {
  private readonly frame: HTMLElement;
  private readonly plot: SVGSVGElement;
  private sample: Sample | undefined;
  private width = MIN_WIDTH;
  private moving: Moving | undefined;
  /** The length produced that the drawing shows now. */
  private shown = NaN;
  /** When the last new sample came, and the last frame was drawn. */
  private heardAt = 0;
  private drawnAt = 0;
  private waiting = false;
  private readonly still = window.matchMedia("(prefers-reduced-motion: reduce)");

  constructor(parent: HTMLElement) {
    this.frame = parent;
    this.plot = svg("svg", { height: HEIGHT, role: "img" });
    parent.append(this.plot);
    new ResizeObserver(() => this.draw()).observe(parent);
  }

  update(sample: Sample): void {
    // The page draws again for other reasons too: only a new sample is news
    // from the line.
    if (this.sample === undefined || sample.step_count !== this.sample.step_count) {
      this.heardAt = performance.now();
    }
    this.sample = sample;
    this.draw();
    this.run();
  }

  /** Pixels for a metre along the line. */
  private get scale(): number {
    return (this.width - LEFT - RIGHT) / END_M;
  }

  /** Pixels from the left for a place on the line, in metres from the oven entry. */
  private x(metres: number): number {
    return LEFT + metres * this.scale;
  }

  // ---- motion -------------------------------------------------------------

  private run(): void {
    if (!this.waiting) {
      this.waiting = true;
      requestAnimationFrame((now) => this.step(now));
    }
  }

  private step(now: number): void {
    this.waiting = false;
    const sample = this.sample;
    if (sample === undefined) {
      return;
    }
    if (this.still.matches) {
      this.shown = REST_M;
    } else {
      const heard = (now - this.heardAt) / 1000;
      // A page that was in the background has missed frames, not metres.
      const dt = Math.min((now - this.drawnAt) / 1000, 0.1);
      this.shown = follow(this.shown, travelled(sample, heard), pace(sample, heard), dt);
    }
    this.drawnAt = now;
    this.place(this.shown);
    // A line that is no longer heard from has come to rest a moment later.
    if (!this.still.matches && now - this.heardAt < (COAST_S + 1) * 1000) {
      this.run();
    }
  }

  /** Puts everything that moves where it is after `produced` metres. */
  private place(produced: number): void {
    const moving = this.moving;
    if (moving === undefined || !Number.isFinite(produced)) {
      return;
    }
    const run = produced * this.scale;
    const pitch = RIB_M * this.scale;

    const end = this.x(strandEnd(produced));
    moving.foam.setAttribute("width", String(Math.max(0, end - this.x(LAYDOWN_M))));
    for (const sheet of moving.sheets) {
      const d = sheet.path(end);
      sheet.line.setAttribute("d", d);
      sheet.ribs.setAttribute("d", d);
      // A rib stays on its place on the sheet, and so do the ribs of a panel
      // that is cut off: they are counted from the saw.
      sheet.ribs.setAttribute("stroke-dashoffset", String(-mod(sheet.length + run, pitch)));
    }
    for (const wheel of moving.wheels) {
      const angle = turned((wheel.turn * run) / wheel.radius);
      wheel.spokes.setAttribute("transform", `rotate(${angle.toFixed(2)} ${wheel.cx} ${wheel.cy})`);
    }
    for (const belt of moving.belts) {
      belt.slats.setAttribute("stroke-dashoffset", String(-belt.turn * mod(run, belt.pitch)));
    }
    moving.drops.forEach((drop, k) => {
      drop.setAttribute("cy", String(Y.sheetTop + 12 + mod(k * 14 + run * 1.5, 56)));
    });

    const rears = panelsOnTable(produced);
    moving.panels.forEach((panel, k) => {
      const rear = rears[k];
      panel.style.display = rear === undefined ? "none" : "";
      if (rear !== undefined) {
        panel.setAttribute("transform", `translate(${this.x(rear).toFixed(2)} 0)`);
      }
    });

    // The blade comes down at the start of a cut and is up again at its end.
    const { offset_m, cutting } = saw(produced);
    const depth = cutting ? Math.min(1, offset_m / 0.15, (CUT_M - offset_m) / 0.15) : 0;
    const bladeY = Y.faceTop - BLADE - 4 + depth * (BLADE + 16);
    moving.carriage.setAttribute("transform", `translate(${this.x(SAW_M + offset_m).toFixed(2)} 0)`);
    moving.arm.setAttribute("y2", String(bladeY));
    moving.blade.setAttribute("cy", String(bladeY));
    moving.blade.setAttribute("stroke-dashoffset", String(mod(run * 6, TOOTH)));
    moving.hub.setAttribute("cy", String(bladeY));
  }

  // ---- the drawing --------------------------------------------------------

  private draw(): void {
    this.width = Math.max(MIN_WIDTH, this.frame.clientWidth);
    this.plot.setAttribute("width", String(this.width));
    this.plot.setAttribute("viewBox", `0 0 ${this.width} ${HEIGHT}`);
    const sample = this.sample;
    this.plot.setAttribute("aria-label", sample === undefined ? "The line, from the side" : this.inWords(sample));
    this.plot.replaceChildren();

    const wheels: Wheel[] = [];
    this.drawOven();
    const product = this.drawProduct(wheels);
    const belts = this.drawPress(wheels);
    const table = this.drawTable();
    this.drawEnds();
    this.drawAxis();
    this.moving = { ...product, ...table, wheels, belts };
    if (sample !== undefined) {
      this.drawHeated(sample, OVEN, "Oven", 0, LINE.oven);
      for (let zone = 0; zone < PRESS_ZONES; zone++) {
        const from = LAYDOWN_M + zone * LINE.zone;
        this.drawHeated(sample, zone, `Press zone ${zone + 1}`, from, from + LINE.zone);
      }
      this.drawMeasured(sample);
      // Foam falls from the head while the line takes it away.
      const pouring = sample.line_speed_m_s > 0 || this.still.matches;
      for (const drop of product.drops) {
        drop.style.display = pouring ? "" : "none";
      }
    }
    this.place(Number.isFinite(this.shown) ? this.shown : (sample?.produced_m ?? 0));
  }

  /** Something round that turns: its body, and spokes that show it turn. */
  private wheel(wheels: Wheel[], cx: number, cy: number, radius: number, turn: 1 | -1, winds: number[] = []): void {
    const spokes = svg("g");
    for (const angle of [0, 60, 120]) {
      const dx = (radius - 2) * Math.cos((angle * Math.PI) / 180);
      const dy = (radius - 2) * Math.sin((angle * Math.PI) / 180);
      spokes.append(svg("line", { class: "spoke", x1: cx - dx, y1: cy - dy, x2: cx + dx, y2: cy + dy }));
    }
    this.plot.append(svg("circle", { class: "coil", cx, cy, r: radius }));
    for (const r of winds) {
      this.plot.append(svg("circle", { class: "wind", cx, cy, r }));
    }
    this.plot.append(spokes, svg("circle", { class: "hub", cx, cy, r: Math.min(4, radius / 3) }));
    wheels.push({ spokes, cx, cy, radius, turn });
  }

  private drawOven(): void {
    const box = svg("rect", {
      class: "unit",
      x: this.x(0),
      y: Y.ovenTop,
      width: this.x(LINE.oven) - this.x(0),
      height: Y.ovenBottom - Y.ovenTop,
      rx: 5,
    });
    box.style.stroke = colorOf(OVEN);
    box.style.fill = washOf(OVEN);
    this.plot.append(box);
  }

  /** The two sheets, and the foam between them from the foam head on. */
  private drawProduct(wheels: Wheel[]): Pick<Moving, "foam" | "sheets" | "drops"> {
    const coil = LEFT - 52;
    const start = coil + 14;
    const head = this.x(LAYDOWN_M);
    // The top sheet comes down to the thickness of the panel at the foam head.
    const bend = Math.max(this.x(LINE.oven) + 6, head - 34);
    const slope = Math.hypot(head - bend, Y.faceTop - Y.sheetTop) - (head - bend);
    const pitch = RIB_M * this.scale;

    const foam = svg("rect", { class: "foam", x: head, y: Y.faceTop, width: 0, height: Y.faceBottom - Y.faceTop });
    this.plot.append(foam);

    // Each sheet from its coil to where the strand ends, which the saw moves.
    const paths: Array<[(end: number) => string, number]> = [
      [(end) => `M${start},${Y.sheetTop} L${bend},${Y.sheetTop} L${head},${Y.faceTop} L${end},${Y.faceTop}`, slope],
      [(end) => `M${start},${Y.faceBottom} L${end},${Y.faceBottom}`, 0],
    ];
    const sheets = paths.map(([path, longer]) => {
      const line = svg("path", { class: "sheet" });
      const ribs = svg("path", { class: "ribs", "stroke-dasharray": `${RIB} ${pitch - RIB}` });
      this.plot.append(line, ribs);
      // How far along the sheet the saw is: the ribs are counted from there.
      return { line, ribs, path, length: this.x(SAW_M) - start + longer };
    });
    this.wheel(wheels, coil, Y.sheetTop, COIL, 1, [11, 8]);
    this.wheel(wheels, coil, Y.faceBottom, COIL, 1, [11, 8]);

    // The foam head: a small box above the gap, and what it pours.
    this.plot.append(
      svg("rect", { class: "machine", x: head - 26, y: Y.sheetTop - 30, width: 16, height: 22, rx: 3 }),
      svg("path", { class: "machine", d: `M${head - 21},${Y.sheetTop - 8} h6 l-1.5,6 h-3 z` }),
    );
    const drops = [0, 1, 2, 3].map(() => svg("circle", { class: "drop", cx: head - 18, cy: Y.sheetTop, r: 2.4 }));
    this.plot.append(...drops);
    return { foam, sheets, drops };
  }

  /** Two belts, each heated in three zones along its length. */
  private drawPress(wheels: Wheel[]): Moving["belts"] {
    const upper = Y.faceTop - 2 - Y.beltHeight;
    const lower = Y.faceBottom + 2;
    const length = this.x(EXIT_M) - this.x(LAYDOWN_M);
    // A whole number of slats around the belt, so that they close up.
    const around = 2 * (length - Y.beltHeight) + Math.PI * Y.beltHeight;
    const pitch = around / Math.max(1, Math.round(around / SLAT));
    const belts: Moving["belts"] = [];
    for (const y of [upper, lower]) {
      const shape = { x: this.x(LAYDOWN_M), y, width: length, height: Y.beltHeight, rx: Y.beltHeight / 2 };
      const slats = svg("rect", { class: "slats", ...shape, "stroke-dasharray": `3 ${pitch - 3}` });
      this.plot.append(svg("rect", { class: "belt", ...shape }), slats);
      // The side of a belt that lies on the panel goes with it: the lower
      // belt turns the way its outline is drawn, the upper one against it.
      const turn = y === lower ? 1 : -1;
      belts.push({ slats, pitch, turn });
      for (let zone = 0; zone < PRESS_ZONES; zone++) {
        const from = this.x(LAYDOWN_M + zone * LINE.zone);
        const to = this.x(LAYDOWN_M + (zone + 1) * LINE.zone);
        // Inside the belt, and short of the drums it turns on at both ends.
        const left = from + (zone === 0 ? Y.beltHeight + 2 : 3);
        const right = to - (zone === PRESS_ZONES - 1 ? Y.beltHeight + 2 : 3);
        const plate = svg("rect", { class: "unit", x: left, y: y + 7, width: right - left, height: Y.beltHeight - 14, rx: 3 });
        plate.style.stroke = colorOf(zone);
        plate.style.fill = washOf(zone);
        this.plot.append(plate);
      }
      for (const end of [this.x(LAYDOWN_M) + Y.beltHeight / 2, this.x(EXIT_M) - Y.beltHeight / 2]) {
        this.wheel(wheels, end, y + Y.beltHeight / 2, Y.beltHeight / 2 - 5, turn);
      }
    }
    return belts;
  }

  /** Behind the press: the saw that travels with the strand, and the table. */
  private drawTable(): Pick<Moving, "panels" | "carriage" | "arm" | "blade" | "hub"> {
    const from = this.x(EXIT_M);
    const to = this.x(END_M);
    const length = PANEL_M * this.scale;
    const pitch = RIB_M * this.scale;

    // Panels leave the drawing at the end of the table.
    const clip = svg("clipPath", { id: "line-table" });
    clip.append(svg("rect", { x: 0, y: 0, width: to, height: HEIGHT }));
    const onTable = svg("g", { "clip-path": "url(#line-table)" });
    const panels: SVGGElement[] = [];
    for (let k = 0; k < PANELS; k++) {
      const panel = svg("g");
      panel.append(svg("rect", { class: "foam", x: 0, y: Y.faceTop, width: length, height: Y.faceBottom - Y.faceTop }));
      for (const y of [Y.faceTop, Y.faceBottom]) {
        const d = `M0,${y} L${length},${y}`;
        panel.append(
          svg("path", { class: "sheet", d }),
          svg("path", { class: "ribs", d, "stroke-dasharray": `${RIB} ${pitch - RIB}` }),
        );
      }
      panels.push(panel);
      onTable.append(panel);
    }
    this.plot.append(clip, onTable);

    const rollers = Y.faceBottom + 6;
    for (let at = from + 12; at < to - 4; at += pitch) {
      this.plot.append(svg("circle", { class: "roller", cx: at, cy: rollers, r: 3.5 }));
    }
    this.plot.append(svg("line", { class: "mark", x1: from + 6, x2: to, y1: rollers + 6, y2: rollers + 6 }));

    // The saw: a rail above the panel, and on it the carriage with the blade.
    const rail = Y.faceTop - 46;
    const carriage = svg("g");
    const arm = svg("line", { class: "spoke", x1: 0, x2: 0, y1: rail + 6, y2: rail + 6 });
    const blade = svg("circle", { class: "blade", cx: 0, cy: rail, r: BLADE, "stroke-dasharray": `${TOOTH * 0.55} ${TOOTH * 0.45}` });
    const hub = svg("circle", { class: "hub", cx: 0, cy: rail, r: 2.5 });
    carriage.append(arm, svg("rect", { class: "machine", x: -9, y: rail - 6, width: 18, height: 12, rx: 2 }), blade, hub);
    this.plot.append(
      svg("line", { class: "rail", x1: this.x(SAW_M) - 12, x2: this.x(SAW_M + CUT_M) + 12, y1: rail, y2: rail }),
      carriage,
    );
    return { panels, carriage, arm, blade, hub };
  }

  private drawEnds(): void {
    const coil = LEFT - 52;
    const made = this.sample === undefined ? undefined : panelsCut(this.sample.produced_m);
    this.plot.append(
      text("Saw", "note", { x: this.x(SAW_M + CUT_M / 2), y: Y.axis, "text-anchor": "middle" }),
      text(made === undefined ? "" : `${made} ${made === 1 ? "panel" : "panels"} of ${PANEL_M} m`, "note", {
        x: this.x(END_M),
        y: Y.axis,
        "text-anchor": "end",
      }),
      text("Steel coils", "note", { x: coil, y: Y.axis, "text-anchor": "middle" }),
      text("travel ›", "note", { x: coil, y: Y.sheetTop - 28, "text-anchor": "middle" }),
    );
  }

  /** Metres along the line, at every place where something begins or ends. */
  private drawAxis(): void {
    const places = [0, LINE.oven, LAYDOWN_M];
    for (let zone = 1; zone <= PRESS_ZONES; zone++) {
      places.push(LAYDOWN_M + zone * LINE.zone);
    }
    for (const metres of places) {
      const at = this.x(metres);
      this.plot.append(
        svg("line", { class: "mark", x1: at, x2: at, y1: Y.ovenBottom + 8, y2: Y.axis - 13 }),
        text(`${metres} m`, "note", { x: at, y: Y.axis, "text-anchor": "middle" }),
      );
    }
  }

  /** Name, temperature, setpoint and heater of one unit, above its middle. */
  private drawHeated(sample: Sample, zone: number, name: string, from: number, to: number): void {
    const middle = (this.x(from) + this.x(to)) / 2;
    const temperature = zone === OVEN ? sample.oven_c : (sample.belt_c[zone] as number);
    const setpoint = zone === OVEN ? sample.setpoints?.oven_c : sample.setpoints?.belt_c[zone];
    const kw = zone === OVEN ? sample.oven_power_kw : (sample.press_power_kw[zone] as number);
    const share = heating(sample, zone);

    const title = text(name, "unit-name", { x: middle + 9, y: Y.name, "text-anchor": "middle" });
    this.plot.append(title);
    // The key in the unit's colour sits in front of the name, wherever that starts.
    const key = svg("rect", { x: middle + 9 - title.getComputedTextLength() / 2 - 18, y: Y.name - 6, width: 12, height: 3, rx: 1.5 });
    key.style.fill = colorOf(zone);
    this.plot.append(key);

    const figure = text(temperature.toFixed(1), "unit-figure", { x: middle, y: Y.figure, "text-anchor": "middle" });
    const unit = svg("tspan", { class: "unit-degrees", dx: 4 });
    unit.textContent = "°C";
    figure.append(unit);
    this.plot.append(
      figure,
      text(setpoint === undefined ? "no setpoint" : `setpoint ${setpoint.toFixed(1)} °C`, "note", {
        x: middle,
        y: Y.setpoint,
        "text-anchor": "middle",
      }),
    );

    const track = Math.min(150, this.x(to) - this.x(from) - 16);
    this.plot.append(
      svg("rect", { class: "meter-track", x: middle - track / 2, y: Y.meter, width: track, height: 6, rx: 3 }),
      svg("rect", { class: "meter-bar", x: middle - track / 2, y: Y.meter, width: (track * share) / 100, height: 6, rx: 3 }),
      text(
        sample.comm_timeout ? `heater forced off · ${kw.toFixed(1)} kW` : `heater ${share.toFixed(0)} % · ${kw.toFixed(1)} kW`,
        "note",
        { x: middle, y: Y.heater, "text-anchor": "middle" },
      ),
    );
  }

  /** What is measured on the product, where it is measured. */
  private drawMeasured(sample: Sample): void {
    const degrees = (value: number): string => `${value.toFixed(1)} °C`;

    // The sheets cool on the way from the oven to the foam.
    const gap = (this.x(LINE.oven) + this.x(LAYDOWN_M)) / 2;
    this.plot.append(
      text(`${sample.sheet_oven_exit_c.toFixed(1)} → ${degrees(sample.sheet_laydown_c)}`, "reading", {
        x: gap,
        y: Y.product,
        "text-anchor": "middle",
      }),
      text("sheets, oven to foam", "note", { x: gap, y: Y.productNote, "text-anchor": "middle" }),
    );

    // The panel as it leaves the press: its faces and its core, from the top
    // down, above the place where they are measured.
    const exit = this.x(EXIT_M) + 5;
    const right = exit + 9;
    const rows: Array<[string, number, number]> = [
      ["top face", sample.face_top_press_exit_c, Y.figure - 4],
      ["core", sample.core_press_exit_c, Y.figure + 14],
      ["bottom face", sample.face_bottom_press_exit_c, Y.figure + 32],
    ];
    this.plot.append(svg("line", { class: "gauge", x1: exit, x2: exit, y1: Y.name - 10, y2: Y.faceTop - 6 }));
    // Which foam this panel is made of: after a change, not yet the one laid.
    const title = text("Press exit", "unit-name", { x: right, y: Y.name });
    if (sample.foam_press_exit !== "none") {
      const made = svg("tspan", { class: "note", dx: 6 });
      made.textContent = FOAM_NAME[sample.foam_press_exit];
      title.append(made);
    }
    this.plot.append(title);
    if (sample.foam_laydown !== "none") {
      this.plot.append(
        text(FOAM_NAME[sample.foam_laydown], "unit-name", {
          x: this.x(LAYDOWN_M) - 18,
          y: Y.sheetTop - 38,
          "text-anchor": "middle",
        }),
      );
    }
    for (const [name, value, y] of rows) {
      const row = text(degrees(value), "reading", { x: right, y });
      const label = svg("tspan", { class: "note", dx: 6 });
      label.textContent = name;
      row.append(label);
      this.plot.append(row);
    }
  }

  /** The drawing for who cannot see it. */
  private inWords(sample: Sample): string {
    const belts = sample.belt_c.map((belt, zone) => `press zone ${zone + 1} ${belt.toFixed(1)}`).join(", ");
    return (
      `The line from the side. Oven ${sample.oven_c.toFixed(1)} °C, ${belts} °C. ` +
      `Sheets ${sample.sheet_oven_exit_c.toFixed(1)} °C leaving the oven and ` +
      `${sample.sheet_laydown_c.toFixed(1)} °C at the foam. At the press exit the core is ` +
      `${sample.core_press_exit_c.toFixed(1)} °C and the faces are ` +
      `${sample.face_top_press_exit_c.toFixed(1)} and ${sample.face_bottom_press_exit_c.toFixed(1)} °C.`
    );
  }
}

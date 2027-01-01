// The line from the side, in the direction of travel: coils, preheating
// oven, foam head, the double-belt press with its three zones, the saw and
// the table that takes the cut panels away.
//
// The drawing moves with the line: the sheets, the coils and the belts run
// at the speed the plant reports, over the length it says it has produced,
// and the saw cuts where the plant's saw does. The state of the process is
// drawn on the thing it belongs to: a heater glows as it works, the foam
// rises behind the foam head, a change of foam travels with the product, a
// panel cut too early is marked. The product can be coloured by what the
// plant knows of it along the line, its temperature or its cure.
//
// Lengths along the line are to scale, heights are not: a panel 0.1 m thick
// on a line of 40 m would be a hairline. Every unit that the controller
// heats carries its colour, the same as on the charts, and its values above
// it. What is measured on the product is written where it is measured.

import {
  COAST_S,
  CUT_M,
  END_M,
  EXIT_M,
  FOAM_NAME,
  type FaultStatus,
  type Foam,
  LAYDOWN_M,
  LINE,
  OVEN,
  PRESS_ZONES,
  SAW_M,
  type Sample,
  type Table,
  type Tint,
  cureColor,
  foamAt,
  foamBefore,
  foamRise,
  follow,
  heatColor,
  heating,
  linkNotice,
  observedPace,
  pace,
  productAt,
  table,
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
/** As many panels as the plant remembers. */
const PANELS = 4;
/** Liquid foam under the foam head, as a share of the panel's thickness. */
const POURED = 0.15;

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
const celsius = (value: number): string => `${value.toFixed(1)} °C`;
const percent = (fraction: number): string => `${(fraction * 100).toFixed(1)} %`;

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

/** The colour of a heated unit. */
const colorOf = (zone: number): string => `var(--series-${zone === OVEN ? 1 : zone + 2})`;
/**
 * The body of a heated unit glows with what its heater does: a light wash
 * of its colour when it rests, most of the colour at full power.
 */
const glowOf = (zone: number, share: number): string =>
  `color-mix(in srgb, ${colorOf(zone)} ${(8 + 0.6 * share).toFixed(0)}%, var(--surface))`;
const foamColor = (foam: Foam): string => (foam === "pir" ? "var(--foam-pir)" : "var(--foam)");
/** The product takes its colours from the two gradients of drawColours. */
const FOAM_FILL = "url(#line-foam)";
const STEEL_STROKE = "url(#line-steel)";

/** A part that turns, and which way for a line that runs to the right. */
interface Wheel {
  spokes: SVGGElement;
  cx: number;
  cy: number;
  radius: number;
  turn: 1 | -1;
}

/** One cut panel on the table: its foam, its two faces, and what marks a reject. */
interface PanelParts {
  group: SVGGElement;
  foam: SVGRectElement;
  faces: SVGPathElement[];
  ribs: SVGPathElement[];
  frame: SVGRectElement;
  label: SVGTextElement;
}

/** What moves in the drawing, to be placed anew for every frame. */
interface Moving {
  foam: SVGPathElement;
  sheets: Array<{ line: SVGPathElement; ribs: SVGPathElement; path: (end: number) => string; length: number }>;
  wheels: Wheel[];
  belts: Array<{ slats: SVGRectElement; pitch: number; turn: 1 | -1 }>;
  drops: SVGCircleElement[];
  panels: PanelParts[];
  carriage: SVGGElement;
  arm: SVGLineElement;
  blade: SVGCircleElement;
  hub: SVGCircleElement;
}

export class LineView {
  private readonly frame: HTMLElement;
  private readonly plot: SVGSVGElement;
  private readonly tip: HTMLElement;
  private sample: Sample | undefined;
  private fault: FaultStatus | null = null;
  private tint: Tint = "foam";
  private width = MIN_WIDTH;
  private moving: Moving | undefined;
  /** What is behind the press in the frame that is on the screen. */
  private placed: Table | undefined;
  /** The length produced that the drawing shows now. */
  private shown = NaN;
  /** When the last new sample came, and the last frame was drawn. */
  private heardAt = 0;
  private drawnAt = 0;
  private waiting = false;
  /** The pace the samples themselves show, in metres per second of the clock. */
  private observed = 0;
  /** Where the pointer is over the drawing, in pixels from its left, or null. */
  private pointer: number | null = null;
  private readonly still = window.matchMedia("(prefers-reduced-motion: reduce)");

  constructor(parent: HTMLElement) {
    this.frame = parent;
    this.plot = svg("svg", { height: HEIGHT, role: "img" });
    this.tip = document.createElement("div");
    this.tip.className = "line-tip";
    this.tip.hidden = true;
    parent.append(this.plot, this.tip);
    new ResizeObserver(() => this.draw()).observe(parent);

    // Pointing at a place on the line tells what the product is like there.
    this.plot.addEventListener("pointermove", (event) => {
      this.pointer = event.clientX - this.plot.getBoundingClientRect().left;
      this.probe();
    });
    this.plot.addEventListener("pointerleave", () => {
      this.pointer = null;
      this.probe();
    });
  }

  update(sample: Sample, fault: FaultStatus | null): void {
    // The page draws again for other reasons too: only a new sample is news
    // from the line.
    const before = this.sample;
    if (before === undefined || sample.step_count !== before.step_count) {
      const now = performance.now();
      if (before !== undefined && sample.step_count > before.step_count) {
        this.observed = observedPace(this.observed, sample.produced_m - before.produced_m, (now - this.heardAt) / 1000);
      } else {
        this.observed = 0;
      }
      this.heardAt = now;
    }
    this.sample = sample;
    this.fault = fault;
    this.draw();
    this.run();
  }

  /** What the panel is coloured by. */
  setTint(tint: Tint): void {
    this.tint = tint;
    this.draw();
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
      // No motion asked for: the drawing is where the last sample has it.
      this.shown = sample.produced_m;
    } else {
      const heard = (now - this.heardAt) / 1000;
      // A page that was in the background has missed frames, not metres.
      const dt = Math.min((now - this.drawnAt) / 1000, 0.1);
      this.shown = follow(
        this.shown,
        travelled(sample, heard, this.observed),
        pace(sample, heard, this.observed),
        dt,
      );
    }
    this.drawnAt = now;
    this.place();
    // A line that is no longer heard from has come to rest a moment later.
    if (!this.still.matches && now - this.heardAt < (COAST_S + 1) * 1000) {
      this.run();
    }
  }

  /** The foam from the foam head to where the strand ends: a wedge that rises, then the full panel. */
  private foamPath(end: number): string {
    const head = this.x(LAYDOWN_M);
    const thickness = Y.faceBottom - Y.faceTop;
    const rise = foamRise(this.sample?.line_speed_m_s ?? 0) * this.scale;
    let d = `M${head},${Y.faceBottom}`;
    const steps = 8;
    for (let k = 0; k <= steps; k++) {
      const along = k / steps;
      const at = head + along * rise;
      if (at > end) {
        break;
      }
      // Quick at first and slower as it fills the gap.
      const height = POURED + (1 - POURED) * (1 - (1 - along) ** 2);
      d += ` L${at.toFixed(1)},${(Y.faceBottom - height * thickness).toFixed(1)}`;
    }
    if (end > head + rise) {
      d += ` L${end.toFixed(1)},${Y.faceTop}`;
    }
    return `${d} L${Math.max(end, head).toFixed(1)},${Y.faceBottom} Z`;
  }

  /** Puts everything that moves where it is after the length the drawing shows. */
  private place(): void {
    const moving = this.moving;
    const sample = this.sample;
    if (moving === undefined || sample === undefined || !Number.isFinite(this.shown)) {
      return;
    }
    const px = this.scale;
    const pitch = RIB_M * px;
    // What only shows that the line runs stands still for who asked for that.
    const run = this.still.matches ? 0 : this.shown * px;
    const behind = table(sample, this.shown - sample.produced_m);
    this.placed = behind;

    const end = this.x(behind.strand_end_m);
    moving.foam.setAttribute("d", this.foamPath(end));
    for (const sheet of moving.sheets) {
      const d = sheet.path(end);
      sheet.line.setAttribute("d", d);
      sheet.ribs.setAttribute("d", d);
      // A rib stays on its place on the sheet, also on a panel that is cut off.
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

    moving.panels.forEach((parts, k) => {
      const panel = behind.panels[k];
      parts.group.style.display = panel === undefined ? "none" : "";
      if (panel === undefined) {
        return;
      }
      const rear = this.x(panel.rear_m);
      const length = panel.length_m * px;
      parts.foam.setAttribute("x", rear.toFixed(2));
      parts.foam.setAttribute("width", length.toFixed(2));
      const phase = this.still.matches ? 0 : -mod(panel.cut_at_m * px, pitch);
      [Y.faceTop, Y.faceBottom].forEach((y, face) => {
        const d = `M${rear.toFixed(2)},${y} L${(rear + length).toFixed(2)},${y}`;
        (parts.faces[face] as SVGPathElement).setAttribute("d", d);
        (parts.ribs[face] as SVGPathElement).setAttribute("d", d);
        (parts.ribs[face] as SVGPathElement).setAttribute("stroke-dashoffset", String(phase));
      });
      // A panel that was cut before it had cured is marked, with a sign and
      // its cure, not by colour alone.
      parts.frame.style.display = panel.rejected ? "" : "none";
      parts.label.style.display = panel.rejected ? "" : "none";
      if (panel.rejected) {
        parts.frame.setAttribute("x", (rear + 1.5).toFixed(2));
        parts.frame.setAttribute("width", Math.max(0, length - 3).toFixed(2));
        parts.label.setAttribute("x", (rear + length / 2).toFixed(2));
        parts.label.textContent = `✕ ${(panel.cure_min * 100).toFixed(0)} %`;
      }
    });

    // The blade comes down at the start of a cut and is up again at its end.
    const { offset_m, cutting } = behind.saw;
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
    this.drawColours();
    this.drawOven();
    const product = this.drawProduct(wheels);
    const belts = this.drawPress(wheels);
    const behind = this.drawTable();
    this.drawEnds();
    this.drawAxis();
    this.moving = { ...product, ...behind, wheels, belts };
    if (sample !== undefined) {
      this.drawHeated(sample, OVEN, "Oven", 0, LINE.oven);
      for (let zone = 0; zone < PRESS_ZONES; zone++) {
        const from = LAYDOWN_M + zone * LINE.zone;
        this.drawHeated(sample, zone, `Press zone ${zone + 1}`, from, from + LINE.zone);
      }
      this.drawMeasured(sample);
      this.drawFoamChange(sample);
      this.drawNotice(sample);
      // Foam falls from the head while the line takes it away.
      const pouring = sample.line_speed_m_s > 0 || this.still.matches;
      for (const drop of product.drops) {
        drop.style.display = pouring ? "" : "none";
      }
    }
    if (!Number.isFinite(this.shown) && sample !== undefined) {
      this.shown = sample.produced_m;
    }
    this.place();
    this.probe();
  }

  /**
   * The colours of the product along the line, as two gradients that lie
   * still while the product runs through them: one for the foam, one for
   * the steel. They are what the plant reports for each place.
   */
  private drawColours(): void {
    const sample = this.sample;
    const across = { gradientUnits: "userSpaceOnUse", x1: this.x(0), x2: this.x(END_M), y1: 0, y2: 0 };
    const foam = svg("linearGradient", { id: "line-foam", ...across });
    const steel = svg("linearGradient", { id: "line-steel", ...across });
    const stop = (into: SVGLinearGradientElement, metres: number, color: string): void => {
      const element = svg("stop", { offset: Math.min(1, Math.max(0, metres / END_M)).toFixed(4) });
      element.style.stopColor = color;
      into.append(element);
    };

    if (sample === undefined || this.tint === "foam") {
      const laid = sample?.foam_laydown ?? "pur";
      const front = sample?.foam_front_m ?? 0;
      stop(foam, 0, foamColor(laid));
      if (front > 0 && front < END_M) {
        // A hard edge: two foams do not mix on the line.
        stop(foam, front, foamColor(laid));
        stop(foam, front, foamColor(foamBefore(laid)));
      }
      stop(foam, END_M, foamColor(front > 0 && front < END_M ? foamBefore(laid) : laid));
      stop(steel, 0, "var(--text)");
    } else {
      const { spacing_m } = sample.profile;
      for (let metres = 0; metres <= END_M + 1e-9; metres += spacing_m) {
        const here = productAt(sample.profile, metres);
        stop(foam, metres, this.tint === "cure" ? cureColor(here.cure_min) : heatColor(here.core_c));
        stop(steel, metres, this.tint === "cure" ? "var(--text)" : heatColor(here.face_c));
      }
    }
    const defs = svg("defs");
    defs.append(foam, steel);
    this.plot.append(defs);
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
    this.heat(box, OVEN);
    this.plot.append(box);
  }

  /** The body of a heated unit, in the colour of what its heater does now. */
  private heat(body: SVGElement, zone: number): void {
    const sample = this.sample;
    body.style.stroke = colorOf(zone);
    body.style.fill = glowOf(zone, sample === undefined ? 0 : heating(sample, zone));
    // Forced off is not the same as resting: the unit is struck out.
    body.classList.toggle("off", sample?.comm_timeout === true);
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

  /** The two sheets, and the foam between them from the foam head on. */
  private drawProduct(wheels: Wheel[]): Pick<Moving, "foam" | "sheets" | "drops"> {
    const coil = LEFT - 52;
    const start = coil + 14;
    const head = this.x(LAYDOWN_M);
    // The top sheet comes down to the thickness of the panel at the foam head.
    const bend = Math.max(this.x(LINE.oven) + 6, head - 34);
    const slope = Math.hypot(head - bend, Y.faceTop - Y.sheetTop) - (head - bend);
    const pitch = RIB_M * this.scale;

    // A long panel reaches past the end of the table before it is cut.
    const clip = svg("clipPath", { id: "line-strand" });
    clip.append(svg("rect", { x: 0, y: 0, width: this.x(END_M), height: HEIGHT }));
    const strand = svg("g", { "clip-path": "url(#line-strand)" });
    const foam = svg("path", { class: "foam" });
    foam.style.fill = FOAM_FILL;
    strand.append(foam);

    // Each sheet from its coil to where the strand ends, which the saw moves.
    const paths: Array<[(end: number) => string, number]> = [
      [(end) => `M${start},${Y.sheetTop} L${bend},${Y.sheetTop} L${head},${Y.faceTop} L${end},${Y.faceTop}`, slope],
      [(end) => `M${start},${Y.faceBottom} L${end},${Y.faceBottom}`, 0],
    ];
    const sheets = paths.map(([path, longer]) => {
      const line = svg("path", { class: "sheet" });
      const ribs = svg("path", { class: "ribs", "stroke-dasharray": `${RIB} ${pitch - RIB}` });
      line.style.stroke = STEEL_STROKE;
      ribs.style.stroke = STEEL_STROKE;
      strand.append(line, ribs);
      // How far along the sheet the saw is: the ribs are counted from there.
      return { line, ribs, path, length: this.x(SAW_M) - start + longer };
    });
    this.plot.append(clip, strand);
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
        this.heat(plate, zone);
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
    const pitch = RIB_M * this.scale;

    // Panels leave the drawing at the end of the table.
    const clip = svg("clipPath", { id: "line-table" });
    clip.append(svg("rect", { x: 0, y: 0, width: to, height: HEIGHT }));
    const onTable = svg("g", { "clip-path": "url(#line-table)" });
    const panels: PanelParts[] = [];
    for (let k = 0; k < PANELS; k++) {
      const group = svg("g");
      const foam = svg("rect", { class: "foam", y: Y.faceTop, height: Y.faceBottom - Y.faceTop });
      const faces = [svg("path", { class: "sheet" }), svg("path", { class: "sheet" })];
      const ribs = [0, 1].map(() => svg("path", { class: "ribs", "stroke-dasharray": `${RIB} ${pitch - RIB}` }));
      const frame = svg("rect", { class: "rejected", y: Y.faceTop + 3, height: Y.faceBottom - Y.faceTop - 6, rx: 2 });
      const label = text("", "reject", { y: (Y.faceTop + Y.faceBottom) / 2, dy: "0.35em", "text-anchor": "middle" });
      foam.style.fill = FOAM_FILL;
      for (const steel of [...faces, ...ribs]) {
        steel.style.stroke = STEEL_STROKE;
      }
      group.append(foam, ...faces, ...ribs, frame, label);
      panels.push({ group, foam, faces, ribs, frame, label });
      onTable.append(group);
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
    const sample = this.sample;
    const cut =
      sample === undefined
        ? ""
        : `${sample.panels_cut} ${sample.panels_cut === 1 ? "panel" : "panels"} cut` +
          (sample.panels_rejected > 0 ? ` · ${sample.panels_rejected} rejected` : "");
    const saw = sample === undefined ? "Saw" : `Saw · ${Number(sample.panel_length_m.toFixed(2))} m`;
    this.plot.append(
      text(saw, "note", { x: this.x(SAW_M + CUT_M / 2), y: Y.axis, "text-anchor": "middle" }),
      text(cut, "note", { x: this.x(END_M), y: Y.product, "text-anchor": "end" }),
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
    // The sheets cool on the way from the oven to the foam.
    const gap = (this.x(LINE.oven) + this.x(LAYDOWN_M)) / 2;
    this.plot.append(
      text(`${sample.sheet_oven_exit_c.toFixed(1)} → ${celsius(sample.sheet_laydown_c)}`, "reading", {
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
      const row = text(celsius(value), "reading", { x: right, y });
      const label = svg("tspan", { class: "note", dx: 6 });
      label.textContent = name;
      row.append(label);
      this.plot.append(row);
    }
  }

  /** Where one foam ends and the other begins, named on both sides. */
  private drawFoamChange(sample: Sample): void {
    const front = sample.foam_front_m;
    // In the colours of temperature or cure the two foams look alike, and
    // their names would not be read on them: pointing at the line tells.
    if (this.tint !== "foam" || !(front > LAYDOWN_M && front < END_M) || sample.foam_laydown === "none") {
      return;
    }
    const at = this.x(front);
    const middle = (Y.faceTop + Y.faceBottom) / 2;
    const name = (foam: Foam, dx: number, anchor: string): SVGTextElement =>
      text(FOAM_NAME[foam], "foam-name", { x: at + dx, y: middle, dy: "0.35em", "text-anchor": anchor });
    this.plot.append(
      svg("line", { class: "foam-change", x1: at, x2: at, y1: Y.faceTop + 1, y2: Y.faceBottom - 1 }),
      name(sample.foam_laydown, -6, "end"),
      name(foamBefore(sample.foam_laydown), 6, "start"),
    );
  }

  /** What is wrong between controller and plant, below the press it concerns. */
  private drawNotice(sample: Sample): void {
    const notice = linkNotice(sample, this.fault);
    if (notice === null) {
      return;
    }
    const sign = notice.kind === "critical" ? "✕" : "!";
    this.plot.append(
      text(`${sign}  ${notice.text}`, `notice ${notice.kind}`, {
        x: this.x(LAYDOWN_M + (EXIT_M - LAYDOWN_M) / 2),
        y: Y.product,
        "text-anchor": "middle",
      }),
    );
  }

  // ---- pointing at the line -----------------------------------------------

  /** The station at a place on the line, in words. */
  private station(metres: number): string {
    if (metres < LINE.oven) {
      return "oven";
    }
    if (metres < LAYDOWN_M) {
      return "between oven and foam head";
    }
    if (metres < EXIT_M) {
      return `press zone ${Math.min(PRESS_ZONES, Math.floor((metres - LAYDOWN_M) / LINE.zone) + 1)}`;
    }
    return metres < SAW_M ? "behind the press" : "table";
  }

  /** A hairline where the pointer is, and what the product is like there. */
  private probe(): void {
    this.plot.querySelector(".probe")?.remove();
    const sample = this.sample;
    const at = this.pointer;
    const metres = at === null ? NaN : (at - LEFT) / this.scale;
    if (sample === undefined || at === null || !(metres >= 0 && metres <= END_M)) {
      this.tip.hidden = true;
      return;
    }
    this.plot.append(svg("line", { class: "probe", x1: at, x2: at, y1: Y.ovenTop - 8, y2: Y.axis - 13 }));

    const here = productAt(sample.profile, metres);
    const foamed = metres >= LAYDOWN_M;
    const rows: Array<[string, string]> = [[foamed ? "Facing" : "Sheet", celsius(here.face_c)]];
    if (foamed) {
      rows.push(["Core", celsius(here.core_c)]);
      if (sample.foam_laydown !== "none") {
        rows.push(["Cure, weakest point", percent(here.cure_min)], ["Foam", FOAM_NAME[foamAt(sample, metres)]]);
      }
    }
    const panel = this.placed?.panels.find((p) => metres >= p.rear_m && metres <= p.rear_m + p.length_m);
    if (panel !== undefined) {
      rows.push([
        "Panel",
        `${Number(panel.length_m.toFixed(2))} m, ` +
          (sample.foam_laydown === "none"
            ? "cut"
            : `${percent(panel.cure_min)} when cut: ${panel.rejected ? "rejected" : "good"}`),
      ]);
    }

    const head = document.createElement("strong");
    head.textContent = `${metres.toFixed(1)} m · ${this.station(metres)}`;
    const list = document.createElement("dl");
    for (const [name, value] of rows) {
      const term = document.createElement("dt");
      term.textContent = name;
      const detail = document.createElement("dd");
      detail.textContent = value;
      list.append(term, detail);
    }
    this.tip.replaceChildren(head, list);
    this.tip.hidden = false;
    // Right of the hairline, or left of it where the drawing ends.
    const room = this.width - at;
    this.tip.style.left = room > 250 ? `${at + 12}px` : "";
    this.tip.style.right = room > 250 ? "" : `${this.width - at + 12}px`;
  }

  /** The drawing for who cannot see it. */
  private inWords(sample: Sample): string {
    const belts = sample.belt_c.map((belt, zone) => `press zone ${zone + 1} ${belt.toFixed(1)}`).join(", ");
    const notice = linkNotice(sample, this.fault);
    return (
      `The line from the side. Oven ${sample.oven_c.toFixed(1)} °C, ${belts} °C. ` +
      `Sheets ${sample.sheet_oven_exit_c.toFixed(1)} °C leaving the oven and ` +
      `${sample.sheet_laydown_c.toFixed(1)} °C at the foam. At the press exit the core is ` +
      `${sample.core_press_exit_c.toFixed(1)} °C and the faces are ` +
      `${sample.face_top_press_exit_c.toFixed(1)} and ${sample.face_bottom_press_exit_c.toFixed(1)} °C. ` +
      `The saw has cut ${sample.panels_cut} panels of which ${sample.panels_rejected} were rejected.` +
      (notice === null ? "" : ` ${notice.text}.`)
    );
  }
}

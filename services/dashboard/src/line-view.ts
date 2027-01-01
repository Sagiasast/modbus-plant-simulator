// The line from the side, in the direction of travel: coils, preheating
// oven, foam head, the double-belt press with its three zones, and the saw.
//
// Lengths along the line are to scale, heights are not: a panel 0.1 m thick
// on a line of 32 m would be a hairline. Every unit that the controller
// heats carries its colour, the same as on the charts, and its values above
// it. What is measured on the product is written where it is measured.

import { EXIT_M, FOAM_NAME, LAYDOWN_M, LINE, OVEN, PRESS_ZONES, type Sample, heating } from "./model.js";

const SVG = "http://www.w3.org/2000/svg";
const HEIGHT = 330;
/** Room left of the oven for the coils, right of the press for the readings. */
const LEFT = 92;
const RIGHT = 176;
/** Below this the labels of neighbours would run into each other. */
const MIN_WIDTH = 1040;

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

  constructor(parent: HTMLElement) {
    this.frame = parent;
    this.plot = svg("svg", { height: HEIGHT, role: "img" });
    parent.append(this.plot);
    new ResizeObserver(() => this.draw()).observe(parent);
  }

  update(sample: Sample): void {
    this.sample = sample;
    this.draw();
  }

  /** Pixels from the left for a place on the line, in metres from the oven entry. */
  private x(metres: number): number {
    return LEFT + (metres / EXIT_M) * (this.width - LEFT - RIGHT);
  }

  private draw(): void {
    this.width = Math.max(MIN_WIDTH, this.frame.clientWidth);
    this.plot.setAttribute("width", String(this.width));
    this.plot.setAttribute("viewBox", `0 0 ${this.width} ${HEIGHT}`);
    const sample = this.sample;
    this.plot.setAttribute("aria-label", sample === undefined ? "The line, from the side" : this.inWords(sample));
    this.plot.replaceChildren();

    this.drawOven();
    this.drawProduct();
    this.drawPress();
    this.drawEnds();
    this.drawAxis();
    if (sample !== undefined) {
      this.drawHeated(sample, OVEN, "Oven", 0, LINE.oven);
      for (let zone = 0; zone < PRESS_ZONES; zone++) {
        const from = LAYDOWN_M + zone * LINE.zone;
        this.drawHeated(sample, zone, `Press zone ${zone + 1}`, from, from + LINE.zone);
      }
      this.drawMeasured(sample);
    }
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
  private drawProduct(): void {
    const coil = LEFT - 52;
    const end = this.x(EXIT_M) + 22;
    const head = this.x(LAYDOWN_M);
    // The top sheet comes down to the thickness of the panel at the foam head.
    const bend = Math.max(this.x(LINE.oven) + 6, head - 34);

    this.plot.append(
      svg("rect", { class: "foam", x: head, y: Y.faceTop, width: end - head, height: Y.faceBottom - Y.faceTop }),
      svg("path", {
        class: "sheet",
        d: `M${coil + 14},${Y.sheetTop} L${bend},${Y.sheetTop} L${head},${Y.faceTop} L${end},${Y.faceTop}`,
      }),
      svg("path", { class: "sheet", d: `M${coil + 14},${Y.faceBottom} L${end},${Y.faceBottom}` }),
      svg("circle", { class: "coil", cx: coil, cy: Y.sheetTop, r: 15 }),
      svg("circle", { class: "coil", cx: coil, cy: Y.faceBottom, r: 15 }),
      svg("circle", { class: "hub", cx: coil, cy: Y.sheetTop, r: 4 }),
      svg("circle", { class: "hub", cx: coil, cy: Y.faceBottom, r: 4 }),
    );

    // The foam head: a small box above the gap, and what it pours.
    this.plot.append(
      svg("rect", { class: "machine", x: head - 26, y: Y.sheetTop - 30, width: 16, height: 22, rx: 3 }),
      svg("path", { class: "machine", d: `M${head - 21},${Y.sheetTop - 8} h6 l-1.5,6 h-3 z` }),
    );
    for (const dy of [12, 26, 40, 54]) {
      this.plot.append(svg("circle", { class: "drop", cx: head - 18, cy: Y.sheetTop + dy, r: 2.4 }));
    }
  }

  /** Two belts, each heated in three zones along its length. */
  private drawPress(): void {
    const upper = Y.faceTop - 2 - Y.beltHeight;
    const lower = Y.faceBottom + 2;
    for (const y of [upper, lower]) {
      this.plot.append(
        svg("rect", {
          class: "belt",
          x: this.x(LAYDOWN_M),
          y,
          width: this.x(EXIT_M) - this.x(LAYDOWN_M),
          height: Y.beltHeight,
          rx: Y.beltHeight / 2,
        }),
      );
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
        this.plot.append(
          svg("circle", { class: "coil", cx: end, cy: y + Y.beltHeight / 2, r: Y.beltHeight / 2 - 5 }),
          svg("circle", { class: "hub", cx: end, cy: y + Y.beltHeight / 2, r: 3 }),
        );
      }
    }
  }

  private drawEnds(): void {
    const coil = LEFT - 52;
    const saw = this.x(EXIT_M) + 14;
    this.plot.append(
      svg("line", { class: "saw", x1: saw, x2: saw, y1: Y.faceTop - 18, y2: Y.faceBottom + 18 }),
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

    // The panel as it leaves the press: its faces and its core, at their heights.
    const right = this.x(EXIT_M) + 30;
    const middle = (Y.faceTop + Y.faceBottom) / 2;
    const rows: Array<[string, number, number]> = [
      ["top face", sample.face_top_press_exit_c, Y.faceTop],
      ["core", sample.core_press_exit_c, middle],
      ["bottom face", sample.face_bottom_press_exit_c, Y.faceBottom],
    ];
    // Which foam this panel is made of: after a change, not yet the one laid.
    const title = text("Press exit", "unit-name", { x: right, y: Y.faceTop - 26 });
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
      const row = text(degrees(value), "reading", { x: right, y, dy: "0.32em" });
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
